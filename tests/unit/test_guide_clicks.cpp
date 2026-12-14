// Link h264ring.c with -ffunction-sections -Wl,--gc-sections for the input queue reader.
#include "libmisterplex/owenb_menu.hpp"
#include <cassert>

using namespace misterplex::owenb;

int main() {
    ObInputDecoder decoder;
    struct h264ring_input input{};
    unsigned count = 0;
    decoder.setLiveTv(true, false);
    decoder.feed(input, 0);
    auto send = [&](unsigned type, unsigned payload) {
        const unsigned slot = count++ % H264RING_IN_Q_LEN;
        const unsigned shift = 16 * (slot % 4);
        auto& word = input.w[H264RING_IN_Q_WORD - H264RING_IN_WORD + slot / 4];
        word = (word & ~(uint64_t(0xffff) << shift)) |
               (uint64_t((type << H264RING_EV_TYPE_LSB) | payload) << shift);
        input.w[H264RING_EV_COUNT_W - H264RING_IN_WORD] = uint64_t(count) << H264RING_EV_COUNT_LSB;
        return decoder.feed(input, count * 15);
    };
    auto click = [&](unsigned mask) { return send(H264RING_EV_MOUSE_BTN, mask); };
    assert(send(H264RING_EV_KEY, 0x32f) == std::vector<ObNav>{ObNav::Aux});
    assert(send(H264RING_EV_KEY, 0x12f).empty());
    assert(click(1).empty());
    decoder.setLiveTv(true, true);
    assert(click(5).empty()); // middle while left is already held
    assert(click(0).empty());
    assert(click(1) == std::vector<ObNav>{ObNav::PageUp});
    assert(click(3) == std::vector<ObNav>{ObNav::PageDown});
    assert(click(2).empty());
    assert(click(0).empty());
    send(H264RING_EV_OSD, 1);
    assert(click(2).empty());
    send(H264RING_EV_OSD, 0);
    assert(click(0).empty());
    decoder.setLiveTv(false, true);
    assert(click(1).empty());
}
