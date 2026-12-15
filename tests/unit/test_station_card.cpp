#include "libmisterplex/owenb_osd_renderer.hpp"
#include <cassert>
#include <cstdio>
using namespace misterplex::owenb_osd;
int main() {
    UiBus ui;
    ui.setSpelunkrMode(true);
    const std::string synopsis(240, 'W');
    ui.armPlayPending(1, {}, "CH 52", "OVATV");
    assert(!ui.advanceSpelunkrDisplay(90, "CH 51", synopsis));
    assert(ui.advanceSpelunkrDisplay(100, "CH 52", synopsis));
    const auto tuning = ui.snapshot().resolve(101);
    assert(tuning.spelunkrBanner.tuning && tuning.spelunkrBanner.description == synopsis);
    assert(ui.advanceSpelunkrDisplay(110, "CH 52", synopsis));
    assert(ui.snapshot().resolve(111).spelunkrBanner.description.empty());
    assert(ui.advanceSpelunkrDisplay(120, "CH 52", synopsis));
    assert(ui.advanceSpelunkrDisplay(130, {}, {})); // Back
    assert(ui.snapshot().resolve(131).spelunkrBanner.tuning);
    assert(ui.advanceSpelunkrDisplay(140, "CH 52", synopsis));
    ui.setSpelunkrGuide(true, 0, 0, {});
    ui.setSpelunkrGuide(false, 0, 0, {});
    assert(ui.snapshot().resolve(150).spelunkrBanner.description.empty());
    assert(ui.snapshot().pendingGen == 1 && ui.pending());
    assert(ui.advanceSpelunkrDisplay(160, "CH 52", synopsis));
    // playOwenbRoute resets the decoder UI and restores the pending banner
    // before the first-picture callback runs.
    ui.update([](UiModel& m) {
        m.resetForPlayback(true);
        m.pending = m.spelunkrTuning = true;
        m.pendingGen = 1;
        m.spelunkrDial = "CH 52";
        m.spelunkrName = "OVATV";
    });
    assert(ui.snapshot().resolve(165).spelunkrBanner.description == synopsis);
    ui.clearPlayPending(1, 170);
    const auto pinned = ui.snapshot().resolve(60000);
    assert(!pinned.spelunkrBanner.tuning && pinned.spelunkrBanner.description == synopsis);
    auto nextProgram = ui.snapshot();
    nextProgram.resetForPlayback(true);
    assert(nextProgram.spelunkrSynopsis.empty());
    assert(ui.advanceSpelunkrDisplay(60001, "CH 52", synopsis));
    assert(!ui.snapshot().resolve(60002).spelunkrBanner.on);
    ui.armPlayPending(1, {}, "CH 52", "OVATV");
    assert(ui.advanceSpelunkrDisplay(180, "CH 52", {}) && ui.pending());
    ui.clearPlayPending(1, 200);
    const auto automatic = ui.snapshot().resolve(300);
    assert(automatic.spelunkrBanner.on && automatic.spelunkrBanner.description.empty());
    assert(ui.advanceSpelunkrDisplay(300, "CH 52", synopsis));
    const auto expanded = ui.snapshot().resolve(60000);
    assert(expanded.spelunkrBanner.on && expanded.spelunkrBanner.alpha == 255);
    assert(expanded.spelunkrBanner.description == synopsis);
    assert(ui.advanceSpelunkrDisplay(61000, "CH 52", synopsis));
    assert(!ui.snapshot().resolve(61000).spelunkrBanner.on);
    assert(!ui.advanceSpelunkrDisplay(62000, "CH 52", synopsis));
    ui.showSpelunkrBanner(62000, "CH 52", "OVATV", "Show");
    assert(!ui.advanceSpelunkrDisplay(90000, "CH 52", synopsis)); // expired
    ui.showSpelunkrBanner(90000, "CH 52", "OVATV", "Show");
    assert(ui.advanceSpelunkrDisplay(90100, "CH 52", synopsis));
    assert(ui.advanceSpelunkrDisplay(90200, {}, {})); // Back
    assert(!ui.snapshot().resolve(90200).spelunkrBanner.on);
    ui.showSpelunkrBanner(91000, "CH 52", "OVATV", "Commercial");
    assert(ui.advanceSpelunkrDisplay(91100, "CH 52", {}));
    assert(!ui.snapshot().resolve(91100).spelunkrBanner.on);
    ui.showSpelunkrBanner(92000, "CH 52", "OVATV", "Show");
    assert(ui.advanceSpelunkrDisplay(92100, "CH 52", synopsis));
    ui.armPlayPending(2, {}, "CH 51", "Rocket Punch");
    assert(ui.snapshot().resolve(92200).spelunkrBanner.description.empty());
    ui.clearPlayPending(2, 92300);
    assert(ui.advanceSpelunkrDisplay(92400, "CH 51", synopsis));
    ui.setSpelunkrGuide(true, 0, 0, {});
    ui.setSpelunkrGuide(false, 0, 0, {});
    assert(!ui.snapshot().resolve(92500).spelunkrBanner.on);
    // Automatic card -> video ad remains silent through first picture.
    ui.armPlayPending(1, {}, "CH 52", "OVATV", true);
    assert(ui.pending() && !ui.snapshot().resolve(1000).spelunkrBanner.on);
    ui.abandonPlayPending(1);
    ui.setStationCard("", "Station break");
    assert(!ui.snapshot().resolve(1100).spelunkrBanner.on);
    ui.armPlayPending(2, {}, "CH 52", "OVATV", true);
    ui.clearPlayPending(2, 2000);
    assert(!ui.pending() && !ui.snapshot().resolve(2100).spelunkrBanner.on);
    ui.showSpelunkrBanner(2200, "CH 52", "OVATV", "Commercial");
    assert(ui.snapshot().resolve(2300).spelunkrBanner.on);
    ui.armPlayPending(3, {}, "CH 52", "OVATV");
    assert(ui.snapshot().resolve(2400).spelunkrBanner.on);
    ui.abandonPlayPending(3);
    ui.setStationCard("", "PLEASE STAND BY");
    const auto first = ui.snapshot().resolve(10000);
    assert(first.anyVisible() && !first.pending && !first.adBreak);
    ui.setStationCard("\"Track\" - Artist · CC BY 4.0 · Clip used", "abcdefghijklmnopqrstuvwxyz");
    const auto second = ui.snapshot().resolve(14000);
    assert(!first.spelunkrBanner.on);
    ui.showSpelunkrBanner(14000, "CH 52", "OVATV", "Tuning", true);
    assert(!ui.snapshot().resolve(14100).spelunkrBanner.on);
    ui.showSpelunkrBanner(14500, "CH 52", "OVATV", "Station break");
    ui.setSpelunkrBannerMeta(GuideSource::Spelunkr, "Fist of the North Star", 1, 42, "8:19 PM");
    const auto expires = ui.snapshot().bannerGoneMs;
    ui.setStationCard("Track - Artist", "Please stand by");
    auto info = ui.snapshot().resolve(14600);
    assert(info.spelunkrBanner.on && !info.spelunkrBanner.tuning);
    assert(info.spelunkrBanner.nextTitle == "Fist of the North Star");
    ui.setStationCard("Track - Artist", "Next slide", true);
    const auto onVideo = ui.snapshot().resolve(14700);
    assert(onVideo.stationVideo && onVideo.spelunkrBanner.on);
    assert(ui.snapshot().bannerGoneMs == expires && !ui.snapshot().resolve(expires).spelunkrBanner.on);
    ui.setSpelunkrGuide(true, 0, 0, {});
    assert(!ui.snapshot().resolve(14800).spelunkrBanner.on);
    ui.setSpelunkrGuide(false, 0, 0, {});
    for (int height : {240, 480, 720}) {
        Raster r;
        r.w = height == 720 ? 1280 : 720;
        r.h = height;
        r.interlaced = height == 480;
        const auto screen = layoutFor(r);
        assert(!planFrame(tuning, screen).synopsis.empty());
        const auto panel = planFrame(expanded, screen);
        assert(!panel.synopsis.empty() && panel.synopsis.y == panel.spelunkrBanner.bottom());
        assert(panel.synopsis.bottom() <= screen.safe.bottom());
        std::string joined;
        for (const auto& line : panel.synopsisLines)
            joined += line;
        assert(joined == synopsis);
        auto compact = expanded;
        compact.spelunkrBanner.description.clear();
        assert(contentKey(compact, screen) != contentKey(expanded, screen));
        assert(planFrame(compact, screen).synopsis.empty());
        Surface rendered;
        paint(rendered, expanded, screen, panel);
        assert(rendered.y0 + rendered.h >= panel.synopsis.bottom());
        const auto layout = layoutFor(r);
        assert(contentKey(first, layout) != contentKey(second, layout));
        Surface canvas;
        const auto bannerFrame = planFrame(info, layout);
        assert(bannerFrame.idleField && !bannerFrame.spelunkrBanner.empty());
        assert(!planFrame(onVideo, layout).spelunkrBanner.empty());
        paint(canvas, info, layout, bannerFrame);
        if (std::getenv("MPX_TEST_PREVIEW")) {
            auto file = std::fopen(("cardinfo-" + std::to_string(height) + ".bgra").c_str(), "wb");
            assert(file);
            std::fwrite(canvas.px.data(), 1, canvas.px.size(), file);
            std::fclose(file);
        }
        auto frame = planFrame(second, layout);
        assert(frame.idleField);
        paint(canvas, second, layout, frame);
        assert(canvas.h == int(layout.H));
        auto bare = second;
        bare.stationCredit.clear();
        assert(contentKey(second, layout) != contentKey(bare, layout));
        int centerInk = 0, footerInk = 0;
        for (size_t i = 0; i < canvas.px.size(); i += 4) {
            assert(canvas.px[i + 3] == 255);
            if (canvas.px[i + 2] > 128) {
                const int y = int(i / 4 / canvas.W);
                if (y > height / 3 && y < height * 2 / 3)
                    ++centerInk;
                if (y > height * 7 / 10)
                    ++footerInk;
            }
        }
        assert(centerInk > 100 && footerInk > 100);
        auto video = second;
        video.stationVideo = true;
        assert(contentKey(second, layout) != contentKey(video, layout));
        paint(canvas, video, layout, planFrame(video, layout));
        video.stationText = "you're watching [CH 302|come on down].";
        auto hidden = video;
        hidden.stationText = " ";
        assert(contentKey(hidden, layout) != contentKey(video, layout));
        paint(canvas, video, layout, planFrame(video, layout));
        const auto caption = stationCaptionLayout(video.stationText);
        assert(caption.find("[CH\t302|come\ton\tdown]") != std::string::npos);
        if (std::getenv("MPX_TEST_PREVIEW")) {
            auto file = std::fopen(("badge-" + std::to_string(height) + ".bgra").c_str(), "wb");
            assert(file);
            std::fwrite(canvas.px.data(), 1, canvas.px.size(), file);
            std::fclose(file);
        }
        assert(canvas.px[3] == 0); // transparent field reveals the muted video
    }
    // An intentional tune into a card uses the same timeout as Display.
    ui.armPlayPending(4, {}, "CH 53", "NEXT");
    ui.abandonPlayPending(4);
    ui.setStationCard("", "Station break");
    ui.showSpelunkrBanner(20000, "CH 53", "NEXT", "Station break");
    const auto deadline = ui.snapshot().bannerGoneMs;
    ui.setStationCard("Music", "Second slide", true);
    assert(ui.snapshot().resolve(20100).spelunkrBanner.dial == "CH 53");
    assert(!ui.snapshot().resolve(deadline).spelunkrBanner.on);
    ui.armPlayPending(5, {}, "CH 54", "NEXT");
    assert(ui.snapshot().stationText.empty());
    ui.setStationCard("", "Up next");
    ui.showSpelunkrLanding();
    assert(ui.snapshot().stationText.empty());
}
