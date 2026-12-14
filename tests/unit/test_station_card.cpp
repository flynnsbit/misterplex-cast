#include "libmisterplex/owenb_osd_renderer.hpp"
#include <cassert>
#include <cstdio>
using namespace misterplex::owenb_osd;
int main() {
    UiBus ui;
    ui.setSpelunkrMode(true);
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
