#pragma once
// OWENB-P1B T6: the ARM overlay renderer (ARM-RENDERER-SPEC-1017 §1, §5, §6) -- host-testable.
//
//   UiBus      MediaPlayer's writes (show / skip / pause / seek / toast / chip / error / menu) under a
//              mutex + condvar + generation; resolve(now) applies the timers (§3, §6).
//   Renderer   one tick: read the core's status (word 46 ovl_*, 47 / 80 / 30 raster), lay out, draw
//              the back page, show it; never touch a page the core may still read: a page is
//              written again only after ovl_gen >= the generation that retired it (signed compare,
//              hps/lib/h264ring.c:823-842 h264ring_overlay_wait). Refused (ovl_state 2) -> log
//              ovl_err and hide. Double-buffered 8888 when fb0 allows (Decision 2); else one page:
//              hide, wait for the core, draw, show -- one blank frame a redraw (Decision 3), a
//              runtime path (PagePlan::buf == Single), never the default.
//   Aspect     (0006) moved out: owenb_aspect_guard.hpp saves the user's Analog Aspect, asks for
//              Letterbox (Decision 1) and restores the user's value at the session's end.
//   OsdThread  the loop: redraw only on a new content key, at most 8 Hz; 2 ms polls while a flip is
//              pending (§6).
// The pages are fb0 (h264ring_fb_map), never /dev/mem: 0x31600000 (the idle framebuffer) is not in
// [H264RING_FB_BYTE, + FB_SIZE) = [0x22000000, 0x22800000) and nothing here can address it.

#include "idle_raster_credible.hpp"
#include "owenb_osd_draw.hpp"
#include "service_switch.hpp"
#include "pause_dim.hpp"
#include "spelunkr/banner.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <thread>

namespace misterplex::owenb_osd {

// What the renderer reads from the core each tick.
struct OvlStatus {
    bool valid = false;
    uint32_t gen = 0;
    unsigned state = H264RING_OVL_S_OFF;
    unsigned err = 0;
    bool at = false;
    Raster raster;
    unsigned osdAnalogAspect = 0;
    unsigned osdAspect = 0;   // 0008: word 27 OSD_ASPECT, the menu's Aspect Ratio (0 Auto, 1 4:3, 2 16:9)
    unsigned osdVideoOut = 0; // word 27 OSD_VIDEO_OUT: 0 Auto, 1 Interlaced, 2 Progressive, 3 Native
    unsigned setSeq = 0;   // word 30 SET_SEQ: the last settings request consumed (h264ring_layout.h:414-416)
    unsigned setErr = 0;   // word 27 SET_ERR: its result, 0 applied (h264ring_layout.h:372-374)
    bool session = false;
};

// The daemon's h264ring handle, as the renderer uses it (OwenbRing's overlay methods: each takes
// the ring mutex for microseconds, §1). Tests implement it with a fake core.
class IOverlayPort {
public:
    virtual ~IOverlayPort() = default;
    virtual int show(const struct ::h264ring_overlay& o) = 0;   // generation > 0 or -errno
    virtual int hide() = 0;
    virtual OvlStatus status() = 0;
    virtual int requestSettings(unsigned mask, const unsigned values[H264RING_OPT_COUNT]) = 0;
    virtual int clearSettings() = 0;
};

// fb0 as h264ring_fb_map returned it (h264ring.h:318-330).
struct FbMap {
    uint8_t* virt = nullptr;
    uint32_t phys = 0;
    uint32_t len = 0;
};

inline bool genReached(uint32_t acked, uint32_t gen) { return int32_t(acked - gen) >= 0; }

// The timed UI state (§3): what MediaPlayer sets, with the instants things expire.
struct UiModel {
    static constexpr int64_t kBarMs = 4000;      // Playing: shown 4 s after a show / skip
    static constexpr int64_t kSettleMs = 500;    // the seek's ghost knob
    static constexpr int64_t kScrubThumbMs = 4000; // preview stays up long enough to see on 480i
    static constexpr int64_t kToastMs = 3000;
    static constexpr int64_t kChipMs = 5000;     // the spec gives no time for the chip (gaps G6)
    static constexpr int64_t kTransportMs = 1500;
    static constexpr int64_t kErrorMs = 15000;   // T7: an error screen, then back to the idle card (gaps G17)

    bool presented = false, paused = false, buffering = false;
    // GH#648: sticky once a picture has been shown for this tune. Survives
    // presented being cleared. Only armPlayPending (a new tune) or an explicit
    // end-to-landing may clear it. resolve() must not show Open the Guide
    // while this is set.
    bool hadPicture = false;
    std::string serviceNotice;
    bool serviceFailed = false;
    int bufferingPct = -1;
    std::string statusText;     // NET_RESUME reconnect banner; empty keeps "BUFFERING..."
    int64_t positionMs = 0, durationMs = 0, bufferedMs = -1;
    std::string title;
    int64_t barUntilMs = 0;
    std::string transport;
    int64_t transportUntilMs = 0;
    int64_t seekTargetMs = -1, seekSettleUntilMs = 0;
    std::shared_ptr<const ScrubThumb> scrubThumb;
    std::string castController;
    int64_t chipUntilMs = 0;
    struct Toast {
        std::string text;
        int64_t untilMs;
    };
    std::deque<Toast> toasts;
    ErrorScreen error = ErrorScreen::None;
    std::string errorDetail;
    int64_t errorUntilMs = 0;   // T7: 0 = until cleared
    // Spelunkr TV chrome on this overlay (2 s opaque + 0.4 s fade, overlay clock).
    std::string spelunkrDial, spelunkrName, spelunkrTitle;
    GuideSource spelunkrSource = GuideSource::None;
    std::string spelunkrNextTitle;
    std::string spelunkrSynopsis;  // Nonempty while the viewer has pinned program info.
    int spelunkrRemainingMin = -1;
    int spelunkrProgressPct = -1;
    std::string spelunkrBannerClock;
    bool spelunkrTuning = false;
    bool scheduledBreak = false;  // retain pending/first-picture handling without a channel-change cue
    bool spelunkr = false;
    std::string stationCredit, stationText;
    bool stationVideo = false;
    bool adBreak = false;       // N14: full-screen stand-by card while Pluto's ad pod is dropped
    misterplex::AirplayNowPlayingState airplayAudio;
    int64_t bannerShowUntilMs = 0;
    int64_t bannerGoneMs = 0;
    void clearSpelunkrBannerFields() {
        scheduledBreak = false;
        spelunkrTuning = false;
        spelunkrDial.clear();
        spelunkrName.clear();
        spelunkrTitle.clear();
        spelunkrSource = GuideSource::None;
        spelunkrNextTitle.clear();
        spelunkrSynopsis.clear();
        spelunkrRemainingMin = -1;
        spelunkrProgressPct = -1;
        spelunkrBannerClock.clear();
        bannerShowUntilMs = 0;
        bannerGoneMs = 0;
    }
    // First picture starts the 2 s overlay-clock banner hide.
    // Clearing the banner here left it up forever when the clear missed.
    void armSpelunkrBannerHide(int64_t now) {
        spelunkrTuning = false;
        if (spelunkrDial.empty()) {
            bannerShowUntilMs = 0;
            bannerGoneMs = 0;
            return;
        }
        if (spelunkrTitle.empty() && !title.empty())
            spelunkrTitle = title;
        if (!spelunkrSynopsis.empty())
            return;  // Display pinned the description before the first picture.
        bannerShowUntilMs = now + misterplex::spelunkr::kSpelunkrBannerMs;
        bannerGoneMs = now + misterplex::spelunkr::kSpelunkrBannerMs + misterplex::spelunkr::kSpelunkrBannerFadeMs;
    }
    bool spelunkrGuideOpen = false;
    int spelunkrGuideCursor = -1;
    int spelunkrGuideViewStart = 0;
    std::string spelunkrGuideClock;
    std::vector<LibraryRow> spelunkrGuideRows;
    Menu menu;
    bool idle = false;          // T7: the idle session (no play): the idle card
    // PLAY-PENDING: accepted play/cast, waiting for the first HDMI picture.
    // The big chevron is up; the status card and PlexUI surface stay off.
    // pendingLabel is the source line ("Loading YouTube..."). Empty keeps the chevron alone.
    bool pending = false;
    uint64_t pendingGen = 0;    // play generation that armed the cue (0 none)
    std::string pendingLabel;
    std::string idleHint, idleName;
    // AMBIENT deck. Empty unless the flag is on and a fetch published cards.
    std::shared_ptr<const misterplex::AmbientDeck> ambient;
    int64_t ambientEpochMs = 0;
    LibraryPage library;        // 0010: the daemon's browser, published by MediaPlayer (obLibraryPublish)
    std::shared_ptr<const FullSurface> surface;   // OB port: PlexUI's frame (null: closed)
    std::string caption1, caption2;
    bool captionArmed = false;
    int captionCue = -1;
    int64_t captionStreamId = 0;
    int64_t captionMediaMs = 0;
    MarkerOverlay marker;
    OverscanView overscan;
    // Playback ended (UI stop, cast stop, EOF, error, idle): no caption text and no reserved caption band stays.
    void clearCaptions() {
        caption1.clear();
        caption2.clear();
        captionArmed = false;
        captionCue = -1;
        captionStreamId = 0;
        captionMediaMs = 0;
    }

