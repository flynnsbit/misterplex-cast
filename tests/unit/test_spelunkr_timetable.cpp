// g++ -std=c++17 -Ihost -Iarm/misterplexd tests/unit/test_spelunkr_timetable.cpp -o /tmp/timetable && /tmp/timetable
#include "spelunkr/music.hpp"
#include "spelunkr/backwhen.hpp"
#include "spelunkr/fe.hpp"
#include "spelunkr/guide_timeline.hpp"
#include <cassert>

using namespace misterplex::spelunkr;

int main() {
    // A successful HTTP response cut at the former 4 MiB limit must
    // never replace a good section with NO PROGRAMME placeholders.
    {
        const std::string lineup = R"({"channels":[{"id":"bw","kind":"ia","num":2}]})";
        const std::string schedule = R"({"valid_until":200,"schedules":{"bw":{"items":[{"t":"Show","s":100,"d":60,"u":"https://backwhen.stream/show.mp4"}]}}})";
        Lineup channels;
        std::vector<Manifest> rows;
        assert(kBackWhenMaxBody >= 4259173);
        assert(loadBackWhenSection(lineup, schedule, channels, rows, 105));
        assert(rows.size() == 1 && rows[0].items.front().title == "Show");
        assert(!loadBackWhenSection(lineup, schedule.substr(0, schedule.size()-1), channels, rows, 105));
        assert(rows.size() == 1 && rows[0].items.front().title == "Show");
    }
    constexpr int64_t midnight = 1797120000000;
    assert(utcDay(midnight - 1) == "2026-12-12");
    assert(utcDay(midnight) == "2026-12-13");
    DayPaths paths;
    const std::string index = R"({"format":1,"engine":5,"channels":{
        "one":{"days":{"2026-12-13":"timetable/one/2026-12-13-abc.json"}},
        "two":{"days":{"2026-12-13":"timetable/two/2026-12-13-../bad.json"}}}})";
    assert(parseDayPaths(index, utcDay(midnight), paths));
    assert(paths.size() == 1 && paths.count("one"));
    DayPaths tomorrowPaths;
    assert(parseDayPaths(index, utcDay(midnight), paths, utcDay(midnight + kDayMs), &tomorrowPaths));
    assert(tomorrowPaths.empty());
    const std::string both = R"({"format":1,"engine":5,"channels":{
        "one":{"days":{"2026-12-13":"timetable/one/2026-12-13-abc.json",
                       "2026-12-14":"timetable/one/2026-12-14-new.json"}},
        "two":{"days":{"2026-12-14":"timetable/two/2026-12-14-../bad.json"}}}})";
    assert(parseDayPaths(both, utcDay(midnight), paths, utcDay(midnight+kDayMs), &tomorrowPaths));
    assert(tomorrowPaths.size() == 1 && tomorrowPaths.at("one") == "timetable/one/2026-12-14-new.json");
    assert(paths.at("one") == "timetable/one/2026-12-13-abc.json");
    assert(parseDayPaths(index, utcDay(midnight), paths, utcDay(midnight+kDayMs), &tomorrowPaths));
    assert(tomorrowPaths.empty());
    assert(!parseDayPaths(index, utcDay(midnight - 1), paths));

    const std::string body = R"({"format":1,"engine":5,"channel":"one","day":"2026-12-13","rows":[
        {"type":"tape","startMs":1797119999875,"lengthMs":1000,"inMs":50,
         "tape":{"url":"https://archive.org/download/id/a%20b.mp4","fileStartMs":12000,"title":"A","description":"Story"}},
        {"type":"break","startMs":1797120000875,"lengthMs":2000,"standByMs":100,
         "music":[{"url":"https://audio.spelunkr.tv.evil/a.mp3","fromMs":0,"toMs":10},
                  {"url":"https://audio.spelunkr.tv/a.mp3","fromMs":5,"toMs":2500},
                  {"url":"https://audio.spelunkr.tv/a.mp3","fromMs":100,"toMs":1000,
                   "title":"Track","artist":"Artist","license":"by","trackOffsetMs":12500,"fadeInMs":200,"fadeOutMs":100,"level":0.3},
                  {"url":"https://audio.spelunkr.tv/b.m4a","fromMs":1300,"toMs":2000}],
         "slides":[{"startMs":100,"endMs":900,"text":"First"},{"startMs":900,"endMs":2000,"text":"Second"}]},
        {"type":"ad","startMs":1797120002875,"lengthMs":5000,
         "ad":{"url":"https://archive.org/download/ad/ads.mp4","fileStartMs":513447}},
        {"type":"upnext","startMs":1797120007875,"lengthMs":3000,"fadeMs":500,
         "sting":{"url":"https://audio.spelunkr.tv/b.mp3","lengthMs":3000,"trackOffsetMs":2200},"next":{"title":"B"}},
        {"type":"tape","startMs":1797120010875,"lengthMs":86389125,
         "tape":{"url":"https://archive.org/download/id2/b.mp4","title":"B"}}
    ]})";
    Manifest m;
    const auto path = paths.at("one");
    assert(parseTimetableDay(body, "one", path, midnight, m));
    assert(m.items.front().description == "Story" && m.items.back().description.empty());
    assert(!parseTimetableDay(body, "two", path, midnight, m));
    assert(!parseTimetableDay(body, "one", path, midnight + kDayMs, m));
    for (const auto& bad : {"0", "-1", "9223372036854775807", "999", "1001", "1.5"}) {
        auto broken = body;
        broken.replace(body.find("1000"), 4, bad);
        assert(!parseTimetableDay(broken, "one", path, midnight, m));
    }
    auto unsafe = body;
    unsafe.replace(body.find("archive.org"), 11, "other.example");
    assert(!parseTimetableDay(unsafe, "one", path, midnight, m));

    Channel c;
    c.id = "one";
    auto at = [&](int64_t delta) { return nowPlayingOrFirst(c, m, midnight + delta); };
    const auto a = at(0);
    const auto boundary = midnight + 10875;
    assert(!upcomingRow(c, m, boundary, boundary - 30001).ok);
    assert(upcomingRow(c, m, boundary, boundary - 30000).title == "B");
    assert(upcomingRow(c, m, boundary, boundary - 1).title == "B");
    assert(!upcomingRow(c, m, boundary, boundary).ok);
    assert(!upcomingRow(c, m, boundary + 1, boundary).ok);
    assert(upcomingRow(c, m, a.endMs, midnight).card);
    const auto adNext = upcomingRow(c, m, midnight + 2875, midnight + 999);
    assert(adNext.commercial && adNext.seekMs() == 513447);
    assert(!upcomingRow(c, m, midnight + kDayMs, midnight + kDayMs - 1).ok);
    assert(!upcomingRow(c, Manifest{}, boundary, boundary - 1).ok);
    assert(a.ok && a.title == "A" && a.file == "a b.mp4" && a.offsetMs == 125);
    assert(a.remainingMs == 875 && a.seekMs() == 12175 && stampedPlayOffsetMs(a) == a.seekMs());
    assert(at(874).remainingMs == 1 && at(875).card && at(2874).card);
    assert(nextAfterEof(c, m, at(875), 0, midnight + 875).card);
    auto card = at(875);
    assert(card.music.size() == 2 && card.music[0].trackOffsetMs == 12500);
    assert(stationGain(card.music[0], 0) == 0 && stationGain(card.music[0], 200) == 0.15);
    assert(stationGain(card.music[0], 300) == 0.3 && stationGain(card.music[0], 950) == 0.15);
    assert(stationGain(card.music[0], 1000) == 0 && stationGain(card.music[1], 1300) == 1);
    auto sting = at(7875).music;
    assert(sting.size() == 1 && sting[0].trackOffsetMs == 2200 && stationGain(sting[0], 250) == 0.5);
    assert(card.cardText(midnight + 875) == "PLEASE STAND BY");
    assert(card.cardCredit(midnight + 974).empty());
    assert(card.cardCredit(midnight + 975) == "\"Track\" - Artist · CC BY 4.0 · Clip used");
    assert(card.cardCredit(midnight + 1875).empty());
    assert(card.cardText(midnight + 975) == "First");
    assert(card.cardText(midnight + 1775) == "Second");
    assert(card.cardText(midnight + 2875).empty());
    misterplex::airplay::Json slideData;
    assert(misterplex::airplay::parseJson(R"([{"phase":"channel","startMs":3500,"endMs":7705,
        "clip":"https://archive.org/download/test/clip.mp4","clipTo":1044.305,"playOn":true},
        {"phase":"channel","startMs":7705,"endMs":10910,"under":true}])", slideData));
    Item bumper;
    bumper.rowLengthMs = 20215;
    bumper.music.push_back({"",3500,20215,0,0,0,1,{}});
    const auto clip = stationClip(slideData, bumper);
    assert(clip.id == "test" && clip.fileStartMs() == 1027590 && clip.hideTextUntilMs == 10910);
    assert(!clip.visibleAt(3499) && clip.visibleAt(3500) && !clip.visibleAt(20215));
    // CH 302 repeats the same text under the clip, then reveals it.
    Channel game;
    game.dial = 302;
    game.id = "come-on-down";
    game.name = "COME ON DOWN";
    Lineup channels;
    channels.channels.push_back(game);
    const auto tag = stationChannelTags("you're watching [come on down].", channels);
    assert(tag == "you're watching [CH 302|come on down].");
    assert(stationChannelTags("[COME-ON-DOWN] [unknown]", channels) == "[CH 302|come-on-down] [unknown]");
    auto replay = card;
    replay.startMs = midnight;
    replay.endMs = midnight + 20215;
    replay.clip = clip;
    replay.slides = {{3500,7705,tag},{7705,10910,tag},{10910,14115,tag},{14115,16715,"stay tuned for more."}};
    assert(replay.cardCaption(midnight + 3500, true) == " ");
    assert(replay.cardCaption(midnight + 10909, true) == " ");
    assert(replay.cardCaption(midnight + 10910, true) == tag);
    assert(replay.cardCaption(midnight + 14114, true) == tag);
    assert(replay.cardCaption(midnight + 14115, true) == "stay tuned for more.");
    assert(replay.cardCaption(midnight + 3500, false) == tag);
    bumper.music.clear();
    assert(stationClip(slideData, bumper).id.empty());
    const auto ad = at(2875);
    assert(playItemAtIndex(c, m, 4, midnight + 2875).commercial);
    assert(!channelHasNoNextItem(m, 999));
    assert(nextAfterFailedItem(c, m, ad.itemIndex, 1, midnight + 3000).unavailable);
    assert(nextAfterFirstPictureTimeout(c, m, 0, 1, midnight + 100).unavailable);
    assert(nextAfterEof(c, m, ad, ad.itemIndex, midnight + 3000).unavailable);
    assert(nextAfterFailedItem(c, m, ad.itemIndex, 1, midnight + 7875).card);
    auto show = at(10875);
    show.holdUntilBoundary("unsupported resolution");
    assert(show.cardText(midnight + 10875).find("Program unavailable") == 0);
    auto held = ad;
    held.holdUntilBoundary("unsupported resolution");
    assert(held.card && held.unavailable && held.endMs == ad.endMs);
    assert(held.cardText(midnight + 2875) == "Commercial unavailable - unsupported resolution. Next segment in 0:05");
    assert(held.cardText(midnight + 7874).find("0:01") != std::string::npos);
    assert(held.cardText(midnight + 7875).empty() && at(7875).card);
    assert(ad.scheduledSeekAt(midnight + 2874) == -1);
    assert(ad.scheduledSeekAt(midnight + 2875) == 513447);
    assert(ad.scheduledSeekAt(midnight + 4110) == 514682);
    assert(ad.scheduledSeekAt(midnight + 7875) == -1);
    assert(card.scheduledSeekAt(midnight + 900) == -1);
    assert(at(2875).commercial && !at(2875).card);
    assert(at(7875).cardText(midnight + 7875) == "Up next B");
    assert(at(2875).seekMs() == 513447 && at(3875).seekMs() == 514447);
    assert(at(7875).card && at(10875).title == "B" && !at(kDayMs).ok);
    assert(!skipToNextItem(c, m, at(10875), midnight + 10875).ok);
    assert(playItemAtIndex(c, m, 0, midnight).seekMs() == a.seekMs());

    Manifest bw;
    bw.absoluteClock = true;
    Item it;
    it.startUnix = midnight / 1000;
    it.endUnix = it.startUnix + 60;
    it.id = "test";
    it.file = "test.mp4";
    bw.items.push_back(it);
    Channel other;
    other.id = "two";
    other.section = kBackWhenSection;
    Lineup lineup;
    lineup.channels = {c, other};
    Session session;
    assert(session.setLineup(lineup) && session.setManifest(0, m) && session.setManifest(1, bw));
    const auto first = session.tv.tune(lineup, session.mans[0], midnight, 0);
    const auto second = session.tv.tune(lineup, session.mans[1], midnight + 1234, 1);
    assert(!session.tv.current(first.generation) && session.tv.current(second.generation));
    assert(second.now.ok && second.now.seekMs() == 1234 && !second.now.timetable);
    assert(!nowPlayingOrFirst(other, bw, midnight + 60000).ok);
    assert(second.now.scheduledSeekAt(midnight + 1234) == -1);
    for (int offset : {0, 900, 3000, 8000}) {
        auto info = bannerRow(c, m, midnight + offset);
        assert(info.nextTitle == "B");
        assert(info.track->programInfo == (offset == 0 ? "Story" : ""));
        assert(bannerRow(c, m, midnight + offset, nullptr, &first.now).nextTitle == "B");
    }
    assert(bannerRow(c, m, midnight).progressPct == 12);
    assert(bannerRow(c, m, midnight + 11000).nextTitle.empty());
    assert(skipToNextItem(c, m, first.now, midnight).commercial);
}
