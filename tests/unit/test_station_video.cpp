#include "spelunkr/station_video.hpp"
#include <cassert>

using namespace misterplex::spelunkr;

int main() {
    using namespace std::chrono_literals;
    const StationClip clip{"a", "file.mp4", 500, 2500, 3000, 900};
    std::atomic<int> calls{0};
    StationVideo video([&](const StationClip& c, const auto&) {
        ++calls;
        return ClipFrames{{100, true, {1}}, {300, true, {2}}, {500, false, {3}},
                          {1500, true, {4}}, {1600, false, {5}}};
    });
    std::vector<int> sent;
    auto push = [&](const uint8_t* data, size_t, bool) {
        sent.push_back(*data);
        return true;
    };
    auto untilFrame = [&](int ms) {
        for (int i = 0; i < 500 && sent.empty(); ++i) {
            video.tick(ms, push);
            std::this_thread::sleep_for(2ms);
        }
        assert(!sent.empty());
    };
    video.start(clip); // lookahead
    video.start(clip); // actual tune
    untilFrame(300);
    assert(calls == 1 && sent == std::vector<int>{2} && !clip.visibleAt(300));
    video.tick(500, push);
    assert(sent.back() == 3 && clip.visibleAt(500));
    video.cancel();
    sent.clear();
    video.start(clip);
    untilFrame(1600);
    assert(calls == 2 && (sent == std::vector<int>{4, 5}));

    // Switching to a different slice of the same file cannot reuse stale bytes.
    std::promise<void> entered;
    std::promise<void> cancelled;
    StationVideo slow([&](const StationClip&, const auto& stop) {
        entered.set_value();
        while (!stop())
            std::this_thread::sleep_for(1ms);
        cancelled.set_value();
        return ClipFrames{};
    });
    slow.start(clip);
    entered.get_future().wait();
    auto other = clip;
    other.fileEndMs += 100;
    slow.start(other);
    assert(cancelled.get_future().wait_for(1s) == std::future_status::ready);
    sent.clear();
    slow.tick(500, push);
    assert(sent.empty());
}