    // A tune can finish opening the stream while the viewer browses.
    // The guide belongs to the Live TV session, independent of the decoder.
    void resetForPlayback(bool liveTv) {
        UiModel fresh;
        fresh.spelunkr = liveTv;
        // The stream opens between Display and first picture. Carry only
        // details pinned for this pending tune, never a previous program.
        if (liveTv && pending && spelunkrTuning && !scheduledBreak)
            fresh.spelunkrSynopsis = std::move(spelunkrSynopsis);
        if (liveTv && spelunkrGuideOpen) {
            fresh.spelunkrGuideOpen = true;
            fresh.spelunkrGuideCursor = spelunkrGuideCursor;
            fresh.spelunkrGuideViewStart = spelunkrGuideViewStart;
            fresh.spelunkrGuideClock = std::move(spelunkrGuideClock);
            fresh.spelunkrGuideRows = std::move(spelunkrGuideRows);
        }
        *this = std::move(fresh);
    }

    UiState resolve(int64_t now) const {
        auto applySpelunkrChrome = [&](UiState &u) {
            u.spelunkr = spelunkr;
            // GH#410: a hide deadline always wins. Stuck spelunkrTuning used to keep
            // the bar opaque after first picture if the stamp ran but tuning stuck.
            const bool timed = bannerGoneMs > 0;
            const bool show = !scheduledBreak && !spelunkrDial.empty() &&
                              (timed ? now < bannerGoneMs : spelunkrTuning || !spelunkrSynopsis.empty());
            if (show) {
                u.spelunkrBanner.on = true;
                u.spelunkrBanner.dial = spelunkrDial;
                u.spelunkrBanner.name = spelunkrName;
                u.spelunkrBanner.title = spelunkrTitle;
                u.spelunkrBanner.description = spelunkrSynopsis;
                u.spelunkrBanner.source = spelunkrSource;
                u.spelunkrBanner.nextTitle = spelunkrNextTitle;
                u.spelunkrBanner.remainingMin = spelunkrRemainingMin;
                u.spelunkrBanner.progressPct = spelunkrProgressPct;
                u.spelunkrBanner.clockText = spelunkrBannerClock;
                u.spelunkrBanner.tuning = spelunkrTuning;
                if (!timed || now < bannerShowUntilMs)
                    u.spelunkrBanner.alpha = 255;
                else {
                    const int64_t fade = bannerGoneMs - bannerShowUntilMs;
                    const int64_t left = bannerGoneMs - now;
                    u.spelunkrBanner.alpha = fade > 0 ? uint8_t(std::max<int64_t>(0, left * 255 / fade)) : 0;
                }
            }
            u.spelunkrGuide.open = spelunkrGuideOpen && !menu.open && !overscan.open;
            u.spelunkrGuide.cursor = spelunkrGuideCursor;
            u.spelunkrGuide.viewStart = spelunkrGuideViewStart;
            u.spelunkrGuide.clockText = spelunkrGuideClock;
            u.spelunkrGuide.rows = spelunkrGuideRows;
            if (adBreak || (!stationText.empty() && spelunkrTuning) ||
                u.spelunkrGuide.open || menu.open || overscan.open || library.open ||
                (error != ErrorScreen::None && (errorUntilMs == 0 || now < errorUntilMs)))
                u.spelunkrBanner = {};  // GH#410: other chrome; do not stack the 2 s bar
        };
        if (!serviceNotice.empty()) {
            UiState s;
            if (serviceFailed) {
                s.error = ErrorScreen::StreamError;
                s.errorDetail = serviceNotice;
            } else {
                s.pending = true;
                s.pendingLabel = serviceNotice;
            }
            applySpelunkrChrome(s);
#ifndef MUT_NOTICE_KEEPS_SPELUNKR_CHROME
            if (!serviceFailed) {
                // Spelunkr to Plex: the SWITCHING card is the same card Plex paints for the flip to Live TV.
                // With the Spelunkr flag still set, paint() took its LIVE TV / OPEN THE GUIDE landing for the
                // pending notice, so the operator saw that landing until the Plex daemon came up (~10 s).
                s.spelunkr = false;
                s.spelunkrStatic = false;
                s.spelunkrGuide = {};   // GH#410: the 2 s channel banner (if still armed) is kept
            }
#endif
            return s;
        }
        if (overscan.open) {
            UiState o;
            o.overscan = overscan;
            applySpelunkrChrome(o);
            return o;
        }
        UiState s;
        s.title = title;
        s.positionMs = positionMs;
        s.durationMs = durationMs;
        s.bufferedMs = bufferedMs;
        s.bufferingPct = bufferingPct;
        s.statusText = statusText;
        s.menu = menu;
        if (error != ErrorScreen::None && (errorUntilMs == 0 || now < errorUntilMs)) {
            s.error = error;
            s.errorDetail = errorDetail;
            applySpelunkrChrome(s);
            return s;
        }
        // Chevron only, until the first-picture callback clears pending. A previous
        // play's presented flag (and buffering) must not hide this cue or replace it
        // with the thin BUFFERING bar.
        if (pending) {
            UiState p;
            p.pending = !spelunkrTuning;
            p.pendingLabel = pendingLabel;
            p.spelunkrStatic = false;
            applySpelunkrChrome(p);
            return p;
        }
        // GH#410: Spelunkr chrome is the channel banner. The Plex 4 s play bar
        // outlasts the 2 s hide and looks like the banner never went away.
        if (!spelunkr) {
            if (buffering)
                s.bar = Bar::Buffering;
            else if (now < seekSettleUntilMs)
                s.bar = Bar::Seeking;
            else if (paused)
                s.bar = Bar::Paused;   // pinned
            else if (presented && now < barUntilMs)
                s.bar = Bar::Playing;
        }
        if (!spelunkr && now < seekSettleUntilMs) {
            s.seekTargetMs = seekTargetMs;
            if (scrubThumb && scrubThumb->visible())
                s.scrubThumb = scrubThumb;
        }
        if (!spelunkr && now < transportUntilMs)
            s.transport = transport;
        if (!spelunkr && now < chipUntilMs)
            s.chip = castController;
        if (idle && !presented && !hadPicture && !buffering) {
            s.idle = true;
            s.idleHint = idleHint;
            s.idleName = idleName;
        }
        s.library = library;
        if (!s.idle) {
            s.caption1 = caption1;
            s.caption2 = caption2;
            s.captionArmed = captionArmed;
            s.captionCue = captionCue;
            s.captionStreamId = captionStreamId;
            s.captionMediaMs = captionMediaMs;
            s.marker = marker;
        }
        if (surface && !presented && !buffering)   // OB port: PlexUI over idle; never over a play
            s.surface = surface;
        if (s.idle && !s.surface && !s.menu.open && !s.library.open && error == ErrorScreen::None && ambient &&
            misterplex::ambientEnabled()) {
            const int cards = misterplex::ambientVisibleCount(*ambient);
            const int slot = misterplex::ambientSlot(now, ambientEpochMs, cards);
            if (slot >= 0) {
                s.ambient = ambient;
                s.ambientSlot = slot;
            }
        }
        for (const auto& t : toasts)
            if (now < t.untilMs)
                s.toasts.push_back(t.text);
        while (s.toasts.size() > 2)
            s.toasts.erase(s.toasts.begin());
        applySpelunkrChrome(s);
        // N14/N15: the ad-break stand-by card replaces the frozen frame (never over a pending tune or an error,
        // both returned above). The rest of the state rides along: planFrame lets menu / library / guide draw over it.
        s.stationVideo = stationVideo;
        s.stationCredit = stationCredit;
        s.stationText = stationText;
        s.adBreak = adBreak;
        if (airplayAudio.active && !adBreak) {
            s.airplayAudio = airplayAudio;
            s.airplayAudio.elapsedMs = airplayAudio.liveElapsedMs(now);
            s.idle = false;
        }
        return s;
    }

