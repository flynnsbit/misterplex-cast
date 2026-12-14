#pragma once
#include "libmisterplex/spelunkr_guide_format.hpp"
#include "spelunkr/schedule.hpp"
#include "spelunkr/timetable.hpp"
#include <algorithm>

namespace misterplex::spelunkr {

// The guide never changes the play cursor or synthesizes a schedule for a
// stream. A zero time selection follows the broadcast clock.
inline constexpr int64_t kGuideQuarterMs = 15 * 60000;
inline int64_t guideOrigin(int64_t now, int64_t focus) {
    const auto base = now / kGuideQuarterMs * kGuideQuarterMs;
    return focus < base + 3 * kGuideQuarterMs ? base :
           (focus / kGuideQuarterMs - 1) * kGuideQuarterMs;
}

inline bool guideInterval(const Item& item, int64_t& start, int64_t& end) {
    if (item.rowLengthMs > 0) {
        start = item.rowStartMs;
        return addInt64(start, item.rowLengthMs, end);
    }
    int64_t a, b;
    return itemWindowSec(item, a, b) && secToMs(a, start) && secToMs(b, end);
}

inline bool guideProgram(const Item& item) {
    return !item.ad && !item.commercial && (item.rowLengthMs == 0 || item.playable);
}

// Keep only listing metadata for tomorrow. Never install it as a playback manifest.
struct GuideDay {
    struct Listing {
        int64_t start, end;
        bool program;
        std::string title, description;
    };
    std::string path;
    std::vector<Listing> rows;

    explicit GuideDay(const Manifest& man) : path(man.dayPath) {
        rows.reserve(man.items.size());
        for (const auto& item : man.items) {
            int64_t start, end;
            if (guideInterval(item, start, end))
                rows.push_back({start, end, guideProgram(item),
                                item.commercial || item.ad ? "Commercial" : item.title, item.description});
        }
    }
};

template<class Visitor>
inline void visitGuide(const Manifest& man, const GuideDay* extra, Visitor visit) {
    // Adjacent UTC files repeat the entire row straddling midnight. Keep
    // today's copy and join on time, never on a potentially repeated title.
    int64_t covered = 0;
    for (const auto& item : man.items) {
        int64_t start, end;
        if (guideInterval(item, start, end)) {
            covered = std::max(covered, end);
            visit(start, end, guideProgram(item), item.title, item.ad || item.commercial, item.description);
        }
    }
    if (extra && extra->path != man.dayPath)
        for (const auto& row : extra->rows)
            if (row.end > covered)
                visit(std::max(covered, row.start), row.end, row.program, row.title, false, row.description);
}

inline int64_t moveGuideTime(const Manifest& man, int64_t now, int64_t selected, bool later,
                             const GuideDay* extra = nullptr) {
    const auto focus = selected ? selected : now;
    const auto edge = guideOrigin(now, now);
    int64_t target = 0;
    visitGuide(man, extra, [&](int64_t start, int64_t end, bool program, const std::string&, bool, const std::string&) {
        if (!program || start - now > kDayMs)
            return;
        // Live is a stop in both directions, including during a station break.
        // Clip a partially visible past listing to the left edge of the grid.
        if (focus < now || (focus == now && !later)) {
            if (end <= edge || end > now)
                return;
            start = std::max(start, edge);
        } else if (start <= now) {
            return;
        }
        if (later ? (start > focus && (!target || start < target)) : (start < focus && start > target))
            target = start;
    });
    return target || !later || focus < now ? target : selected;
}

struct GuideRetry {
    int64_t dueMs = 0;
    int delayMs = 5000;
    void failed(int64_t nowMs) {
        dueMs = nowMs + delayMs;
        delayMs = std::min(60000, delayMs * 2);
    }
};

struct GuideSelection {
    int64_t timeMs = 0;
    bool channel = false;
    bool past = false;
    bool details = false;

    bool dismissDetails() {
        if (!details)
            return false;
        details = false;
        return true;
    }

    void followClock(int64_t now) {
        if (timeMs && (past ? timeMs < guideOrigin(now, now) : timeMs <= now)) {
            timeMs = 0;
            past = false;
        }
    }

    // A past/future selection is informational. First OK returns to live.
    bool acceptLive() {
        if (!timeMs)
            return true;
        timeMs = 0;
        past = false;
        return false;
    }

