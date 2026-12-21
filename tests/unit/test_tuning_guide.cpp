#include "libmisterplex/owenb_menu.hpp"
#include "libmisterplex/owenb_osd_renderer.hpp"
#include "spelunkr/input_route.hpp"
#include "spelunkr/fe.hpp"
#include <cassert>

using namespace misterplex;
using namespace misterplex::owenb;
using namespace misterplex::owenb_osd;

int main() {
    ObMenuState s;
    s.spelunkrTv = true;
    ObNav display{}, enter{}, menu{};
    assert(!obNavForKey(0x2F, false, menu, true));
    assert(!obNavForKey(0x2F, true, menu, false));
    assert(obNavForKey(0x2F, true, menu, true) && menu == ObNav::Aux);
    assert(!obNavForKey(0x23, false, display));
    assert(!obNavForKey(0x23, true, display, true));
    assert(obNavForKey(0x23, false, display, true) && display == ObNav::Aux);
    assert(obNavForKey(0x5A, false, enter, true) && enter == ObNav::Select);
    for (bool playing : {false, true}) {
        s.playing = playing;
        s.spelunkrGuideOpen = false;
        assert(obRoute(ObNav::Back, s).cmd == PlaybackCommand::GuideClose);
        assert(obRoute(menu, s).cmd == PlaybackCommand::Info);
        assert(obRoute(display, s).cmd == PlaybackCommand::Info);
        assert(obRoute(enter, s).cmd == PlaybackCommand::GuideToggle);
        for (auto key : {ObNav::Select, ObNav::PlayPause, ObNav::Info, ObNav::Home}) {
            const auto cmd = obRoute(key, s).cmd;
            assert(cmd == PlaybackCommand::GuideToggle);
            assert(spelunkr::spelunkrTvForwardsToFrontend(cmd, false));
        }
        assert(obRoute(ObNav::Up, s).cmd == PlaybackCommand::ChannelUp);
        assert(obRoute(ObNav::Down, s).cmd == PlaybackCommand::ChannelDown);
        s.spelunkrGuideOpen = true;
        assert(obRoute(menu, s).cmd == PlaybackCommand::Info);
        assert(obRoute(display, s).cmd == PlaybackCommand::Info);
        assert(obRoute(ObNav::Select, s).cmd == PlaybackCommand::GuideTune);
        assert(obRoute(ObNav::Right, s).cmd == PlaybackCommand::GuideLater);
        assert(obRoute(ObNav::Left, s).cmd == PlaybackCommand::GuideEarlier);
        assert(obRoute(ObNav::PageDown, s).cmd == PlaybackCommand::PageDown);
        assert(obRoute(ObNav::PageUp, s).cmd == PlaybackCommand::PageUp);
        assert(spelunkr::spelunkrTvForwardsToFrontend(PlaybackCommand::GuideLater, true));
        assert(!spelunkr::spelunkrTvForwardsToFrontend(PlaybackCommand::GuideEarlier, false));
        assert(obRoute(ObNav::Back, s).cmd == PlaybackCommand::GuideClose);
    }

    // The landing prompt may precede the lineup and its input handler.
    for (auto open : {PlaybackCommand::GuideToggle, PlaybackCommand::Browse, PlaybackCommand::PlayPause}) {
        assert(spelunkr::startupGuideRequested(false, open));
        assert(spelunkr::startupGuideRequested(true, open));
    }
    for (auto cancel : {PlaybackCommand::GuideClose, PlaybackCommand::Stop})
        assert(!spelunkr::startupGuideRequested(true, cancel));
    for (auto other : {PlaybackCommand::ChannelUp, PlaybackCommand::GuideTune, PlaybackCommand::Info}) {
        assert(!spelunkr::startupGuideRequested(false, other));
        assert(spelunkr::startupGuideRequested(true, other));
    }

    // Input may arrive before the main loop sees the first core-open edge.
    spelunkr::Session session;
    spelunkr::Lineup channels;
    for (int i = 0; i < 12; ++i) {
        spelunkr::Channel ch;
        ch.id = "channel-" + std::to_string(i);
        ch.dial = 100 + i;
        channels.channels.push_back(ch);
    }
    assert(session.setLineup(std::move(channels)));
    const auto original = session.selectIndex(2);
    session.toggleGuide(4);
    assert(!session.closeGuideIfActive(false));  // startup or retry after failure
    assert(session.guideOpen);
    assert(session.closeGuideIfActive(true));
    assert(!session.guideOpen && session.tv.current(original.generation));
    assert(!session.closeGuideIfActive(true));   // closed guide
    session.toggleGuide(4);
    session.guideCursor = 8;
    assert(!session.closeGuideIfActive(true));   // another channel still tunes
    session.guideViewStart = 6;
    for (bool reopening : {false, true}) {
        assert(!spelunkr::resumeChromeToArm(session, "channel-2", false, reopening, false, false).arm);
        assert(!spelunkr::resumeCurrentOrLast(session, "channel-2", reopening).generation);
        assert(session.guideOpen && session.guideCursor == 8 && session.guideViewStart == 6);
        assert(session.tv.current(original.generation));
    }
    assert(spelunkr::applyGuideClose(session.guideOpen));
    assert(!spelunkr::resumeCurrentOrLast(session, "channel-2", false).generation);
    assert(spelunkr::resumeCurrentOrLast(session, "channel-2", true).idx == 2);

    UiBus ui;
    ui.setSpelunkrMode(true);
    ui.armPlayPending(7, {}, "CH 300", "Waku Waku");
    std::vector<owenb_osd::LibraryRow> rows(12);
    rows[8].dial = "302";
    ui.setSpelunkrGuide(true, 8, 6, rows, "10:11");
    auto check = [&] {
        const auto state = ui.snapshot().resolve(1000);
        const auto& g = state.spelunkrGuide;
        assert(g.open && g.cursor == 8 && g.viewStart == 6);
        assert(g.clockText == "10:11" && g.rows.at(8).dial == "302");
        assert(!state.spelunkrBanner.on);
        Raster r;
        r.w = 720;
        r.h = 240;
        assert(!planFrame(state, layoutFor(r)).spelunkrGuide.empty());
    };
    check();
    // Only visible guide changes should cause another fullscreen upload.
    for (int height : {240, 480, 720}) {
        Raster raster;
        raster.w = height == 720 ? 1280 : 720;
        raster.h = height;
        raster.interlaced = height == 480;
        const auto layout = layoutFor(raster);
        auto state = ui.snapshot().resolve(1000);
        auto render = [&] {
            Surface canvas;
            paint(canvas, state, layout, planFrame(state, layout));
            assert(canvas.h == height);
            for (size_t i = 3; i < canvas.px.size(); i += 4)
                assert(canvas.px[i] == 255);
            return canvas.px;
        };
        const auto pixels = render();
        const auto key = contentKey(state, layout);
        const auto screen = screenKey(state, layout);
        state.pending = state.idle = false;
        state.positionMs = 32000;
        state.bufferedMs = 40000;
        state.caption1 = "Hidden caption";
        assert(contentKey(state, layout) == key && render() == pixels);
        state.stationText = "Station break";
        state.stationVideo = true;
        assert(screenKey(state, layout) == screen);
        assert(contentKey(state, layout) == key && render() == pixels);
        state.spelunkrGuide.clockText = "10:12";
        assert(contentKey(state, layout) != key && render() != pixels);
        state.spelunkrGuide.clockText = "10:11";
        state.spelunkrGuide.cursor--;
        assert(contentKey(state, layout) != key);
        state.spelunkrGuide.open = false;
        assert(screenKey(state, layout) != screen && contentKey(state, layout) != key);
    }
    ui.showSpelunkrLanding();
    check();
    ui.showSpelunkrLanding();
    check();
    ui.update([](UiModel& m) { m.resetForPlayback(true); });
    ui.armPlayPending(7, {}, "CH 300", "Waku Waku");
    check();
    ui.clearPlayPending(7, 900);
    check();
    ui.update([](UiModel& m) { m.resetForPlayback(false); });
    assert(!ui.snapshot().spelunkrGuideOpen);
    ui.setSpelunkrGuide(false, 8, 6, rows);
    ui.update([](UiModel& m) { m.resetForPlayback(true); });
    assert(!ui.snapshot().spelunkrGuideOpen);
}
