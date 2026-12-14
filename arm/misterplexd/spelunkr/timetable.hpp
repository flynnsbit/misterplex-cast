#pragma once
#include "spelunkr/backwhen.hpp"  // shared Archive URL parser
#include <cstdlib>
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

inline bool readDayPaths(const airplay::Json& root, const std::string& day, DayPaths& paths) {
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

inline bool parseDayPaths(const std::string& body, const std::string& day, DayPaths& paths,
                          const std::string& nextDay = {}, DayPaths* next = nullptr) {
    airplay::Json root;
    if (!timetableRoot(body, root) || !readDayPaths(root, day, paths))
        return false;
    if (next) {
        next->clear();
        readDayPaths(root, nextDay, *next);
    }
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

// Audio is optional. A bad cue must never invalidate the picture or the day.
inline void addStationCue(Item& it, const airplay::Json& j, int64_t stingFade = -1) {
    const auto url = jsonStr(j.get("url"));
    const auto ext = url.rfind('.');
    if (url.size() > 2048 || ext == std::string::npos ||
        (url.substr(ext) != ".mp3" && url.substr(ext) != ".m4a") ||
        url.find_first_of("\r\n\t #?\\") != std::string::npos || url.find('\0') != std::string::npos ||
        (url.rfind("https://audio.spelunkr.tv/", 0) != 0 &&
         url.rfind("https://archive.org/download/", 0) != 0))
        return;
    const bool sting = stingFade >= 0;
    const auto from = sting ? 0 : rowMillis(j.get("fromMs"));
    const auto to = rowMillis(j.get(sting ? "lengthMs" : "toMs"));
    const auto offset = rowMillis(j.get("trackOffsetMs"), 0);
    const auto in = sting ? stingFade : rowMillis(j.get("fadeInMs"), 0);
    const auto out = sting ? stingFade : rowMillis(j.get("fadeOutMs"), 0);
    if (from < 0 || from >= to || to > it.rowLengthMs || to - from > 65000 ||
        offset < 0 || offset > kDayMs || in < 0 || out < 0 || it.music.size() >= 2 ||
        (!it.music.empty() && from < it.music.back().toMs))
        return;
    double gain = 1;
    if (const auto* level = j.get("level")) {
        if (level->type != airplay::Json::Num)
            return;
        gain = std::strtod(level->str.c_str(), nullptr);
        if (!(gain > 0 && gain <= 1))
            return;
    }
    std::string credit;
    auto artist = jsonStr(j.get("artist"));
    auto title = jsonStr(j.get("title"));
    const auto license = jsonStr(j.get("license"));
    if (!artist.empty() && artist.size() <= 192 && title.size() <= 256) {
        credit = "\"" + (title.empty() ? "Untitled" : title) + "\" - " + artist;
        if (license == "pd" || license == "public-domain")
            credit += " · Public Domain";
        else if (license == "cc0")
            credit += " · CC0";
        else if (license == "by" || license == "by-sa" || license == "by-3.0" || license == "by-sa-3.0") {
            credit += license.find("-sa") == std::string::npos ? " · CC BY " : " · CC BY-SA ";
            credit += license.find("3.0") == std::string::npos ? "4.0" : "3.0";
            credit += " · Clip used";
        }
    }
    it.music.push_back({url, from, to, offset, in, out, gain, std::move(credit)});
}

// The website aligns a playOn clip's OUT point with the end of the
// channel music. "under" extends the initial run without captions.
inline StationClip stationClip(const airplay::Json& slides, const Item& it) {
    StationClip clip;
    for (const auto& s : slides.arr) {
        if (jsonStr(s.get("phase")) != "channel")
            continue;
        const auto from = rowMillis(s.get("startMs")), end = rowMillis(s.get("endMs"));
        if (from < 0 || end <= from || end > it.rowLengthMs)
            return {};
        if (!clip.id.empty()) {
            if (from == clip.hideTextUntilMs && jsonStr(s.get("under")) == "true")
                clip.hideTextUntilMs = end;
            continue;
        }
        const auto* to = s.get("clipTo");
        if (!to || to->type != airplay::Json::Num || !(to->num > 0 && to->num <= 86400) ||
            jsonStr(s.get("playOn")) != "true")
            continue;
        const auto url = jsonStr(s.get("clip"));
        if (!hostAllowed(url) || !parseArchiveItemUrl(url, clip.id, clip.file))
            return {};
        clip.fromMs = from;
        clip.fileEndMs = static_cast<int64_t>(to->num * 1000 + 0.5);
        clip.hideTextUntilMs = jsonStr(s.get("wordsOver")) == "true" ? from : end;
        for (const auto& cue : it.music)
            if (cue.fromMs == from)
                clip.toMs = cue.toMs;
        if (clip.toMs < end || clip.fileStartMs() < 0)
            return {};
    }
    return clip;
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
            it.commercial = type == "ad";
            it.title = type == "ad" ? "A word from the past" : jsonStr(media->get("title"));
            if (!it.commercial)
                it.description = jsonStr(media->get("description"));
            it.year = jsonStr(media->get("year"));
            it.moov = rowMillis(media->get("moov"), 0);
        } else if (type == "break" || type == "upnext") {
            it.playable = false;
            if (const auto* music = row.get("music"))
                for (const auto& cue : music->arr)
                    addStationCue(it, cue);
            if (const auto* sting = row.get("sting"))
                addStationCue(it, *sting, rowMillis(row.get("fadeMs"), 0));
            const auto standby = rowMillis(row.get("standByMs"), 0);
            if (standby > 0 && standby <= it.rowLengthMs)
                it.slides.push_back({0, standby, "PLEASE STAND BY"});
            if (const auto* slides = row.get("slides")) {
                it.clip = stationClip(*slides, it);
                for (const auto& slide : slides->arr) {
                    const auto start = rowMillis(slide.get("startMs"));
                    const auto end = rowMillis(slide.get("endMs"));
                    auto text = jsonStr(slide.get("text"));
                    if (start >= 0 && start < end && end <= it.rowLengthMs &&
                        !text.empty() && text.size() <= 512)
                        it.slides.push_back({start, end, std::move(text)});
                }
            }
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
