#pragma once
#include "spelunkr/backwhen.hpp"  // shared Archive URL parser
#include <ctime>
#include <unordered_map>

namespace misterplex::spelunkr {

inline constexpr int64_t kDayMs = 86400000;
using DayPaths = std::unordered_map<std::string, std::string>;

inline std::string utcDay(int64_t ms) {
    const std::time_t sec = ms / 1000;
    std::tm utc{};
    char day[11]{};
    if (!gmtime_r(&sec, &utc) || !std::strftime(day, sizeof(day), "%Y-%m-%d", &utc))
        return {};
    return day;
}

inline bool timetableRoot(const std::string& body, airplay::Json& root) {
    return airplay::parseJson(body, root) && jsonStr(root.get("format")) == "1" &&
           jsonStr(root.get("engine")) == "5";
}

inline bool parseDayPaths(const std::string& body, const std::string& day, DayPaths& paths) {
    airplay::Json root;
    if (!timetableRoot(body, root))
        return false;
    const auto* channels = root.get("channels");
    if (!channels || channels->type != airplay::Json::Obj)
        return false;
    DayPaths parsed;
    for (const auto& channel : channels->obj) {
        const auto* days = channel.second.get("days");
        if (!days)
            continue;
        const auto path = jsonStr(days->get(day));
        const auto prefix = "timetable/" + channel.first + "/" + day + "-";
        if (path.size() <= prefix.size() + 5 || path.size() > 256 || path.rfind(prefix, 0) != 0 ||
            path.compare(path.size()-5, 5, ".json") != 0 || path.find("..") != std::string::npos ||
            path.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_./") !=
                std::string::npos)
            continue;
        parsed[channel.first] = path;
    }
    if (parsed.empty())
        return false;
    paths.swap(parsed);
    return true;
}

inline int64_t rowMillis(const airplay::Json* j, int64_t missing = -1) {
    if (!j)
        return missing;
    if (j->type != airplay::Json::Num || j->str.empty() || j->str.size() > 15 ||
        j->str.find_first_not_of("0123456789") != std::string::npos)
        return -1;
    return jsonInt(j);
}

inline bool parseTimetableDay(const std::string& body, const std::string& id, const std::string& path,
                              int64_t nowMs, Manifest& out) {
    airplay::Json root;
    if (!timetableRoot(body, root) || jsonStr(root.get("channel")) != id ||
        jsonStr(root.get("day")) != utcDay(nowMs))
        return false;
    const auto* rows = root.get("rows");
    if (!rows || rows->type != airplay::Json::Arr || rows->arr.empty())
        return false;
    Manifest man;
    man.channel = id;
    man.engine = 5;
    man.dayPath = path;
    const int64_t midnight = nowMs - nowMs % kDayMs;
    int64_t end = 0;
    for (const auto& row : rows->arr) {
        Item it;
        it.rowStartMs = rowMillis(row.get("startMs"));
        it.rowLengthMs = rowMillis(row.get("lengthMs"));
        if (it.rowStartMs <= 0 || it.rowLengthMs <= 0 || it.rowLengthMs > kDayMs ||
            (man.items.empty() ? it.rowStartMs > midnight : it.rowStartMs != end))
            return false;
        end = it.rowStartMs + it.rowLengthMs;
        const auto type = jsonStr(row.get("type"));
        if (type == "tape" || type == "ad") {
            const auto* media = row.get(type);
            if (!media)
                return false;
            const auto url = jsonStr(media->get("url"));
            if (!hostAllowed(url) || !parseArchiveItemUrl(url, it.id, it.file))
                return false;
            const int64_t base = rowMillis(media->get("fileStartMs"), 0);
            const int64_t in = rowMillis(row.get("inMs"), 0);
            if (base < 0 || in < 0 || base + in + it.rowLengthMs > kScheduleMaxSaneOffsetMs)
                return false;
            it.fileBaseMs = base + in;
            it.title = type == "ad" ? "A word from the past" : jsonStr(media->get("title"));
            it.year = jsonStr(media->get("year"));
            it.moov = rowMillis(media->get("moov"), 0);
        } else if (type == "break" || type == "upnext") {
            it.playable = false;
            it.title = type == "break" ? "Station break" : "Up next";
            if (type == "upnext" && row.get("next"))
                it.title += " " + jsonStr(row.get("next")->get("title"));
        } else {
            return false;
        }
        man.items.push_back(std::move(it));
    }
    if (end < midnight + kDayMs)
        return false;
    out = std::move(man);
    return true;
}

}  // namespace misterplex::spelunkr
