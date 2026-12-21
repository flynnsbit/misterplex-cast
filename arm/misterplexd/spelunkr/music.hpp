#pragma once
#include "spelunkr/timetable.hpp"
#include "libmisterplex/theme_decode.hpp"
#include "tls_http.hpp"
#include <atomic>
#include <chrono>
#include <cstring>
#include <future>
#include <thread>

namespace misterplex::spelunkr {

inline std::vector<uint8_t> loadStationCue(const StationCue& cue, const std::function<bool()>& cancel,
                                            const std::string& caFile = {}) {
    TlsVerifiedRequest q;
    q.url = cue.url;
    q.caFile = caFile;
    q.followRedirects = false;
    q.cancelled = cancel;
    q.timeoutSec = 7;
    q.headers.emplace_back("User-Agent", "MiSTerPlex/2.1 (MiSTer; unofficial; +https://spelunkr.tv)");
    if (q.url.rfind("https://archive.org/download/", 0) == 0) {
        std::string id, file;
        if (!parseArchiveItemUrl(q.url, id, file))
            return {};
        q.url = archiveMetadataUrl(id);
        auto meta = tlsVerifiedGet(q);
        if (!meta.transportOk || meta.status != 200 || cancel())
            return {};
        q.url = resolveArchiveItemUrl(meta.body, file);
        if (q.url.empty())
            return {};
    } else if (q.url.rfind("https://audio.spelunkr.tv/", 0) != 0) {
        return {};
    }
    q.maxBody = (12u << 20) + 1;
    auto r = tlsVerifiedGet(q);
    if (!r.transportOk || r.status != 200 || r.body.size() >= q.maxBody || cancel())
        return {};
    auto pcm = stationDecodePcm(reinterpret_cast<const uint8_t*>(r.body.data()), r.body.size(),
                                cue.trackOffsetMs, cue.toMs - cue.fromMs, cue.url.substr(cue.url.size() - 4) == ".m4a");
    if (cancel())
        return {};
    return pcm;
}

inline double stationGain(const StationCue& cue, int64_t ms) {
    if (ms < cue.fromMs || ms >= cue.toMs)
        return 0;
    double gain = cue.level;
    if (cue.fadeInMs > ms - cue.fromMs)
        gain *= double(ms - cue.fromMs) / cue.fadeInMs;
    if (cue.fadeOutMs > cue.toMs - ms)
        gain *= double(cue.toMs - ms) / cue.fadeOutMs;
    return gain;
}

// Only the serial play worker owns the ring. Keep a single outstanding
// download across tunes so cancellation never waits for a DNS/TLS operation.
class StationMusic {
    std::atomic<bool> abort_{false};
    std::future<std::vector<uint8_t>> pending_;

public:
    using Loader = std::function<std::vector<uint8_t>(const StationCue&, const std::function<bool()>&)>;
    explicit StationMusic(Loader load = [](const StationCue& cue, const std::function<bool()>& stop) {
        return loadStationCue(cue, stop);
    }) : load_(std::move(load)) {}

    ~StationMusic() {
        abort_ = true;
        if (pending_.valid())
            pending_.wait();
    }

    template<class Player, class Clock, class Cancel>
    void play(const NowPlaying& np, Player& player, Clock now, Cancel cancel,
              std::function<void(int64_t, bool&)> video = {}) {
        using namespace std::chrono_literals;
        auto elapsed = [&] { return now() - np.startMs; };
        auto stopped = [&] { return cancel() || now() >= np.endMs; };
        bool active = false;
        auto pump = [&] {
            const auto ms = elapsed();
            // Feed keyframe preroll behind the opaque card. The overlay
            // remains opaque until the scheduled visible window.
            if (video && !np.clip.id.empty() && ms >= 0 && ms < np.clip.toMs)
                video(ms, active);
        };
        auto wait = [&] {
            while (pending_.valid() && !stopped()) {
                pump();
                if (pending_.wait_for(10ms) == std::future_status::ready)
                    return true;
            }
            return false;
        };
        auto start = [&](StationCue cue) {
            abort_ = false;
            pending_ = std::async(std::launch::async, [this, cue] {
                return load_(cue, [this] { return abort_.load(); });
            });
        };
        for (size_t i = 0; i < np.music.size() && !stopped(); ++i) {
            const auto& cue = np.music[i];
            if (i == 0) {
                if (pending_.valid()) {
                    if (!wait())
                        break;
                    pending_.get(); // discard a previous tune
                }
                if (elapsed() >= cue.toMs)
                    continue;
                start(cue);
            } else if (!pending_.valid()) {
                start(cue);
            }
            if (!wait())
                break;
            auto pcm = pending_.get();
            if (i + 1 < np.music.size() && !stopped())
                start(np.music[i + 1]);
            if (pcm.empty()) {
                std::fprintf(stderr, "misterplexd: spelunkr: station cue unavailable\n");
                continue;
            }
            int64_t pos = cue.fromMs;
            const int64_t end = cue.fromMs + pcm.size() / 192;
            while (!stopped() && pos < end) {
                pump();
                const auto t = elapsed();
                if (t < pos) {
                    std::this_thread::sleep_for(5ms);
                    continue;
                }
                if (t >= end)
                    break;
                if (!active) {
                    if (!player.beginDirectAudioSession(true))
                        break;
                    active = true;
                    continue;
                }
                // Preserve contiguous samples across scheduler jitter. Catch
                // up after a late download or a stall of more than one block.
                if (t > pos + 20)
                    pos = t;
                int16_t block[20 * 96];
                const auto ms = std::min<int64_t>(20, end - pos);
                std::memcpy(block, pcm.data() + (pos - cue.fromMs) * 192, ms * 192);
                for (int j = 0; j < ms; ++j) {
                    const auto gain = stationGain(cue, pos + j);
                    for (int k = 0; k < 96; ++k)
                        block[j * 96 + k] = int16_t(block[j * 96 + k] * gain);
                }
                player.pushAirplayAudioPcm(reinterpret_cast<const uint8_t*>(block), ms * 192);
                pos += ms;
            }
        }
        while (video && !stopped() && elapsed() < np.clip.toMs) {
            pump();
            std::this_thread::sleep_for(5ms);
        }
        abort_ = true;
        if (active)
            player.endAirplayAudioSession();
    }

private:
    Loader load_;
};
} // namespace misterplex::spelunkr
