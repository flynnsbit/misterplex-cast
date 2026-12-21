#include "spelunkr/live_retry.hpp"
#include "spelunkr/fe.hpp"
#include <cassert>

using namespace misterplex::spelunkr;

int main() {
    FailedItemHandoff failures;
    failures.post(4, 12, 0, "read: Input/output error", {}, true);
    auto failure = failures.take();
    assert(failure.sourceError && transientLiveError(failure.why));
    assert(!failures.take().generation);
    failures.post(4, 12, 0, "unsupported video format: MBAFF");
    assert(!failures.take().sourceError);
    for (auto msg : {"read: Connection reset by peer", "open: Connection timed out",
                     "ARCHIVE FAILED metadata HTTP 503", "PREFETCH FAILED open: Connection refused",
                     "PREFETCH TIMEOUT", "Server returned 5XX Server Error"})
        assert(transientLiveError(msg));
    for (auto msg : {"unsupported resolution 1920x1080", "unsupported video format: MBAFF",
                     "non-H.264", "read: Invalid data found when processing input",
                     "read: Immediate exit requested", "read: End of file", "cancelled",
                     "Server returned 404: Input/output error", "PREFETCH FAILED HTTP 403"})
        assert(!transientLiveError(msg));

    LiveRetry retry;
    assert(!retry.schedule(0, 0));
    // The channel 52 read failure, followed by two failed reopens.
    uint64_t gen = failure.generation;
    int64_t now = 100;
    for (auto delay : {1000, 2000, 4000}) {
        assert(retry.schedule(gen, now));
        assert(retry.schedule(gen, now + 5)); // duplicate cannot defer or multiply the retry
        assert(!retry.ready(gen, now + delay - 1, 50000));
        now += delay;
        assert(retry.ready(gen, now, 50000));
        retry.start(++gen);
        assert(!retry.ready(gen, now, 50000));
        assert(retry.recovering(gen));
    }
    assert(retry.attempts() == 3 && !retry.schedule(gen, now));
    // Recovered on the last attempt. Stalls, pauses and stale generations
    // cannot turn a brief recovery into a fresh budget.
    assert(retry.sampleDue(gen, now));
    assert(!retry.notePlayback(gen, now, 1));
    assert(!retry.sampleDue(gen, now + 999));
    for (int i = 1; i <= 30; ++i)
        assert(!retry.notePlayback(gen, now += 1000, 1));
    assert(!retry.notePlayback(gen, now += 1000, -1));
    assert(!retry.notePlayback(gen, now += 1000, 2));
    assert(!retry.notePlayback(gen, now += 30000, 3)); // missing observations
    for (int i = 1; i < 30; ++i)
        assert(!retry.notePlayback(gen, now += 1000, 3 + i));
    assert(!retry.sampleDue(gen, now + 999));
    assert(!retry.notePlayback(gen - 1, now + 1000, 34));
    assert(retry.attempts() == 3);
    assert(retry.notePlayback(gen, now += 1000, 34));
    assert(!retry.sampleDue(gen, now + 1000));
    assert(retry.attempts() == 0 && retry.schedule(gen, now));
    assert(!retry.ready(gen, now + 999, 50000));
    assert(retry.ready(gen, now + 1000, 50000));
    retry.start(++gen);
    assert(!retry.notePlayback(gen, now += 1000, 1));
    assert(retry.schedule(gen, now));
    assert(!retry.sampleDue(gen, now + 1000));
    assert(!retry.notePlayback(gen, now + 30000, 100));
    assert(retry.attempts() == 1);
    assert(retry.schedule(++gen, now)); // fresh tune
    assert(!retry.ready(gen + 1, now + 1000, 50000)); // zap
    assert(!retry.ready(gen, now + 1001, 50000));
    assert(retry.schedule(++gen, now));
    assert(!retry.ready(0, now + 1000, 50000)); // stopped
    assert(!retry.ready(gen, now + 1001, 50000));
    assert(retry.schedule(++gen, now));
    assert(!retry.ready(gen, now + 1000, 0)); // boundary wins

    NowPlaying ad;
    ad.timetable = ad.commercial = true;
    ad.startMs = 10000;
    ad.endMs = 40000;
    ad.fileBaseMs = 513447;
    assert(ad.scheduledSeekAt(13500) == 516947);
    assert(ad.scheduledSeekAt(40000) == -1);
}