    // the next instant resolve() changes on its own (INT64_MAX: none)
    int64_t nextChange(int64_t now) const {
        int64_t n = INT64_MAX;
        // GH#410: Plex bar/skip timers must not own the OSD wake while Spelunkr
        // chrome is the channel banner.
        if (!spelunkr) {
            for (int64_t t : {barUntilMs, transportUntilMs, seekSettleUntilMs, chipUntilMs})
                if (t > now)
                    n = std::min(n, t);
        }
        for (int64_t t : {errorUntilMs, bannerShowUntilMs, bannerGoneMs})
            if (t > now)
                n = std::min(n, t);
        for (const auto& t : toasts)
            if (t.untilMs > now)
                n = std::min(n, t.untilMs);
        if (airplayAudio.active && !airplayAudio.paused && !airplayAudio.fullArt && airplayAudio.progressValid &&
            airplayAudio.durationMs > 0 && !adBreak && !pending && error == ErrorScreen::None &&
            !overscan.open && serviceNotice.empty()) {
            const int64_t cur = airplayAudio.liveElapsedMs(now);
            if (cur < airplayAudio.durationMs) {
                const int64_t rem = 1000 - (cur % 1000);
                n = std::min(n, now + std::max<int64_t>(50, rem));
            }
        }
        if (ambient && idle && !presented && !pending && !buffering && !menu.open && !library.open &&
            error == ErrorScreen::None && !surface && misterplex::ambientEnabled()) {
            const int cards = misterplex::ambientVisibleCount(*ambient);
            const int64_t at = misterplex::ambientNextChange(now, ambientEpochMs, cards);
            if (at > now)
                n = std::min(n, at);
        }
        return n;
    }
};

// MediaPlayer -> renderer (§6): every write bumps gen and wakes the renderer.
class UiBus {
public:
    void setServiceNotice(const std::string& text, bool failed = false) {
        {
            std::lock_guard<std::mutex> g(mu_);
            serviceNotice_ = text;
            serviceFailed_ = failed;
            serviceShown_.clear();
            ++gen_;
        }
        cv_.notify_all();
    }
    void noteServiceShown(const std::string& text) {
        std::lock_guard<std::mutex> g(mu_);
        if (text == serviceNotice_)
            serviceShown_ = text;
    }
    bool serviceNoticeShown(const std::string& text) const {
        std::lock_guard<std::mutex> g(mu_);
        return !text.empty() && serviceShown_ == text;
    }
    template <class F>
    void update(F&& f) {
        {
            std::lock_guard<std::mutex> g(mu_);
            f(m_);
            ++gen_;
        }
        cv_.notify_all();
    }
    void showBar(int64_t now) { update([&](UiModel& m) { m.barUntilMs = now + UiModel::kBarMs; }); }
    void setSpelunkrMode(bool on) {
        update([=](UiModel& m) {
            m.spelunkr = on;
            if (on) {
                m.idleName = misterplex::service::label(true);
                m.idleHint = "Open the Guide";
                // GH#648: after first picture, pending is already clear and
                // presented may still be false. Do not arm the landing over a
                // live or in-progress tune.
                if (!m.hadPicture && !m.presented && !m.pending && !m.spelunkrTuning && m.bannerGoneMs == 0)
                    m.idle = true;
            }
        });
    }
    // N14: Pluto ad pod dropped (on) / resumed (off). A new tune, a landing or a failed tune also clear it.
    void setStationCard(const std::string& credit, const std::string& text, bool video = false) {
        update([&](UiModel& m) {
            // Discard the tune cue on entry. Subsequent slides, credits and
            // video changes must not cancel or extend a viewer's Info timer.
            if (m.stationText.empty() || text.empty() || m.spelunkrTuning)
                m.clearSpelunkrBannerFields();
            m.stationVideo = video;
            m.stationCredit = credit;
            m.stationText = text;
        });
    }
    void setAdBreak(bool on) { update([on](UiModel& m) { m.adBreak = on; }); }
    void setAirplayAudio(const misterplex::AirplayNowPlayingState& st) {
        update([st](UiModel& m) { m.airplayAudio = st; });
    }
    void clearAirplayAudio() {
        update([](UiModel& m) { m.airplayAudio.clear(); });
    }
    void showSpelunkrLanding(const std::string& detail = {}) {
        update([&](UiModel& m) {
            m.stationVideo = false;
            m.stationCredit.clear();
            m.stationText.clear();
            m.adBreak = false;
            m.airplayAudio.clear();
            // GH#648: a live picture for this tune must not be replaced by the
            // landing. Pending (failed tune/resume) and a leftover banner clock
            // must still fall back to Open the Guide (browse-lane P1-2).
            if (m.hadPicture || (m.presented && !m.pending)) {
                std::fprintf(stderr,
                    "owenb-osd: GH#648 showSpelunkrLanding skipped (hadPicture=%d presented=%d pending=%d bannerGone=%lld)\n",
                    int(m.hadPicture), int(m.presented), int(m.pending),
                    static_cast<long long>(m.bannerGoneMs));
                return;
            }
            m.spelunkr = true;
            const auto dial = m.spelunkrDial;
            const auto name = m.spelunkrName;
            m.clearSpelunkrBannerFields();
            if (!detail.empty()) {
                m.spelunkrDial = dial.empty() ? misterplex::service::label(true) : dial;
                m.spelunkrName = name;
                m.spelunkrTitle = detail;
                m.spelunkrTuning = true;
            }
            // Landing is the background. Only the Live TV session closes the
            // guide, which may already be open when the core is verified.
            m.pending = false;
            m.pendingGen = 0;
            m.pendingLabel.clear();
            m.error = ErrorScreen::None;
            m.errorDetail.clear();
            m.errorUntilMs = 0;
            m.surface.reset();
            m.idle = true;
            m.idleName = misterplex::service::label(true);
            m.idleHint = "Open the Guide";
            m.presented = m.paused = m.buffering = false;
            m.barUntilMs = 0;
            m.clearCaptions();
        });
    }
    void flashTransport(int64_t now, const std::string& text) {
        update([&](UiModel& m) {
            m.transport = text;
            m.transportUntilMs = now + UiModel::kTransportMs;
            m.barUntilMs = now + UiModel::kBarMs;
        });
    }
    void setPlayback(bool presented, bool paused, int64_t positionMs, int64_t durationMs) {
        update([&](UiModel& m) {
            m.presented = presented;
            m.paused = paused;
            m.positionMs = positionMs;
            m.durationMs = durationMs;
        });
    }
    void setTitle(const std::string& t) { update([&](UiModel& m) { m.title = t; }); }
    void setBuffering(bool on, int pct = -1) {
        update([&](UiModel& m) {
            m.buffering = on;
            m.bufferingPct = pct;
            if (!on)
                m.statusText.clear();
        });
    }
    // Accept: card and PlexUI off, big chevron until the first picture.
    // label is the source line (pendingLoadingLine). Empty keeps the chevron alone.
    void armPlayPending(uint64_t gen, const std::string &label = {}, const std::string &dial = {},
                        const std::string &name = {}, bool scheduledBreak = false) {
        update([=](UiModel &m) {
            m.stationVideo = false;
            m.stationCredit.clear();
            m.stationText.clear();
            m.adBreak = false;
            m.airplayAudio.clear();
            m.pending = true;
            m.pendingGen = gen;
            m.pendingLabel = label;
            m.idle = false;
            m.presented = false;
            m.hadPicture = false; // new tune; landing stays off until a real end
            m.surface.reset();
            m.error = ErrorScreen::None;
            m.errorDetail.clear();
            m.errorUntilMs = 0;
            m.buffering = false;
            const bool sameDial = !dial.empty() && dial == m.spelunkrDial;
            const std::string prevTitle = sameDial ? m.spelunkrTitle : std::string{};
            const GuideSource prevSource = sameDial ? m.spelunkrSource : GuideSource::None;
            const std::string prevNext = sameDial ? m.spelunkrNextTitle : std::string{};
            const int prevRem = sameDial ? m.spelunkrRemainingMin : -1;
            const int prevPct = sameDial ? m.spelunkrProgressPct : -1;
            const std::string prevClock = sameDial ? m.spelunkrBannerClock : std::string{};
            m.clearSpelunkrBannerFields();
            m.scheduledBreak = scheduledBreak;
            m.spelunkrTuning = !dial.empty();
            m.spelunkrDial = dial;
            m.spelunkrName = name;
            if (sameDial) {
                m.spelunkrTitle = prevTitle;
                m.spelunkrSource = prevSource;
                m.spelunkrNextTitle = prevNext;
                m.spelunkrRemainingMin = prevRem;
                m.spelunkrProgressPct = prevPct;
                m.spelunkrBannerClock = prevClock;
            }
        });
    }
    // First HDMI picture of this generation. A newer accept's gen is left alone.
    // GH#410: pass overlay-clock `now` so Spelunkr starts the 2 s hide instead of dropping the bar.
    void clearPlayPending(uint64_t gen, int64_t now = 0) {
        update([gen, now](UiModel& m) {
            if (m.pendingGen != 0 && gen != m.pendingGen)
                return;
            m.pending = false;
            m.pendingGen = 0;
            m.pendingLabel.clear();
            m.idle = false;
            if (m.spelunkr) {
                m.presented = true; // GH#648: first picture is not the landing
                m.hadPicture = true;
            }
            if (m.spelunkrTuning) {
                if (now > 0)
                    m.armSpelunkrBannerHide(now);
                else
                    m.clearSpelunkrBannerFields();
            }
        });
    }
    // A tune job returned without a picture. Drop only this generation's pending
    // cue. pendingGen 0 is not a wildcard: the Guide landing already cleared
    // pending, and the first-picture path must not run over it (GH#648).
    void abandonPlayPending(uint64_t gen) {
#ifdef MUT_PENDING_CLEAR_IS_FIRST_PICTURE
        // pre-fix: the guard cleared through the first-picture path
        clearPlayPending(gen);
        return;
#endif
        update([gen](UiModel& m) {
            if (!m.pending || m.pendingGen == 0 || m.pendingGen != gen)
                return;
            m.pending = false;
            m.pendingGen = 0;
            m.pendingLabel.clear();
        });
    }
    void failSpelunkrTune(const std::string& detail) {
        update([&](UiModel& m) {
            m.stationVideo = false;
            m.stationCredit.clear();
            m.stationText.clear();
            m.adBreak = false;
            m.airplayAudio.clear();
            m.pending = false;
            m.pendingLabel.clear();
            m.buffering = false;
            m.error = ErrorScreen::None;
            m.errorDetail.clear();
            m.spelunkrTuning = true;
            m.scheduledBreak = false;
            m.spelunkrSynopsis.clear();
            m.spelunkrTitle = detail;
            m.bannerShowUntilMs = 0;
            m.bannerGoneMs = 0;
        });
    }
    bool pending() const {
        std::lock_guard<std::mutex> g(mu_);
        return m_.pending;
    }
    void setBuffered(int64_t ms) { update([&](UiModel& m) { m.bufferedMs = ms; }); }
    void seek(int64_t now, int64_t targetMs) {
        update([&](UiModel& m) {
            m.seekTargetMs = targetMs;
            m.seekSettleUntilMs = now + UiModel::kSettleMs;
            m.barUntilMs = now + UiModel::kBarMs;
            m.scrubThumb.reset();
        });
    }
    // A decoded BIF frame. Extends the seek settle so the preview stays on the
    // glass long enough to read. No frame leaves the 500 ms ghost knob.
    void setScrubThumb(int64_t now, std::shared_ptr<const ScrubThumb> thumb) {
        update([now, thumb](UiModel& m) {
            m.scrubThumb = thumb;
            if (!m.scrubThumb || !m.scrubThumb->visible())
                return;
            const int64_t until = now + UiModel::kScrubThumbMs;
            if (m.seekSettleUntilMs < until)
                m.seekSettleUntilMs = until;
            if (m.barUntilMs < until)
                m.barUntilMs = until;
        });
    }
    void showSpelunkrBanner(int64_t now, const std::string& dial, const std::string& name, const std::string& title,
                           bool tuning = false) {
        update([=](UiModel& m) {
            m.spelunkrDial = dial;
            m.spelunkrName = name;
            m.spelunkrTitle = title;
            m.spelunkrSynopsis.clear();
            m.scheduledBreak = false;  // Display and explicit notices always win.
            // P0 11-10 zap guide flash: a banner stamped while a zap is still pending (skip/supersede
            // notice, OSD-start replay) must keep the tune armed, or the expired banner drops resolve()
            // onto the "OPEN THE GUIDE" landing over the held picture until the next skip re-stamps it.
            m.spelunkrTuning = tuning || m.pending; // Keep MBB chevron suppressed; deadline still owns the bar.
            m.bannerShowUntilMs = now + misterplex::spelunkr::kSpelunkrBannerMs;
            m.bannerGoneMs = now + misterplex::spelunkr::kSpelunkrBannerMs + misterplex::spelunkr::kSpelunkrBannerFadeMs;
        });
    }
    // GH#410: first picture missed the stamp; start hide now that pending is down.
    void healSpelunkrBannerHide(int64_t now) {
        update([now](UiModel& m) {
            if (m.spelunkrTuning && !m.idle && !m.pending && m.bannerGoneMs == 0 && !m.spelunkrDial.empty())
                m.armSpelunkrBannerHide(now);
        });
    }
    // GH#410: fill now-playing without restamping the 2 s hide.
    void fillSpelunkrBannerTitle(const std::string& title, const std::string& name = {}) {
        update([=](UiModel& m) {
            if (m.spelunkrDial.empty())
                return;
            if (!name.empty())
                m.spelunkrName = name;
            if (!title.empty())
                m.spelunkrTitle = title;
        });
    }
    // Enrich the active channel banner with 90s Prevue broadcast metadata without resetting its hide timer.
    void setSpelunkrBannerMeta(GuideSource source, const std::string& nextTitle, int remainingMin, int progressPct,
                               const std::string& clockText) {
        update([=](UiModel& m) {
            if (m.spelunkrDial.empty())
                return;
            m.spelunkrSource = source;
            m.spelunkrNextTitle = nextTitle;
            m.spelunkrRemainingMin = remainingMin;
            m.spelunkrProgressPct = progressPct;
            m.spelunkrBannerClock = clockText;
        });
    }
    // A visible automatic tune banner counts as the first Display step.
    // Never consume or clear a pending tune's first-picture state.
    bool advanceSpelunkrDisplay(int64_t now, const std::string& dial, const std::string& description) {
        bool handled = false;
        update([&](UiModel& m) {
            if (m.scheduledBreak || m.spelunkrDial.empty() || (!dial.empty() && dial != m.spelunkrDial))
                return;
            if (m.pending && m.spelunkrTuning && m.bannerGoneMs == 0) {
                // The compact tuning banner owns the pending cue until first picture.
                // Display and Back can collapse its details without cancelling the cue.
                if (!m.spelunkrSynopsis.empty())
                    m.spelunkrSynopsis.clear();
                else if (!description.empty())
                    m.spelunkrSynopsis = description;
                handled = true;
                return;
            }
            if (m.pending || m.spelunkrTuning || (m.spelunkrSynopsis.empty() && now >= m.bannerGoneMs))
                return;
            handled = true;
            if (description.empty() || !m.spelunkrSynopsis.empty()) {
                m.clearSpelunkrBannerFields();
                return;
            }
            m.spelunkrSynopsis = description;
            m.bannerShowUntilMs = m.bannerGoneMs = 0;
        });
        return handled;
    }
    void clearSpelunkrBanner() {
        update([](UiModel& m) { m.clearSpelunkrBannerFields(); });
    }
    void setSpelunkrGuide(bool open, int cursor, int viewStart, std::vector<LibraryRow> rows,
                          std::string clockText = {}) {
        update([open, cursor, viewStart, rows = std::move(rows), clockText = std::move(clockText)](UiModel& m) mutable {
            if (open && !m.spelunkrSynopsis.empty()) {
                if (m.pending)
                    m.spelunkrSynopsis.clear();
                else
                    m.clearSpelunkrBannerFields();
            }
            m.spelunkrGuideOpen = open;
            m.spelunkrGuideCursor = cursor;
            m.spelunkrGuideViewStart = viewStart;
            m.spelunkrGuideClock = std::move(clockText);
            m.spelunkrGuideRows = std::move(rows);
        });
    }
    void toast(int64_t now, const std::string& text) {
        update([&](UiModel& m) {
            m.toasts.push_back({text, now + UiModel::kToastMs});
            while (m.toasts.size() > 2)   // at most 2 queued (§3): the oldest goes
                m.toasts.pop_front();
        });
    }
    void castFrom(int64_t now, const std::string& controller) {
        update([&](UiModel& m) {
            m.castController = controller;
            m.chipUntilMs = controller.empty() ? 0 : now + UiModel::kChipMs;
        });
    }
    void setError(ErrorScreen e, const std::string& detail) {
        update([&](UiModel& m) {
            m.error = e;
            m.errorDetail = detail;
            m.errorUntilMs = 0;
            if (e != ErrorScreen::None) {
                if (m.spelunkrTuning) {
                    m.pending = false;
                    m.pendingGen = 0;
                    m.pendingLabel.clear();
                }
                m.clearSpelunkrBannerFields();
            }
        });
    }
    // T7: an error screen for `ms` (then the idle card), 0 = until cleared
    void setErrorFor(int64_t now, ErrorScreen e, const std::string& detail, int64_t ms = UiModel::kErrorMs) {
        update([&](UiModel& m) {
            m.error = e;
            m.errorDetail = detail;
            m.errorUntilMs = ms > 0 ? now + ms : 0;
            // GH#410: error must not resurrect the channel banner after it ends.
            if (e != ErrorScreen::None) {
                if (m.spelunkrTuning) {
                    m.pending = false;
                    m.pendingGen = 0;
                    m.pendingLabel.clear();
                }
                m.clearSpelunkrBannerFields();
            }
        });
    }
    void clearError() { setError(ErrorScreen::None, ""); }
    // T7: the idle session's card (on: no play; off: a play starts)
    // Publish the idle art deck. A new deck starts the cycle at `nowMs`.
    // The same deck (a re-arm) keeps the epoch so the card does not jump.
    void setAmbient(std::shared_ptr<const misterplex::AmbientDeck> deck, int64_t nowMs) {
        update([deck, nowMs](UiModel& m) {
            if (m.ambient.get() != deck.get())
                m.ambientEpochMs = nowMs;
            m.ambient = deck;
        });
    }
    void setIdle(bool on, const std::string& name = {}, const std::string& hint = {}) {
        update([&](UiModel &m) {
            if (on && m.pending && m.spelunkrTuning)
                return; // A channel handoff must not resurrect the landing card.
            // GH#648 / browse-lane P2-2: do not cover a live picture or its banner clock,
            // even if m.spelunkr was dropped. Real stop() clears these first.
            if (on && (m.hadPicture || m.presented || m.bannerGoneMs != 0)) {
                std::fprintf(stderr,
                    "owenb-osd: GH#648 setIdle(true) skipped (hadPicture=%d presented=%d bannerGone=%lld)\n",
                    int(m.hadPicture), int(m.presented),
                    static_cast<long long>(m.bannerGoneMs));
                return;
            }
            // GH#27: startIdle / raster re-arm must not resurrect Ready over plexui.
            if (on && m.surface)
                return;
            m.idle = on;
            if (on) {
                // Stop / open-fail / nothing queued: IDLE card, no big watermark.
                if (m.pending)
                    m.surface.reset();
                m.pending = false;
                m.pendingGen = 0;
                m.pendingLabel.clear();
                m.idleName = name;
                m.idleHint = hint;
                if (m.spelunkr && m.idleHint.empty())
                    m.idleHint = "Open the Guide";  // GH#411: stop() must not flash Ready to cast
                m.presented = m.paused = m.buffering = false;
                m.barUntilMs = 0;
                m.marker.clear();
                // G11: Stop → Ready. Captions must not stay on the idle chevron.
                m.clearCaptions();
            }
        });
    }
    void setMenu(const Menu& menu) { update([&](UiModel& m) { m.menu = menu; }); }
    void setOverscan(const OverscanView& v) { update([&](UiModel& m) { m.overscan = v; }); }
    // 0010: the library page (open = false hides it)
    void setLibrary(const LibraryPage& page) { update([&](UiModel& m) { m.library = page; }); }
    // OB port: PlexUI's full-screen frame; null closes it (the idle card / OSD come back)
    void setSurface(std::shared_ptr<const FullSurface> f) {
        update([&](UiModel& m) {
            // PlexUI must not paint over the play-pending chevron.
            if (m.pending) {
                m.surface.reset();
                return;
            }
            m.surface = std::move(f);
        });
    }
    // OB port: the canvas the renderer lays out on (the core's raster), for PlexUI to size its frame
    void noteCanvas(unsigned w, unsigned h) {
        canvasW_.store(w);
        canvasH_.store(h);
    }
    unsigned canvasW() const { return canvasW_.load(); }
    unsigned canvasH() const { return canvasH_.load(); }
    void noteGuidePageRows(int n) { guidePageRows_.store(n > 0 ? n : 0); }
    int guidePageRows() const { return guidePageRows_.load(); }
    void reset() { update([&](UiModel& m) { m = UiModel{}; }); }