    void move(const Manifest* man, int64_t now, bool right, const GuideDay* extra = nullptr) {
        details = false;
        followClock(now);
        if (channel) {
            channel = !right;
            return;
        }
        const bool fromLiveOrPast = timeMs <= now;
        timeMs = man ? moveGuideTime(*man, now, timeMs, right, extra) : 0;
        channel = !right && fromLiveOrPast && !timeMs;
        past = timeMs && timeMs < now;
    }
};

inline owenb_osd::FormattedGuideRow timelineRow(const Channel& channel, const Manifest& man,
                                                int64_t now, int64_t selected, int64_t& refreshAt,
                                                bool channelFocus = false, const GuideDay* extra = nullptr,
                                                bool playing = false, bool details = false) {
    using namespace owenb_osd;
    auto track = std::make_shared<GuideTrack>();
    track->playing = playing;
    track->rewind = channel.family == "rewind";
    const auto focus = selected ? selected : now;
    const auto origin = guideOrigin(now, focus);
    auto guideText = [](std::string text) {
        for (auto& c : text)
            if (c == '\r' || c == '\n' || c == '\t') c = ' ';
        for (const char* dash : {"\xe2\x80\x93", "\xe2\x80\x94"}) {
            size_t pos = 0;
            while ((pos = text.find(dash, pos)) != std::string::npos)
                text.replace(pos++, 3, "-");
        }
        return text;
    };
    if (channelFocus)
        track->channelInfo = guideText(channel.description.empty() ? "No description available" : channel.description);
    track->nowMs = now;
    track->focusMs = focus;
    track->originMs = origin;
    const std::string *current = nullptr, *next = nullptr;
    bool commercial = false;
    int64_t from = 0, to = 0, nextStart = 0;
    bool timed = false;
    int64_t breakStart = 0, breakEnd = 0;
    visitGuide(man, extra, [&](int64_t start, int64_t end, bool program, const std::string& name,
                               bool ad, const std::string& description) {
        timed = true;
        track->coverageEndMs = std::max(track->coverageEndMs, end);
        if (start > now) refreshAt = std::min(refreshAt, start);
        if (end > now) refreshAt = std::min(refreshAt, end);
        if (start <= focus && focus < end) {
            current = &name;
            if (details && program && !channelFocus)
                track->programInfo = guideText(description);
            commercial = ad;
            from = start;
            to = end;
        }
        // Keep a continuous highlight through adjacent cards and ads, but
        // retain the individual segment's title, progress and refresh time.
        if (!program) {
            if (start != breakEnd)
                breakStart = start;
            breakEnd = end;
            if (breakStart <= focus && focus < end) {
                track->breakStartMs = breakStart;
                track->breakEndMs = end;
            }
            return;
        }
        if (start > focus && (!next || start < nextStart)) {
            next = &name;
            nextStart = start;
        }
        if (end > origin && start < origin + 8 * kGuideQuarterMs)
            track->cells.push_back({start, end, name});
    });
    std::string title;
    int remaining = -1, progress = -1;
    if (current) {
        title = commercial ? "Commercial" : *current;
        track->timeRange = guideTime(from, false) + " - " + guideTime(to);
        if (focus == now) {
            remaining = int(std::min<int64_t>(9999, (to - now - 1) / 60000 + 1));
            progress = int(100.0 * (now - from) / (to - from));
        }
    } else if (!timed && !man.items.empty()) {
        const auto live = nowPlayingOrFirst(channel, man, now);
        title = focus == now && live.ok && !live.title.empty() ? live.title : "Live stream";
    } else {
        title = man.items.empty() ? "Loading..." : "No listing";
    }
    auto row = formatSpelunkrGuideRow(channel.section, channel.dial, channel.name, title,
                                      next ? *next : "", remaining, progress);
    row.track = std::move(track);
    return row;
}

// Banners describe the next show. Playback still advances through every ad.
inline owenb_osd::FormattedGuideRow bannerRow(const Channel& ch, const Manifest& man, int64_t now,
                                              const GuideDay* extra = nullptr, const NowPlaying* tuned = nullptr) {
    if (!man.dayPath.empty()) {
        int64_t refresh = now + 15000;
        return timelineRow(ch, man, now, 0, refresh, false, extra, false, true);
    }
    // Legacy streams and Back When may lack timetable rows.
    auto row = owenb_osd::formatSpelunkrGuideRow(ch.section, ch.dial, ch.name, "");
    const auto cur = tuned && tuned->ok ? *tuned : nowPlayingOrFirst(ch, man, now);
    if (!cur.ok)
        return row;
    row.nowTitle = cur.title;
    if (!cur.firstItemFallback && cur.durationMs > 0) {
        row.remainingMin = int((std::max<int64_t>(0, cur.remainingMs) + 59999) / 60000);
        row.progressPct = int(std::clamp<int64_t>(cur.offsetMs * 100 / cur.durationMs, 0, 100));
    }
    const auto next = skipToNextItem(ch, man, cur, now);
    if (next.ok && next.itemIndex != cur.itemIndex)
        row.nextTitle = next.title;
    return row;
}
} // namespace misterplex::spelunkr
