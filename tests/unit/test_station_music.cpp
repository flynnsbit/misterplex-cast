// g++ -std=c++17 -pthread -Ihost -Iarm/misterplexd tests/unit/test_station_music.cpp -o /tmp/music
#include "spelunkr/music.hpp"
#include <cassert>
using namespace misterplex::spelunkr;

struct Output {
    int64_t clock = 0;
    int starts = 0, ends = 0;
    std::vector<int> blocks;
    bool beginDirectAudioSession(bool station) {
        assert(station);
        ++starts;
        return true;
    }
    void pushAirplayAudioPcm(const uint8_t* p, size_t size) {
        blocks.push_back(p[0]);
        clock += size / 192;
    }
    void endAirplayAudioSession() { ++ends; }
};

int main() {
    NowPlaying row;
    row.startMs = 1000;
    row.endMs = 1120;
    row.music = {{"one", 0, 60, 100, 0, 0, 1}, {"two", 60, 120, 0, 0, 0, 1}};
    StationMusic music([](const StationCue& cue, const auto&) {
        std::vector<uint8_t> pcm(60 * 192);
        for (int j = 0; j < 60; ++j)
            pcm[j * 192] = cue.fromMs + j;
        return pcm;
    });
    Output out;
    out.clock = 1040; // join mid-cue
    auto now = [&] { return out.clock; };
    music.play(row, out, now, [] { return false; });
    assert((out.blocks == std::vector<int>{40, 60, 80, 100}));
    assert(out.clock == row.endMs && out.starts == 1 && out.ends == 1);
    out = {};
    out.clock = 1000;
    music.play(row, out, now, [&] { return !out.blocks.empty(); });
    assert(out.blocks.size() == 1 && out.ends == 1);
    out = {};
    out.clock = 1100;
    music.play(row, out, now, [] { return false; });
    assert((out.blocks == std::vector<int>{100}));
    assert(out.ends == 1);

    // A video frame arriving before the first music block shares the same
    // direct session. Release it once and leave playback at the boundary.
    out = {};
    out.clock = 1000;
    row.clip = {"test", "clip.mp4", 40, 120, 1000, 60};
    int video = 0;
    music.play(row, out, now, [] { return false; }, [&](int64_t ms, bool& active) {
        assert(ms >= 0 && ms < 120);
        if (!video)
            assert(ms < row.clip.fromMs && !row.clip.visibleAt(ms));
        if (!active)
            active = out.beginDirectAudioSession(true);
        ++video;
    });
    assert(video > 0 && out.starts == 1 && out.ends == 1 && out.blocks.size() == 6);
}