    UiModel snapshot(uint64_t* gen = nullptr) const {
        std::lock_guard<std::mutex> g(mu_);
        if (gen)
            *gen = gen_;
        UiModel copy = m_;
        copy.serviceNotice = serviceNotice_;
        copy.serviceFailed = serviceFailed_;
        return copy;
    }
    // wait until gen moves past `seen`, `stop` turns true, or `ms` pass
    void waitFor(uint64_t seen, int64_t ms, const std::function<bool()>& stop) {
        std::unique_lock<std::mutex> g(mu_);
        cv_.wait_for(g, std::chrono::milliseconds(std::max<int64_t>(0, ms)),
                     [&] { return gen_ != seen || (stop && stop()); });
    }
    void wake() {
        { std::lock_guard<std::mutex> g(mu_); }
        cv_.notify_all();
    }

private:
    mutable std::mutex mu_;
    std::condition_variable cv_;
    UiModel m_;
    std::string serviceNotice_;
    std::string serviceShown_;
    bool serviceFailed_ = false;
    uint64_t gen_ = 0;
    std::atomic<unsigned> canvasW_{0}, canvasH_{0};
    std::atomic<int> guidePageRows_{0};
};

struct RendererStats {
    unsigned shows = 0, hides = 0, refused = 0, timeouts = 0, replans = 0, blankFrames = 0;
    unsigned draws = 0, skippedSameKey = 0, noPage = 0;
    unsigned lastErr = 0;
    // OB port: the PlexUI surface path
    unsigned surfDraws = 0, surfInPlace = 0, surfTooBig = 0;
    uint64_t surfRows = 0, surfBytes = 0;
    uint64_t surfVisitedRows = 0;           // rows entered in writeDirtyRows (scan, not only memcpy)
    int64_t surfLastWriteUs = 0, surfMaxWriteUs = 0;
};

// GH#649: the switching card is composed even when the overlay flip is still
// in flight, so r_.showing() can lag and the 5 s fallback would fire instead.
inline bool serviceNoticePainted(const UiModel& m, const UiState& frame) {
    if (m.serviceNotice.empty())
        return false;
    if (m.serviceFailed)
        return frame.errorDetail == m.serviceNotice;
    return frame.pending && frame.pendingLabel == m.serviceNotice;
}

class Renderer {
public:
    static constexpr int64_t kMinRedrawMs = 125;   // 8 Hz (§6)
    static constexpr int64_t kGuideMinRedrawMs = 33; // ~30 Hz for snappy Live TV Guide nav/paging
    static constexpr int64_t kPollMs = 2;          // while a flip is pending (§6)
    static constexpr int64_t kAckTimeoutMs = 500;
    static constexpr int64_t kSurfaceMinMs = 16;   // OB port: PlexUI nav, not the 8 Hz OSD cap

