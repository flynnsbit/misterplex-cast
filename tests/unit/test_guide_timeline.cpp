#include "libmisterplex/owenb_osd_renderer.hpp"
#include "spelunkr/guide_timeline.hpp"
#include <cassert>

using namespace misterplex::owenb_osd;
using namespace misterplex::spelunkr;

int main() {
    constexpr int64_t base = 1797206400000LL, minute = 60000;
    Channel ch;
    ch.section = kSpelunkrSection;
    ch.dial = 302;
    ch.name = "Come On Down";
    Manifest man;
    auto add = [&](int start, int duration, const char* title) -> Item& {
        Item i;
        i.rowStartMs = base + start * minute;
        i.rowLengthMs = duration * minute;
        i.title = title;
        man.items.push_back(i);
        return man.items.back();
    };
    add(-5, 15, "First").description = "An episode\nsummary";
    add(10, 1, "Station break").playable = false;
    add(11, 2, "Ad").commercial = true;
    add(13, 20, "Second").description = "Later episode";
    add(33, 87, "Second");
    add(120, 30, "Outside");
    const auto now = base + 5 * minute;
    int64_t refresh = now + 15 * minute;
    // A row is visible before its schedule arrives, then fills in place.
    const auto loading = timelineRow(ch, Manifest{}, now, 0, refresh);
    assert(loading.dial == "302" && loading.channelName == ch.name);
    assert(loading.nowTitle == "Loading..." && loading.track->cells.empty());
    auto live = timelineRow(ch, man, now, 0, refresh);
    assert(refresh == base + 10 * minute);
    assert(live.nowTitle == "First" && live.nextTitle == "Second");
    auto synopsis = [&](int64_t focus) {
        return timelineRow(ch, man, now, focus, refresh, false, nullptr, false, true).track->programInfo;
    };
    assert(live.track->programInfo.empty());
    assert(synopsis(0) == "An episode summary");
    assert(synopsis(base + 13 * minute) == "Later episode");
    for (int t : {10, 11, 33})
        assert(synopsis(base + t * minute).empty());
    assert(live.remainingMin == 5 && live.progressPct == 66);
    assert(live.track->cells.size() == 3 && live.track->originMs == base);
    const auto& cells = live.track->cells;
    assert(cells[1].startMs - cells[0].endMs == 3 * minute);
    assert(cells[2].startMs == cells[1].endMs);
    assert(guideEdge(cells[0].startMs, base, 60 * minute, 420) == 0);
    assert(guideEdge(cells[1].startMs, base, 60 * minute, 420) == 91);
    assert(guideEdge(cells[2].endMs, base, 60 * minute, 420) == 420);
    GuideRetry retry;
    for (int delay : {5000, 10000, 20000, 40000, 60000, 60000}) {
        retry.failed(now);
        assert(retry.dueMs == now + delay);
    }
    assert(live.track->breakEndMs == 0);
    for (int t : {10, 11, 12}) {
        auto gapRow = timelineRow(ch, man, base + t * minute, 0, refresh);
        assert(gapRow.track->breakStartMs == base + 10 * minute);
        assert(gapRow.track->breakEndMs == base + 13 * minute);
        assert(gapRow.nextTitle == "Second");
    }
    assert(timelineRow(ch, man, base + 13 * minute, 0, refresh).track->breakEndMs == 0);
    auto later = moveGuideTime(man, now, 0, true);
    assert(later == cells[1].startMs);
    assert(moveGuideTime(man, now, later, true) == cells[2].startMs);
    assert(moveGuideTime(man, now, later, false) == 0);
    auto future = timelineRow(ch, man, now, later, refresh);
    assert(future.nowTitle == "Second" && future.progressPct == -1);
    assert(timelineRow(ch, man, base + 11 * minute, 0, refresh).nowTitle == "Commercial");
    assert(timelineRow(ch, man, base + 150 * minute, 0, refresh).nowTitle == "No listing");
    assert(guideOrigin(now, base + 120 * minute) == base + 105 * minute);
    assert(man.items.size() == 6 && man.items[2].commercial);

    // Left may reach a clipped show, never an earlier viewport. Live is
    // always a stop between past and future, even during an ad.
    GuideSelection cursor;
    cursor.details = true;
    assert(cursor.dismissDetails() && !cursor.dismissDetails());
    cursor.details = true;
    const auto adTime = base + 11 * minute;
    cursor.move(&man, adTime, false);
    assert(cursor.past && cursor.timeMs == base && !cursor.channel && !cursor.details);
    auto old = timelineRow(ch, man, adTime, cursor.timeMs, refresh, false, nullptr, true);
    assert(old.nowTitle == "First" && old.track->playing && !live.track->playing);
    assert(old.track->originMs == base && old.track->focusMs < old.track->nowMs);
    cursor.followClock(adTime + 15000);
    assert(cursor.past && !cursor.acceptLive() && cursor.acceptLive());
    cursor.move(&man, adTime, false);
    cursor.move(&man, adTime, true);
    assert(!cursor.timeMs && !cursor.channel);
    cursor.move(&man, adTime, true);
    assert(cursor.timeMs == later && !cursor.acceptLive() && cursor.acceptLive());
    cursor.move(&man, adTime, true);
    cursor.followClock(later);
    assert(cursor.timeMs == 0 && !cursor.past);
    cursor.move(&man, later, false);
    assert(cursor.past && cursor.timeMs == base);
    cursor.move(&man, later, false);
    assert(cursor.channel && !cursor.timeMs);
    cursor.move(&man, later, true);
    cursor.move(&man, later, false);
    cursor.followClock(base + 15 * minute);
    assert(!cursor.past && !cursor.timeMs);
    cursor.move(&man, base + 15 * minute, false);
    assert(cursor.channel);

    GuideSelection selection;
    selection.move(&man, now, true);
    assert(selection.timeMs == later && !selection.channel);
    selection.move(&man, now, false);
    assert(!selection.timeMs && !selection.channel);
    selection.move(&man, now, false);
    assert(selection.channel);
    selection.move(nullptr, now, false);
    assert(selection.channel);
    assert(live.track->channelInfo.empty());
    Lineup lineup;
    assert(parseLineup(R"({"engine":5,"channels":[{"id":"test","name":"Example","dial":302,"description":"One — two"}]})", lineup));
    assert(lineup.channels.size() == 1);
    auto about = timelineRow(lineup.channels.front(), man, now, 0, refresh, true);
    assert(about.track->channelInfo == "One - two" && about.nowTitle == "First");
    assert(!timelineRow(ch, man, now, 0, refresh, true).track->channelInfo.empty());
    selection.move(nullptr, now, true);
    assert(!selection.channel && selection.timeMs == 0);

    // The last show is repeated in both files. The next show has the
    // same title, but must remain distinct with a break between them.
    Manifest today, tomorrow;
    today.dayPath = "today";
    tomorrow.dayPath = "tomorrow";
    Item repeated;
    repeated.title = "Repeat";
    repeated.rowStartMs = base - 10 * minute;
    repeated.rowLengthMs = 15 * minute;
    today.items.push_back(repeated);
    tomorrow.items.push_back(repeated);
    Item gap;
    gap.rowStartMs = base + 5 * minute;
    gap.rowLengthMs = 37515;
    gap.playable = false;
    gap.title = "Station break";
    tomorrow.items.push_back(gap);
    const auto nextStart = gap.rowStartMs + gap.rowLengthMs;
    repeated.description = "Tomorrow";
    repeated.rowStartMs = nextStart;
    tomorrow.items.push_back(repeated);
    GuideDay extra(tomorrow);
    const auto before = base - minute;
    auto joined = timelineRow(ch, today, before, 0, refresh, false, &extra);
    assert(joined.track->cells.size() == 2);
    assert(joined.track->cells[1].startMs == nextStart);
    assert(joined.track->cells[0].endMs == gap.rowStartMs);
    assert(timelineRow(ch, today, before, nextStart, refresh, false, &extra, false, true)
               .track->programInfo == "Tomorrow");
    assert(bannerRow(ch, today, before, &extra).nextTitle == joined.nextTitle);
    assert(joined.nextTitle == "Repeat");
    assert(moveGuideTime(today, before, 0, true, &extra) == nextStart);
    assert(moveGuideTime(today, before, nextStart, false, &extra) == 0);
    assert(moveGuideTime(today, before, 0, true) == 0);
    assert(timelineRow(ch, today, base, gap.rowStartMs, refresh, false, &extra).nowTitle == gap.title);
    assert(timelineRow(ch, tomorrow, base, 0, refresh, false, &extra).track->cells.size() == 2);
    assert(today.items.size() == 1 && today.dayPath == "today");

    Manifest bw;
    ch.section = kBackWhenSection;
    assert(timelineRow(ch, bw, now, 0, refresh).track->cells.empty());
    Item item;
    item.title = "News";
    item.startUnix = base / 1000;
    item.endUnix = item.startUnix + 3600;
    bw.items.push_back(item);
    auto news = timelineRow(ch, bw, now, 0, refresh);
    assert(news.source == GuideSource::BackWhen && news.track->cells.size() == 1);
    assert(news.track->cells.front().endMs == base + 60 * minute);
    bw.items.front().startUnix = 0;
    assert(timelineRow(ch, bw, now, later, refresh).track->cells.empty());
    for (int h : {240, 480, 720}) {
        Raster r;
        r.w = r.picW = h == 720 ? 1280 : 720;
        r.h = r.picH = h;
        r.interlaced = h == 480;
        const auto layout = layoutFor(r);
        const auto g = planSpelunkrGuide(layout);
        UiState ui;
        ui.spelunkrGuide.open = true;
        ui.spelunkrGuide.cursor = 0;
        ui.spelunkrGuide.rows.resize(1);
        auto& row = ui.spelunkrGuide.rows.front();
        row.dial = "302";
        row.nowTitle = live.nowTitle;
        row.track = live.track;
        row.source = GuideSource::Spelunkr;
        const auto grid = contentKey(ui, layout);
        Surface a, b;
        paint(a, ui, layout, planFrame(ui, layout));
        auto recorded = ch;
        recorded.family = "rewind";
        row.track = timelineRow(recorded, man, now, 0, refresh).track;
        assert(row.track->rewind && !live.track->rewind);
        assert(contentKey(ui, layout) != grid);
        paint(b, ui, layout, planFrame(ui, layout));
        assert(a.px != b.px); // REWIND fits next to even a three-digit dial
        row.track = timelineRow(ch, man, now, 0, refresh, false, nullptr, false, true).track;
        assert(contentKey(ui, layout) != grid);
        paint(b, ui, layout, planFrame(ui, layout));
        assert(a.px != b.px);
        const int pitch = evenUp(g.chFont.height() + (g.is240p ? 2 : 4), layout.evenLines);
        const auto lines = wrapGuideLines(g.chFont, std::string(240, 'W'), g.gridRect.w - 4*g.innerPad, 100);
        assert(int(lines.size()) * pitch + g.rowTopPad <= g.gridRect.h);
        assert(g.visibleRows >= 4 && g.gridRect.bottom() <= g.panel.bottom());
        assert(g.rowTopPad + g.showFont.height() * 2 + g.rowMidGap + g.border <= g.rowH);
        assert(!r.interlaced || !(g.rowH % 2));
    }
}
