#pragma once

#include "libmisterplex/net_resume.hpp"
#include <cstdint>
#include <string>

namespace misterplex::spelunkr {

// Only source reads and subsequent reopen attempts use this policy. Never
// interpret cancellation, a decoder refusal, or an ordinary EOF as a drop.
inline bool transientLiveError(const std::string& why) {
    if (why.find("unsupported") != std::string::npos ||
        why.find("non-H.264") != std::string::npos ||
        why.find("cancelled") != std::string::npos ||
        why.find("Server returned 4") != std::string::npos ||
        why.find("HTTP error 4") != std::string::npos)
        return false;
    const int http = netresume::httpStatusFromText(why);
    if (http)
        return http >= 500 && http < 600;
    return netresume::isNetErrno(netresume::errnoFromText(why)) ||
           why.find("Server returned 5XX") != std::string::npos ||
           why.find("connect failed") != std::string::npos ||
           why.find("PREFETCH TIMEOUT") == 0;
}

// Under tvMu. Only a retry explicitly inherits the previous generation's
// budget. A manual tune (even back to this same row) starts fresh.
class LiveRetry {
public:
    static constexpr unsigned limit = 3;
    unsigned attempts() const { return attempts_; }
    bool recovering(uint64_t gen) const { return gen && gen == gen_ && attempts_; }

    bool schedule(uint64_t gen, int64_t steadyMs) {
        if (!gen)
            return false;
        if (gen != gen_) {
            gen_ = gen;
            attempts_ = 0;
            pending_ = false;
        }
        if (pending_)
            return true;
        if (attempts_ == limit)
            return false;
        healthySince_ = lastSample_ = -1;
        due_ = steadyMs + (1000LL << attempts_);
        pending_ = true;
        return true;
    }

    // Sample the reconstructed-picture counter once a second after recovery.
    // A held last frame can still be marked as a decoded picture.
    bool sampleDue(uint64_t gen, int64_t now) const {
        return recovering(gen) && !pending_ && (lastSample_ < 0 || now - lastSample_ >= 1000);
    }

    bool notePlayback(uint64_t gen, int64_t now, int64_t pictures) {
        if (!recovering(gen) || pending_)
            return false;
        if (pictures < 0) {
            lastSample_ = now;
            healthySince_ = -1;
            return false;
        }
        if (healthySince_ < 0 || pictures <= lastPictures_ || now - lastSample_ > 2000)
            healthySince_ = now;
        lastPictures_ = pictures;
        lastSample_ = now;
        if (now - healthySince_ < netresume::kCleanResetMs)
            return false;
        attempts_ = 0;
        healthySince_ = -1;
        return true;
    }

    bool ready(uint64_t current, int64_t steadyMs, int64_t remainingMs) {
        if (current != gen_ || remainingMs <= 0)
            pending_ = false;
        return pending_ && steadyMs >= due_;
    }

    void start(uint64_t nextGen) {
        gen_ = nextGen;
        ++attempts_;
        pending_ = false;
    }

private:
    uint64_t gen_ = 0;
    unsigned attempts_ = 0;
    int64_t due_ = 0;
    int64_t healthySince_ = -1;
    int64_t lastSample_ = -1;
    int64_t lastPictures_ = 0;
    bool pending_ = false;
};

} // namespace misterplex::spelunkr
