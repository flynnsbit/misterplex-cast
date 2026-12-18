#include "spelunkr/playback_window.hpp"
#include "spelunkr/prefetch_timeout.hpp"
#include "libmisterplex/owenb_prefetch.hpp"
#include <cassert>
#include <vector>

using misterplex::spelunkr::PlaybackWindow;
namespace {
using namespace misterplex::owenb;
struct InterlacedSource : IMediaSource {
    bool mbaff;
    explicit InterlacedSource(bool adaptive) : mbaff(adaptive) {}
    VideoFormat videoFormat() const override { return {720, 480, 30000, 1001, true}; }
    SourceRead read(MediaPacket& p, std::string&) override {
        // Channel 51, Spaceketeers. Flip only mb_adaptive_frame_field_flag
        // to exercise the supported field-coded path at the same resolution.
        p.data = {0,0,0,1, 0x67,0x64,0,0x1e,0xac,0xd9,0x80,0xb4,0x7b,0x7f,0xe0,1,
                  0,1,0x2d,0x41,0x81,0x81,0x90,0,0,0x3e,0x90,0,0x0e,0xa6,1,0xf1,0x42,0x99,0xa0};
        if (!mbaff)
            p.data[12] &= ~2u;
        p.kind = MediaPacket::Kind::Video;
        p.keyframe = true;
        return SourceRead::Packet;
    }
};
void checkInterlacing(bool adaptive, bool checkCaps) {
    PrefetchLimits limits;
    limits.requireCoreCaps = checkCaps;
    std::string err;
    auto source = [adaptive](const OpenRequest&, std::string&) {
        return std::make_unique<InterlacedSource>(adaptive);
    };
    auto ready = prefetchInput(source, {}, {}, err, limits);
    if (adaptive && checkCaps)
        assert(!ready && err == "unsupported video format: MBAFF");
    else
        assert(ready && err.empty());
}
} // namespace

int main() {
    checkInterlacing(true, true);
    checkInterlacing(false, true);
    checkInterlacing(true, false);
    // Toonertia (53): only 12.6 MB of a 22.1 MB index after three windows.
    // A slow but advancing read should finish even without a size estimate.
    using misterplex::spelunkr::scheduledHeaderProgress;
    int64_t previous = 0;
    for (int64_t bytes : {3100000, 7800000, 12597531, 15400000, 18000000, 20900000, 22097364}) {
        assert(scheduledHeaderProgress(previous, bytes, 90000));
        assert(!scheduledHeaderProgress(bytes, bytes, 90000));
        previous = bytes;
    }
    assert(!scheduledHeaderProgress(0, 0, 90000));
    assert(!scheduledHeaderProgress(previous, 1024, 90000));
    assert(!scheduledHeaderProgress(11000000, 17577987, 0));
    assert(!scheduledHeaderProgress(11000000, 17577987, -1));
    assert(scheduledHeaderProgress(0, 1024, 1)); // new attempt
    assert(!misterplex::spelunkr::mayRestartZapWindow(2)); // ordinary reopen
    PlaybackWindow w;
    const int64_t base = 610000000;
    const int64_t cap = PlaybackWindow::capacity;
    std::vector<uint8_t> file(cap * 4), out(32768);
    for (size_t i = 0; i < file.size(); ++i)
        file[i] = uint8_t(i % 251);
    int64_t cursor = 0;
    auto fetch = [&](uint8_t* buf, int n) {
        std::memcpy(buf, file.data() + cursor, n);
        cursor += n;
        return n;
    };
    auto check = [&](int64_t pos, bool hit) {
        const int r = w.read(base + pos, out.data(), out.size(), fetch);
        assert((r > 0) == hit);
        if (hit)
            assert(!std::memcmp(out.data(), file.data() + pos, r));
        else {
            cursor = pos;
            fetch(out.data(), out.size());
            w.append(base + pos, out.data(), out.size());
        }
    };
    check(0, false);
    check(240000, false);
    check(800, true);
    check(150000, true);
    for (int64_t i = 280000; i < 2 * cap; i += 40000) {
        check(i, false);
        check(i - 245000, true);
    }
    assert(w.read(base, out.data(), 16, fetch) == 0);
    assert(w.read(base + cursor + 1, out.data(), 16, [](uint8_t*, int) { return -42; }) == -42);
    check(3 * cap, false);
    assert(w.read(base + 2 * cap, out.data(), 16, fetch) == 0);
    w.clear();
    assert(w.read(base + 3 * cap, out.data(), 16, fetch) == 0);
}