    Renderer(IOverlayPort& port, FbMap fb, bool allowDouble = true,
             std::function<void(const std::string&)> log = {})
        : port_(port), fb_(fb), allowDouble_(allowDouble), log_(std::move(log)) {}

    // One step; returns how long until the next is due (ms).
    int64_t tick(int64_t now, const UiState& ui);

    // The end of the session: hide (and give the core up to `ms` to take it).
    void shutdown(const std::function<void(unsigned)>& sleepMs, unsigned ms = 100);
    void setHoldOverlayOnShutdown(bool hold) { holdOverlayOnShutdown_ = hold; }

    const RendererStats& stats() const { return st_; }
    const PagePlan& plan() const { return plan_; }
    const Layout& layout() const { return layout_; }
    int shownPage() const { return shown_; }
    bool pending() const { return pending_; }
    bool showing(const UiState& ui) const {
        // GH#649: do not require !pending_ (ACK in flight). Waiting for the
        // ACK made serviceNoticeShown stay false and forced the 5 s fallback.
        return layoutValid_ && shown_ >= 0 && !refusedHold_ &&
               contentKey(ui, layout_) == shownKey_;
    }
    const Surface& surface() const { return surf_; }
    bool surfaceMode() const { return surfMode_; }
    // OB port: called with a PlexUI frame's gen once the core shows it (double: ovl_gen reached;
    // single in-place: the rows are written). Renderer thread.
    void setOnSurfaceShown(std::function<void(uint64_t)> f) { onSurfaceShown_ = std::move(f); }

private:
    void logf(const std::string& s) {
        if (log_)
            log_(s);
    }
    void notePauseDim(const UiState& ui, int64_t now);
    bool pageFree(int i, uint32_t acked) const {
#ifdef MUT_OSD_REUSE_BEFORE_GEN
        (void)acked;
        return i != shown_;   // mutant: reuse the retired page before the core moved past it
#else
        return !busy_[i] || (i != shown_ && retiredValid_[i] && genReached(acked, retiredAt_[i]));
#endif
    }
    void retireShown(uint32_t gen) {
        if (shown_ >= 0) {
            retiredAt_[shown_] = gen;
            retiredValid_[shown_] = true;
        }
    }
    void startPending(int gen, int64_t now, bool isHide) {
        pending_ = true;
        pendingGen_ = uint32_t(gen);
        pendingSince_ = now;
        pendingHide_ = isHide;
        timeoutLogged_ = false;
        if (!isHide)
            pendingScreen_ = frameScreen_;
    }
    // The core never took this flip. Drop it without writing the page the core
    // is still reading, so the new screen (the idle card) can use the other page.
    void abandonUntaken() {
        const uint32_t gen = pendingGen_;
        const bool wasHide = pendingHide_;
        const int written = shown_;
        pending_ = false;
        pendingHide_ = false;
        int live = -1;
        for (int i = 0; i < 2; ++i) {
            if (busy_[i] && retiredValid_[i] && retiredAt_[i] == gen)
                live = i;
        }
        if (wasHide) {
            if (live >= 0) {
                shown_ = live;
                retiredValid_[live] = false;
                shownKey_ = 0;
            }
            return;
        }
        if (written >= 0 && written != live) {
            busy_[written] = false;
            retiredValid_[written] = false;
        }
        if (live >= 0) {
            shown_ = live;
            retiredValid_[live] = false;
            shownKey_ = 0;
        } else {
            shown_ = -1;
            shownKey_ = 0;
        }
    }
    int64_t doHide(int64_t now);
    int64_t drawAndShow(int64_t now, const UiState& ui, const Layout& L, uint64_t key, uint32_t acked);
    int64_t tickSurface(int64_t now, const FullSurface& S, const Layout& L, uint32_t acked);
    uint64_t writeDirtyRows(int page, const FullSurface& S, uint32_t stride);

