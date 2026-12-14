#pragma once
#include "spelunkr/timetable.hpp"
#include "owenb_av_source.hpp"
#include "libmisterplex/owenb_prefetch.hpp"
#include "tls_http.hpp"
#include <atomic>
#include <chrono>
#include <future>
#include <thread>

namespace misterplex::spelunkr {

// Short muted station clips only. Keep compressed Annex B in memory, never
// decoded frames. The station music owns audio and the broadcast clock.
struct ClipFrame {
    int64_t atMs;
    bool key;
    std::vector<uint8_t> bytes;
};
using ClipFrames = std::vector<ClipFrame>;

inline ClipFrames loadStationVideo(const StationClip& clip, const std::function<bool()>& cancelled) {
    TlsVerifiedRequest q;
    q.url = archiveMetadataUrl(clip.id);
    if (q.url.empty())
        return {};
    q.cancelled = cancelled;
    q.followRedirects = false;
    q.timeoutSec = 5;
    q.headers.emplace_back("User-Agent", kArchiveUserAgent);
    ArchiveItemMeta meta;
    auto r = tlsVerifiedGet(q);
    if (!r.transportOk || r.status != 200 || cancelled() || !parseArchiveItemMeta(r.body, meta)) {
        std::fprintf(stderr, "misterplexd: station clip metadata status=%d size=%zu error=%s\n",
                     r.status, r.body.size(), r.err.c_str());
        return {};
    }
    owenb::OpenRequest req;
    req.url = archiveItemUrl(meta.d1, meta.dir, clip.file);
    if (req.url.empty())
        return {};
    if (auto it = meta.files.find(clip.file); it != meta.files.end()) {
        req.headerCacheSize = it->second.size;
        req.headerCacheEtag = it->second.etag;
    }
    req.headers = std::string("User-Agent: ") + kArchiveUserAgent + "\r\n";
    req.startMs = clip.fileStartMs();
    req.containerSeek = true;
    req.cancelled = cancelled;
    req.attemptTimeoutMs = 6000;
    std::string err;
    auto source = owenb::openAvSource(req, err);
    if (!source || !owenb::spelunkrCoreFits(source->videoFormat()) || source->startPts90k() < 0) {
        std::fprintf(stderr, "misterplexd: station clip unavailable: %s\n", source ? "format" : err.c_str());
        return {};
    }
    ClipFrames frames;
    size_t bytes = 0;
    while (!cancelled() && frames.size() < 1800) {
        owenb::MediaPacket packet;
        const auto rc = source->read(packet, err);
        if (rc == owenb::SourceRead::Again) {
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
            continue;
        }
        if (rc != owenb::SourceRead::Packet)
            break;
        if (packet.kind != owenb::MediaPacket::Kind::Video || packet.pts90k < 0 ||
            (frames.empty() && !packet.keyframe))
            continue;
        const auto ms = owenb::mediaMsFromPts90k(packet.pts90k, source->startPts90k());
        if (ms >= clip.fileEndMs)
            break;
        bytes += packet.data.size();
        if (bytes > (8u << 20))
            return {};
        frames.push_back({clip.fromMs + ms - req.startMs, packet.keyframe, std::move(packet.data)});
    }
    if (cancelled() || frames.empty() || frames.back().atMs + 500 < clip.toMs)
        return {};
    return frames;
}

// Single outstanding fetch. On a zap the old worker only owns its own bytes,
// never the ring or UI. Drop the previous result before accepting a new clip.
class StationVideo {
    std::atomic<bool> abort_{false};
    std::future<ClipFrames> pending_;
    ClipFrames frames_;
    size_t next_ = 0;
    bool fetching_ = false;
    std::atomic<bool> failed_{false};
    StationClip requested_;
    using Loader = std::function<ClipFrames(const StationClip&, const std::function<bool()>&)>;
    Loader load_;
public:
    explicit StationVideo(Loader load = loadStationVideo) : load_(std::move(load)) {}
    ~StationVideo() {
        abort_ = true;
        if (pending_.valid())
            pending_.wait();
    }
    void cancel() {
        abort_ = true;
        fetching_ = false;
        requested_ = {};
        frames_.clear();
        if (pending_.valid() && pending_.wait_for(std::chrono::milliseconds(0)) == std::future_status::ready)
            pending_.get();
        next_ = 0;
    }
    void start(const StationClip& clip) {
        // Adopt an in-flight or completed fetch only for this exact slice.
        if (fetching_ && (!failed_.load() || pending_.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready) &&
            requested_.id == clip.id && requested_.file == clip.file &&
            requested_.fileEndMs == clip.fileEndMs && requested_.fromMs == clip.fromMs &&
            requested_.toMs == clip.toMs)
            return;
        cancel();
        if (clip.id.empty())
            return;
        if (pending_.valid())
            return;
        abort_ = false;
        failed_ = false;
        requested_ = clip;
        try {
            pending_ = std::async(std::launch::async, [this, clip]() -> ClipFrames {
                try {
                    auto data = load_(clip, [this] { return abort_.load(); });
                    if (!data.empty())
                        return data;
                } catch (const std::exception&) {
                    // A speculative failure can retry once at actual tune.
                }
                failed_ = true;
                return {};
            });
            fetching_ = true;
        } catch (const std::system_error&) {
            // Optional background footage must not interrupt the broadcast.
        }
    }
    template<class Push>
    void tick(int64_t ms, Push push) {
        if (fetching_ && pending_.wait_for(std::chrono::milliseconds(0)) == std::future_status::ready) {
            frames_ = pending_.get();
            fetching_ = false;
            std::fprintf(stderr, "misterplexd: spelunkr: station clip frames=%zu elapsed_ms=%lld visible_ms=%lld\n",
                         frames_.size(), static_cast<long long>(ms), static_cast<long long>(requested_.fromMs));
            // Join at the most recent keyframe if the network ran late.
            for (size_t i = 0; i < frames_.size() && frames_[i].atMs <= std::max(ms, requested_.fromMs); ++i)
                if (frames_[i].key)
                    next_ = i;
        }
        // A small burst lets the decoder catch up without starving PCM.
        for (int i = 0; i < 3 && next_ < frames_.size() && frames_[next_].atMs <= ms; ++i) {
            const auto& frame = frames_[next_];
            if (!push(frame.bytes.data(), frame.bytes.size(), frame.key))
                break;
            ++next_;
        }
    }
};
} // namespace misterplex::spelunkr
