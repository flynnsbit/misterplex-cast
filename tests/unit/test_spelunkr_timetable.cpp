// g++ -std=c++17 -Ihost -Iarm/misterplexd tests/unit/test_spelunkr_timetable.cpp -o /tmp/timetable && /tmp/timetable
#include "spelunkr/timetable.hpp"
#include "spelunkr/fe.hpp"
#include <cassert>

using namespace misterplex::spelunkr;

int main() {
    constexpr int64_t midnight = 1797120000000;
    assert(utcDay(midnight - 1) == "2026-12-12");
    assert(utcDay(midnight) == "2026-12-13");
    DayPaths paths;
    const std::string index = R"({"format":1,"engine":5,"channels":{
        "one":{"days":{"2026-12-13":"timetable/one/2026-12-13-abc.json"}},
        "two":{"days":{"2026-12-13":"timetable/two/2026-12-13-../bad.json"}}}})";
    assert(parseDayPaths(index, utcDay(midnight), paths));
    assert(paths.size() == 1 && paths.count("one"));
    assert(!parseDayPaths(index, utcDay(midnight - 1), paths));

    const std::string body = R"({"format":1,"engine":5,"channel":"one","day":"2026-12-13","rows":[
        {"type":"tape","startMs":1797119999875,"lengthMs":1000,"inMs":50,
         "tape":{"url":"https://archive.org/download/id/a%20b.mp4","fileStartMs":12000,"title":"A"}},
        {"type":"break","startMs":1797120000875,"lengthMs":2000},
        {"type":"ad","startMs":1797120002875,"lengthMs":5000,
         "ad":{"url":"https://archive.org/download/ad/ads.mp4","fileStartMs":513447}},
        {"type":"upnext","startMs":1797120007875,"lengthMs":3000,"next":{"title":"B"}},
        {"type":"tape","startMs":1797120010875,"lengthMs":86389125,
         "tape":{"url":"https://archive.org/download/id2/b.mp4","title":"B"}}
    ]})";
    Manifest m;
    const auto path = paths.at("one");
    assert(parseTimetableDay(body, "one", path, midnight, m));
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
    assert(a.ok && a.title == "A" && a.file == "a b.mp4" && a.offsetMs == 125);
    assert(a.remainingMs == 875 && a.seekMs() == 12175 && stampedPlayOffsetMs(a) == a.seekMs());
    assert(at(874).remainingMs == 1 && at(875).card && at(2874).card);
    assert(nextAfterEof(c, m, at(875), 0, midnight + 875).card);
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
    assert(session.guideRows(midnight)[0].progressPct == 12);
}