    IOverlayPort& port_;
    FbMap fb_;
    bool allowDouble_;
    std::function<void(const std::string&)> log_;
    RendererStats st_;
    Layout layout_;
    bool layoutValid_ = false;
    PagePlan plan_;
    Surface surf_;
    TitleScrolls titles_;
    int64_t nextTitleMs_ = 0;
    int shown_ = -1;              // the page the core shows (or will at pendingGen_), -1 none
    uint64_t shownKey_ = 0;
    bool busy_[2] = {false, false};
    bool retiredValid_[2] = {false, false};
    uint32_t retiredAt_[2] = {0, 0};
    bool pending_ = false, pendingHide_ = false, timeoutLogged_ = false;
    bool holdOverlayOnShutdown_ = false; // GH#649: leave SWITCHING card up
    uint64_t frameScreen_ = 0, pendingScreen_ = 0;
    uint32_t pendingGen_ = 0;
    int64_t pendingSince_ = 0;
    int64_t lastDrawMs_ = INT64_MIN / 2;
    bool noPageLogged_ = false, refusedHold_ = false;
    // OB port: PlexUI surface
    bool surfMode_ = false, surfSizeLogged_ = false, surfReplaceLive_ = false;
    unsigned lastCredibleW_ = 1280, lastCredibleH_ = 720;
    bool tinySubLogged_ = false;
    uint64_t surfGen_ = 0, surfPendingGen_ = 0;
    std::vector<uint8_t> shadow_[2];
    bool shadowValid_[2] = {false, false};
    std::function<void(uint64_t)> onSurfaceShown_;
    // PAUSE_DIM. 0 is full brightness. Flag off keeps both at 0, so the
    // same-key / same-gen skips stay on the tip path.
    int wantDim_ = 0;
    int drawnDim_ = 0;
    PauseDimClock dimClock_{};
};

inline void Renderer::notePauseDim(const UiState& ui, int64_t now) {
    wantDim_ = 0;
    if (!pauseDimEnabled()) {
        dimClock_ = {};
        return;
    }
    PauseDimInput in;
    in.paused = ui.bar == Bar::Paused;
    in.staticUi = pauseDimIsStatic(ui.surface != nullptr, ui.library.open, ui.menu.open, ui.idle, ui.pending);
    uint64_t h = 1469598103934665603ull;
    auto mix = [&](uint64_t v) {
        h ^= v;
        h *= 1099511628211ull;
    };
    mix(ui.surface ? ui.surface->gen : 0);
    mix(ui.library.open ? 1u : 0u);
    mix(static_cast<uint32_t>(ui.library.cursor));
    mix(static_cast<uint32_t>(ui.library.offset));
    for (unsigned char c : ui.library.header)
        mix(c);
    mix(ui.menu.open ? 1u : 0u);
    mix(static_cast<uint32_t>(ui.menu.selected));
    in.stillKey = h;
    in.nowMs = now;
    wantDim_ = pauseDimWant(in, dimClock_);
}

inline int64_t Renderer::doHide(int64_t now) {
    const int g = port_.hide();
    if (g <= 0) {
        logf("overlay: hide failed (" + std::to_string(g) + ")");
        return kMinRedrawMs;
    }
    ++st_.hides;
    titles_ = {};
    retireShown(uint32_t(g));
    shown_ = -1;
    shownKey_ = 0;
    startPending(g, now, true);
    return kPollMs;
}

inline void Renderer::shutdown(const std::function<void(unsigned)>& sleepMs, unsigned ms) {
    // GH#649: a pending plex↔Spelunkr switch must not hide the overlay, or the
    // user sees a black flash before the next daemon paints the same card.
    if (holdOverlayOnShutdown_) {
        pending_ = false;
        return;
    }
    if (shown_ >= 0 || pending_) {
        const int g = port_.hide();
        if (g > 0) {
            ++st_.hides;
            for (unsigned t = 0; t < ms; t += 2) {
                const OvlStatus s = port_.status();
                if (!s.valid || genReached(s.gen, uint32_t(g)))
                    break;
                if (sleepMs)
                    sleepMs(2);
            }
        }
    }
    shown_ = -1;
    shownKey_ = 0;
    pending_ = false;
    busy_[0] = busy_[1] = false;
}

inline int64_t Renderer::tick(int64_t now, const UiState& ui) {
    notePauseDim(ui, now);
    const OvlStatus s = port_.status();
    if (!s.valid)
        return kMinRedrawMs;
    // GH#14: core status can report 256x144 while HDMI is 720p. Skipping the
    // whole tick hid plexui (black glass). Layout on the last credible raster
    // instead of re-arming Ready on the tiny one.
    Raster layoutRaster = s.raster;
    if (!misterplex::owenb::idleRasterCredible(layoutRaster.w, layoutRaster.h)) {
        layoutRaster.w = lastCredibleW_;
        layoutRaster.h = lastCredibleH_;
        if (!tinySubLogged_) {
            tinySubLogged_ = true;
            logf("overlay: tiny raster " + std::to_string(s.raster.w) + "x" +
                 std::to_string(s.raster.h) + "; layout " + std::to_string(layoutRaster.w) + "x" +
                 std::to_string(layoutRaster.h) + " (GH#14)");
        }
    } else {
        lastCredibleW_ = layoutRaster.w;
        lastCredibleH_ = layoutRaster.h;
        tinySubLogged_ = false;
    }
    frameScreen_ = screenKey(ui, layoutForFb(layoutRaster, fb_.len));
    if (pending_) {
#ifdef MUT_OSD_REUSE_BEFORE_GEN
        const bool reached = true;   // mutant: never wait for ovl_gen
#else
        const bool reached = genReached(s.gen, pendingGen_);
#endif
        if (!reached) {
            if (!timeoutLogged_ && now - pendingSince_ >= kAckTimeoutMs) {
                timeoutLogged_ = true;
                ++st_.timeouts;
                logf("overlay: generation " + std::to_string(pendingGen_) + " not taken in " +
                     std::to_string(kAckTimeoutMs) + " ms (ovl_gen " + std::to_string(s.gen) +
                     "); waiting, the retired page stays untouched");
            }
            // Same screen (a paused bar whose clock ticked): keep the one flip
            // outstanding and never write the retired page. A new screen (the
            // idle card after the final stop) is drawn on the page the core
            // did not take, once the wait has been logged.
            // GH#410: a hide that never acks must retry. pendingHide + empty
            // chrome is not a "new screen", and the channel bar would stick.
            if (pendingHide_ && timeoutLogged_ && !ui.anyVisible()) {
                pending_ = false;
                pendingHide_ = false;
                logf("overlay: hide generation " + std::to_string(pendingGen_) +
                     " not taken; retrying hide so the channel banner cannot stick");
                return doHide(now);
            }
            if (ui.surface && !pendingHide_ && !surfPendingGen_) {
                // Idle-card show never acked (GH#27). plexui is ready: live-page
                // dirty rows do not need that flip. Do not abandon a plexui show
                // that is itself still pending (S2 first frame).
                abandonUntaken();
            } else if (overlayWaitForAck(pendingHide_, ui.anyVisible(), frameScreen_ != pendingScreen_,
                                         timeoutLogged_)) {
                return kPollMs;
            } else {
            logf("overlay: generation " + std::to_string(pendingGen_) +
                 " not taken; drawing the new screen, the retired page stays untouched");
            abandonUntaken();
            }
        } else {
        pending_ = false;
        if (!pendingHide_ && surfPendingGen_ && s.state != H264RING_OVL_S_REFUSED && onSurfaceShown_)
            onSurfaceShown_(surfPendingGen_);
        surfPendingGen_ = 0;
        if (!pendingHide_ && s.state == H264RING_OVL_S_REFUSED) {
            ++st_.refused;
            st_.lastErr = s.err;
            logf("overlay: descriptor refused, ovl_err " + std::to_string(s.err) + "; hiding");
            refusedHold_ = true;   // until the layout changes: no retry loop
            return doHide(now);
        }
        }
    }
    for (int i = 0; i < 2; ++i)
        if (busy_[i] && i != shown_ && retiredValid_[i] && genReached(s.gen, retiredAt_[i])) {
            busy_[i] = false;
            retiredValid_[i] = false;
        }
    const Layout L = layoutForFb(layoutRaster, fb_.len);
    if (!layoutValid_ || L != layout_) {
        if (shown_ >= 0) {   // hide, wait for the core, lay out again (§1)
            ++st_.replans;
            return doHide(now);
        }
        layout_ = L;
        layoutValid_ = true;
        // bug 5: the raster as the core reports it, once per layout (glass: Auto / Interlaced vs Progressive)
        logf(std::string("overlay: layout ") + modeName(L.mode) + " " + std::to_string(L.W) + "x" +
             std::to_string(L.H) + " (raster " + std::to_string(s.raster.w) + "x" + std::to_string(s.raster.h) +
             (s.raster.interlaced ? " il" : "") + " vout " + std::to_string(s.raster.videoOut) + " ar " +
             std::to_string(s.raster.arX) + ":" + std::to_string(s.raster.arY) + ")");
        plan_ = PagePlan{};
        refusedHold_ = false;
    }
    if (ui.surface && !ui.overscan.open && !ui.menu.open && !refusedHold_)
        return tickSurface(now, *ui.surface, L, s.gen);
    if (surfMode_) {   // PlexUI closed: off, then the OSD's own plan (idle card / bar) again
        surfMode_ = false;
        surfReplaceLive_ = false;
        surfGen_ = 0;
        plan_ = PagePlan{};
        if (shown_ >= 0)
            return doHide(now);
    }
    if (!ui.anyVisible())
        return shown_ >= 0 ? doHide(now) : kMinRedrawMs;
    if (refusedHold_)
        return kMinRedrawMs;
    const uint64_t key = contentKey(ui, L);
    if (shown_ >= 0 && key == shownKey_ && wantDim_ == drawnDim_) {
        ++st_.skippedSameKey;
        // Like live-page UI updates, copy just the changed pixels. Never
        // flip a whole guide page or blank a single-buffered CRT for a title.
        if (titles_.active() && !wantDim_) {
            if (now >= nextTitleMs_) {
                for (auto* title : {&titles_.current, &titles_.next}) {
                    if (title->box.empty())
                        continue;
                    const int offset = title->position(now);
                    if (offset == title->offset)
                        continue;
                    title->draw(surf_, offset);
                    auto* page = fb_.virt + (plan_.base[shown_] - fb_.phys);
                    const Rect& box = title->box;
                    for (int y = box.y; y < box.bottom(); ++y)
                        std::memcpy(page + size_t(y) * plan_.stride + size_t(box.x) * 4,
                                    surf_.at(box.x, y), size_t(box.w) * 4);
                }
                nextTitleMs_ = now + 50;
            }
            return nextTitleMs_ - now;
        }
        return kMinRedrawMs;
    }
    const int64_t minRedraw = (ui.spelunkrGuide.open && !ui.spelunkrStatic) ? kGuideMinRedrawMs : kMinRedrawMs;
    if (now - lastDrawMs_ < minRedraw)
        return lastDrawMs_ + minRedraw - now;
    return drawAndShow(now, ui, L, key, s.gen);
}

inline int64_t Renderer::drawAndShow(int64_t now, const UiState& ui, const Layout& L, uint64_t key, uint32_t acked) {
    const Frame f = planFrame(ui, L);
    int first, last;
    f.band(L, first, last);
    if (last < 0)
        return shown_ >= 0 ? doHide(now) : kMinRedrawMs;
    const PagePlan np = planPages(fb_.phys, fb_.len, L.W, L.H, unsigned(first), unsigned(last), allowDouble_);
    if (np.buf == Buffering::None) {
        ++st_.noPage;
        if (!noPageLogged_)
            logf("overlay: no page fits fb0 (" + std::to_string(fb_.len) + " bytes) for " + std::to_string(L.W) +
                 "x" + std::to_string(L.H));
        noPageLogged_ = true;
        return shown_ >= 0 ? doHide(now) : kMinRedrawMs;
    }
    const bool same = plan_.buf == np.buf && plan_.compact == np.compact && plan_.W == np.W && plan_.H == np.H &&
                      plan_.stride == np.stride && plan_.base[0] == np.base[0] && plan_.base[1] == np.base[1];
    if (!same && shown_ >= 0) {   // the pages move: off first
        ++st_.replans;
        return doHide(now);
    }
    if (!same && plan_.buf != np.buf)
        logf(std::string("overlay: ") + bufferingName(np.buf) + "-buffered 8888 " + std::to_string(L.W) + "x" +
             std::to_string(L.H) + (np.compact ? " (compact)" : "") + " in fb0 of " + std::to_string(fb_.len));
    plan_ = np;
    int target = 0;
    if (np.buf == Buffering::Double) {
        target = shown_ < 0 ? 0 : 1 - shown_;
        if (!pageFree(target, acked)) {
            if (shown_ < 0 && pageFree(1 - target, acked))
                target = 1 - target;
            else
                return kPollMs;
        }
    } else {
#ifndef MUT_OSD_SINGLE_NO_BLANK
        if (shown_ >= 0) {   // one page: off (a blank frame), then draw (Decision 3)
            ++st_.blankFrames;
            return doHide(now);
        }
#endif
        if (shown_ < 0 && !pageFree(0, acked))
            return kPollMs;
    }
    titles_.current.now = titles_.next.now = now;
    paint(surf_, ui, L, f, &titles_);
    for (auto* title : {&titles_.current, &titles_.next})
        if (title->box.empty())
            title->identity.clear();
    nextTitleMs_ = now + 50;
    if (wantDim_ > 0)
        pauseDimApply(surf_.px.data(), surf_.px.size(), wantDim_);
    writeBand(fb_.virt + (np.base[target] - fb_.phys), np.stride, surf_);
    const struct ::h264ring_overlay d = descriptorFor(np, target);
    const int g = port_.show(d);
    if (g <= 0) {
        titles_ = {};
        logf("overlay: show failed (" + std::to_string(g) + ")");
        return kMinRedrawMs;
    }
    ++st_.shows;
    ++st_.draws;
    if (shown_ != target)
        retireShown(uint32_t(g));
    busy_[target] = true;
    retiredValid_[target] = false;
    shown_ = target;
    shownKey_ = key;
    lastDrawMs_ = now;
    drawnDim_ = wantDim_;
    startPending(g, now, false);
    return kPollMs;
}

// OB port: the PlexUI surface. Double-buffered when two w x h pages fit fb0 (each page written
// only where it differs from what that page last held); otherwise ONE page shown once and then
// updated in place, dirty rows only: a nav step is a few rows of tearing at worst, never the
// single-page path's blank frame (720p: one page is fb0's whole smem_len, no double buffer).
inline uint64_t Renderer::writeDirtyRows(int page, const FullSurface& S, uint32_t stride) {
#ifdef MUT_OSD_SURF_ONE_SHADOW
    std::vector<uint8_t>& sh = shadow_[0];   // mutant: one shadow for both pages (diffs vs the wrong page)
    page = page & 1;
#else
    std::vector<uint8_t>& sh = shadow_[page & 1];
#endif
    const size_t row = size_t(S.w) * 4u;
    const bool full = !shadowValid_[page & 1] || sh.size() != row * S.h;
    if (full)
        sh.assign(row * S.h, 0);
    uint8_t* base = fb_.virt + (plan_.base[page & 1] - fb_.phys);
    const uint8_t* src = S.bgra.data();
    std::vector<uint8_t> dimmed;
    if (wantDim_ > 0 && S.bgra.size() >= row * S.h) {
        dimmed.assign(src, src + row * S.h);
        pauseDimApply(dimmed.data(), dimmed.size(), wantDim_);
        src = dimmed.data();
    }
    uint64_t bytes = 0;
    unsigned rows = 0;
#ifdef MUT_NAV_OSD_FULL_SCAN
    const bool useDirty = false;
#elif defined(MUT_OSD_SURF_COALESCE_DIRTY)
    // Mutant: ignore gen continuity (the B1 bug). A skipped frame's dirty
    // bands never reach fb0 when two publishes land before one tick.
    const bool useDirty = !full && S.dirtyN > 0;
#else
    // B1 (FPGA Bug): only the last publish's dirty bands are recorded. If
    // OsdThread missed a gen (parallel poster GETs, back-to-back nav), fall
    // through to the memcmp scan so every row that differs from shadow/fb0
    // is blitted. Consecutive gens stay on the cheap dirty path.
    const bool useDirty = !full && S.dirtyN > 0 && S.gen == surfGen_ + 1;
#endif
    auto blitRow = [&](unsigned y, size_t a, size_t b) {
        const uint8_t* n = src + y * row;
        uint8_t* o = sh.data() + y * row;
        std::memcpy(base + size_t(y) * stride + a, n + a, b - a);
        std::memcpy(o + a, n + a, b - a);
        bytes += b - a;
        ++rows;
    };
    if (useDirty) {
        for (unsigned i = 0; i < S.dirtyN; ++i) {
            const unsigned y0 = std::min(S.dirty[i].y0, S.h);
            const unsigned y1 = std::min(S.dirty[i].y1, S.h);
            for (unsigned y = y0; y < y1; ++y) {
                ++st_.surfVisitedRows;
                blitRow(y, 0, row);
            }
        }
    } else {
    for (unsigned y = 0; y < S.h; ++y) {
        ++st_.surfVisitedRows;
        const uint8_t* n = src + y * row;
        uint8_t* o = sh.data() + y * row;
        size_t a = 0, b = row;
        if (!full) {
            while (a < row && std::memcmp(n + a, o + a, 4) == 0) a += 4;
            if (a == row)
                continue;
            while (b > a && std::memcmp(n + b - 4, o + b - 4, 4) == 0) b -= 4;
        }
        blitRow(y, a, b);
    }
    }
    shadowValid_[page & 1] = true;
    st_.surfRows += rows;
    st_.surfBytes += bytes;
    return bytes;
}

inline int64_t Renderer::tickSurface(int64_t now, const FullSurface& S, const Layout& L, uint32_t acked) {
    if (!S.w || !S.h || S.w > L.W || S.h > L.H || S.bgra.size() < size_t(S.w) * S.h * 4u) {
        ++st_.surfTooBig;
        if (!surfSizeLogged_)
            logf("overlay: plexui surface " + std::to_string(S.w) + "x" + std::to_string(S.h) +
                 " does not fit the canvas " + std::to_string(L.W) + "x" + std::to_string(L.H) + "; waiting");
        surfSizeLogged_ = true;
        return shown_ >= 0 ? doHide(now) : kMinRedrawMs;
    }
    surfSizeLogged_ = false;
    if (!surfMode_) {   // from the OSD's own pages: off first, then the surface's plan
        // Same full-frame canvas as the idle card: keep the live page. A hide here left
        // Ready covering browse; a free-page show() can sit unacked (GH#27).
        // If the previous OSD frame was a partial/compact band (e.g. Start sub-menu over
        // Browse), the FPGA descriptor only scans [bandFirst..bandLast] — hide and replan
        // so the full-screen surface installs a full-height descriptor [0..S.h-1].
        const bool sameFullBand = layoutValid_ && layout_.W == S.w && layout_.H == S.h &&
                                  !plan_.compact && plan_.bandFirst == 0 &&
                                  unsigned(plan_.bandLast) + 1u == S.h;
        if (shown_ >= 0 && !sameFullBand) {
            ++st_.replans;
            return doHide(now);
        }
        surfMode_ = true;
        surfReplaceLive_ = shown_ >= 0;
        shadowValid_[0] = shadowValid_[1] = false;
        plan_ = PagePlan{};
    }
    if (shown_ >= 0 && S.gen == surfGen_ && wantDim_ == drawnDim_) {
        // Same frame: do not drop back to the idle-card 8 Hz cap. A missed
        // UiBus wake would otherwise hold the next nav for 125 ms (>50 ms gate).
#ifdef MUT_NAV_OSD_SURF_8HZ
        return kMinRedrawMs;
#else
        return kSurfaceMinMs;
#endif
    }
    // New gen: present on this tick. The 16 ms floor is the same-frame sleep
    // above. Waiting here held in-window nav for another vsync/timer (glass
    // HDMI 123-176 ms on lab).
#ifdef MUT_NAV_OSD_SURF_8HZ
    if (now - lastDrawMs_ < kSurfaceMinMs)
        return lastDrawMs_ + kSurfaceMinMs - now;
#endif
    const PagePlan np = planPages(fb_.phys, fb_.len, S.w, S.h, 0, S.h - 1, allowDouble_);
    if (np.buf == Buffering::None) {
        ++st_.noPage;
        if (!noPageLogged_)
            logf("overlay: no page fits fb0 (" + std::to_string(fb_.len) + ") for plexui " + std::to_string(S.w) +
                 "x" + std::to_string(S.h));
        noPageLogged_ = true;
        return shown_ >= 0 ? doHide(now) : kMinRedrawMs;
    }
    if (np != plan_) {
        if (shown_ >= 0 && (!layoutValid_ || layout_.W != S.w || layout_.H != S.h)) {
            ++st_.replans;
            return doHide(now);
        }
        logf(std::string("overlay: plexui ") + bufferingName(np.buf) + "-buffered 8888 " + std::to_string(S.w) + "x" +
             std::to_string(S.h) +
             (np.buf == Buffering::Single ? " (in-place dirty rows)"
                                          : " (live-page dirty rows after first show)") +
             " in fb0 of " + std::to_string(fb_.len));
        plan_ = np;
        shadowValid_[0] = shadowValid_[1] = false;
    }
    const auto t0 = std::chrono::steady_clock::now();
    auto took = [&] {
        const int64_t us =
            std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - t0).count();
        st_.surfLastWriteUs = us;
        st_.surfMaxWriteUs = std::max(st_.surfMaxWriteUs, us);
    };
#ifndef MUT_OSD_SURF_FLIP_IDLE
    // Ready already on this canvas: paint plexui onto the page the core is
    // scanning. A double-buffer flip to the free page is a new show() that
    // this box may never ack (restart HDMI stays Ready until nav/home).
    // surfReplaceLive_ survives kSurfaceMinMs so the first paint is not a flip.
    if (surfReplaceLive_ && shown_ >= 0) {
        writeDirtyRows(shown_, S, np.stride);
        took();
        ++st_.surfDraws;
        ++st_.surfInPlace;
        surfReplaceLive_ = false;
        surfGen_ = S.gen;
        lastDrawMs_ = now;
        drawnDim_ = wantDim_;
        if (onSurfaceShown_)
            onSurfaceShown_(S.gen);
        // Nav must not inherit the idle-card 8 Hz cap (kMinRedrawMs=125).
        // Live-page present is done on this tick; 1 ms so the next key is not
        // another vsync/timer (glass 379146af: kSurfaceMinMs 16 sat in plxh).
#ifdef MUT_NAV_OSD_SURF_8HZ
        return kMinRedrawMs;
#else
        return 1;
#endif
    }
#endif
    if (np.buf == Buffering::Single && shown_ == 0) {   // in place: the core keeps reading page 0
        writeDirtyRows(0, S, np.stride);
        took();
        ++st_.surfDraws;
        ++st_.surfInPlace;
        surfGen_ = S.gen;
        lastDrawMs_ = now;
        drawnDim_ = wantDim_;
        if (onSurfaceShown_)
            onSurfaceShown_(S.gen);
#ifdef MUT_NAV_OSD_SURF_8HZ
        return kMinRedrawMs;
#else
        return 1;
#endif
    }
#ifndef MUT_NAV_OSD_DOUBLE_FLIP
    // lab is double-buffered 8888 1280x720 (8 MiB fb0), not the 720p single-page
    // path f088b3dc retimed. A nav flip to the free page waits for ovl_gen/vsync
    // (GH#27: this box may never ack). Write dirty rows on the page the core is
    // already scanning so HDMI sees the focus move without a later tick.
    if (np.buf == Buffering::Double && shown_ >= 0 && !surfReplaceLive_) {
        writeDirtyRows(shown_, S, np.stride);
        took();
        ++st_.surfDraws;
        ++st_.surfInPlace;
        surfGen_ = S.gen;
        lastDrawMs_ = now;
        drawnDim_ = wantDim_;
        if (onSurfaceShown_)
            onSurfaceShown_(S.gen);
#ifdef MUT_NAV_OSD_SURF_8HZ
        return kMinRedrawMs;
#else
        return 1;
#endif
    }
#endif
    int target = 0;
    if (np.buf == Buffering::Double) {
        target = shown_ < 0 ? 0 : 1 - shown_;
        if (!pageFree(target, acked)) {
            if (shown_ < 0 && pageFree(1 - target, acked))
                target = 1 - target;
            else
                return kPollMs;
        }
    } else if (!pageFree(0, acked)) {
        return kPollMs;
    }
    writeDirtyRows(target, S, np.stride);
    took();
    const int g = port_.show(descriptorFor(np, target));
    if (g <= 0) {
        logf("overlay: show failed (" + std::to_string(g) + ")");
        shadowValid_[target] = false;
        return kMinRedrawMs;
    }
    ++st_.shows;
    ++st_.surfDraws;
    if (shown_ != target)
        retireShown(uint32_t(g));
    busy_[target] = true;
    retiredValid_[target] = false;
    shown_ = target;
    shownKey_ = 0;
    surfGen_ = S.gen;
    surfPendingGen_ = S.gen;
    lastDrawMs_ = now;
    drawnDim_ = wantDim_;
    startPending(g, now, false);
    return kPollMs;
}

