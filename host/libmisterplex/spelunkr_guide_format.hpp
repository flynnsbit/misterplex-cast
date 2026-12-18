#pragma once

#include "spelunkr_sections.hpp"
// Format a Spelunkr / Back When guide row: a source badge + right-aligned
// dial + channel name + now-playing title. No "SPELUNKR" / "BACK WHEN" text
// column (GH#650).

#include <cstdint>
#include <string>
#include <string_view>
#include <ctime>
#include <memory>
#include <vector>

namespace misterplex::owenb_osd {

enum class GuideSource : uint8_t { None = 0, Spelunkr, BackWhen };

inline constexpr const char* kGuideSectionSpelunkr = misterplex::spelunkr::kSpelunkrSection;
inline constexpr const char* kGuideSectionBackWhen = misterplex::spelunkr::kBackWhenSection;
inline constexpr int kGuideDialCols = 4;

inline GuideSource guideSourceFromSection(std::string_view section) {
    if (section == kGuideSectionBackWhen)
        return GuideSource::BackWhen;
    if (section == kGuideSectionSpelunkr)
        return GuideSource::Spelunkr;
    return GuideSource::None;
}

inline std::string formatSpelunkrGuideText(int dial, std::string_view name, std::string_view nowTitle) {
    std::string d = std::to_string(dial);
    if (d.size() < static_cast<size_t>(kGuideDialCols))
        d.insert(0, static_cast<size_t>(kGuideDialCols) - d.size(), ' ');
    std::string line = d;
    line += "  ";
    line += name;
    if (!nowTitle.empty()) {
        line += "  ";
        line += nowTitle;
    }
    return line;
}

struct GuideCell {
    int64_t startMs, endMs;
    std::string title;
};

struct GuideTrack {
    int64_t originMs = 0, nowMs = 0, focusMs = 0, coverageEndMs = 0;
    bool playing = false;
    bool rewind = false;
    int64_t breakStartMs = 0, breakEndMs = 0;
    std::vector<GuideCell> cells;
    std::string timeRange;
    std::string programInfo;  // Selected listing while Display is open.
    std::string channelInfo;  // Nonempty only while the channel column has focus.
};

inline std::string guideTime(int64_t ms, bool suffix = true) {
    const std::time_t seconds = ms / 1000;
    std::tm local{};
    if (!localtime_r(&seconds, &local))
        return {};
    const int hour = local.tm_hour % 12;
    return std::to_string(hour ? hour : 12) + (local.tm_min < 10 ? ":0" : ":") +
           std::to_string(local.tm_min) + (suffix ? (local.tm_hour < 12 ? " AM" : " PM") : "");
}

struct FormattedGuideRow {
    std::shared_ptr<const GuideTrack> track;
    GuideSource source = GuideSource::None;
    std::string text;
    std::string dial;
    std::string channelName;
    std::string nowTitle;
    std::string nextTitle;
    int remainingMin = -1;  // minutes left in current program, or -1 if unknown
    int progressPct = -1;   // 0..100 elapsed percent, or -1 if unknown
};

inline FormattedGuideRow formatSpelunkrGuideRow(std::string_view section, int dial, std::string_view name,
                                               std::string_view nowTitle, std::string_view nextTitle = {},
                                               int remainingMin = -1, int progressPct = -1) {
    FormattedGuideRow r;
    r.source = guideSourceFromSection(section);
    r.text = formatSpelunkrGuideText(dial, name, nowTitle);
    r.dial = std::to_string(dial);
    r.channelName.assign(name.data(), name.size());
    r.nowTitle.assign(nowTitle.data(), nowTitle.size());
    r.nextTitle.assign(nextTitle.data(), nextTitle.size());
    r.remainingMin = remainingMin;
    r.progressPct = progressPct;
    return r;
}

}  // namespace misterplex::owenb_osd