// How long OsdThread waits after a tick. GH#410: nextChange (banner 2 s) must
// cap the 8 Hz redraw so the hide is not stuck until the next content key.
inline int64_t osdSleepMs(int64_t tickMs, int64_t nextChangeAt, int64_t now, bool overlayPending) {
    if (overlayPending)
        return Renderer::kPollMs;
    int64_t d = tickMs;
    if (nextChangeAt != INT64_MAX)
        d = std::min(d, nextChangeAt - now);
    return std::max<int64_t>(1, d);
}

// Pre-tick 20 ms floor must not overshoot the banner hide (GH#410).
inline int64_t osdPreTickSleepMs(int64_t sinceLastTick, int64_t minTickMs, int64_t nextChangeAt, int64_t now,
                                 bool overlayPending) {
    if (overlayPending || sinceLastTick >= minTickMs)
        return 0;
    int64_t cap = minTickMs - sinceLastTick;
    if (nextChangeAt != INT64_MAX)
        cap = std::min(cap, nextChangeAt - now);
    return std::max<int64_t>(0, cap);
}

// The renderer's thread for one OB session (§1, §6). Not started under MPX_OB_OSD=0.
class OsdThread {
public:
    using Clock = std::function<int64_t()>;
    OsdThread(UiBus& bus, IOverlayPort& port, FbMap fb, bool allowDouble,
              std::function<void(const std::string&)> log, Clock clock)
        : bus_(bus), r_(port, fb, allowDouble, std::move(log)), clock_(std::move(clock)) {}
    ~OsdThread() { stop(); }
    OsdThread(const OsdThread&) = delete;
    OsdThread& operator=(const OsdThread&) = delete;

    void start() {
        stop_ = false;
        thr_ = std::thread([this] { loop(); });
    }
    void setHoldOverlayOnShutdown(bool hold) { r_.setHoldOverlayOnShutdown(hold); }
    // joins, then hides the overlay unless a service switch asked to hold it
    void stop() {
        if (!thr_.joinable())
            return;
        stop_ = true;
        bus_.wake();
        thr_.join();
        r_.shutdown([](unsigned ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); });
    }
    RendererStats stats() const {
        std::lock_guard<std::mutex> g(mu_);
        return stats_;
    }
    // OB port: before start()
    void setOnSurfaceShown(std::function<void(uint64_t)> f) { r_.setOnSurfaceShown(std::move(f)); }

private:
    bool stopping() const { return stop_.load(); }
    void loop() {
        int64_t lastTick = INT64_MIN / 2;
        uint64_t lastTickedGen = 0;
        while (!stopping()) {
            uint64_t gen = 0;
            UiModel m = bus_.snapshot(&gen);
            int64_t now = clock_();
            // A setSurface wake already has a new gen: tick it now. Pretick
            // waitFor(gen) would wait the rest of 20 ms for a *further* bump.
            const int64_t pre =
                (gen != lastTickedGen)
                    ? 0
                    : osdPreTickSleepMs(now - lastTick, kMinTickMs, m.nextChange(now), now, r_.pending());
            if (pre > 0) {
                // waitFor, not sleep_for: setSurface (in-window nav) must interrupt
                // the 20 ms pretick floor or HDMI waits a timer tick after draw.
                bus_.waitFor(gen, pre, [this] { return stop_.load(); });
                now = clock_();
                m = bus_.snapshot(&gen);
            }
            lastTick = now;
            lastTickedGen = gen;
            if (m.spelunkrTuning && !m.idle && !m.pending && m.bannerGoneMs == 0 && !m.spelunkrDial.empty()) {
                bus_.healSpelunkrBannerHide(now);
                m = bus_.snapshot(&gen);
            }
            const UiState frame = m.resolve(now);
            int64_t d = r_.tick(now, frame);
            if (serviceNoticePainted(m, frame) ||
                (!m.serviceNotice.empty() && r_.showing(frame)))
                bus_.noteServiceShown(m.serviceNotice);
            bus_.noteCanvas(r_.layout().W, r_.layout().H);
            bus_.noteGuidePageRows(spelunkrGuideVisibleRows(r_.layout()));
            {
                std::lock_guard<std::mutex> g(mu_);
                stats_ = r_.stats();
            }
            now = clock_();
            m = bus_.snapshot(&gen);
            const int64_t nc = m.nextChange(now);
            const int64_t sleepMs = osdSleepMs(d, nc, now, r_.pending());
            if (r_.pending())
                std::this_thread::sleep_for(std::chrono::milliseconds(sleepMs));
            else
                bus_.waitFor(gen, sleepMs, [this] { return stop_.load(); });
        }
    }
    static constexpr int64_t kMinTickMs = 20;
    UiBus& bus_;
    Renderer r_;
    Clock clock_;
    mutable std::mutex mu_;
    std::atomic<bool> stop_{false};
    RendererStats stats_;
    std::thread thr_;
};

} // namespace misterplex::owenb_osd
