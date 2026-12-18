#pragma once
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <vector>

namespace misterplex::spelunkr {

// MOV may alternate between chunks hundreds of KiB apart for every packet.
// Keep a sliding window over one sequential HTTP read. This is per open and
// never persisted with the MP4 header. Large jumps still use a range seek.
class PlaybackWindow {
public:
    static constexpr int64_t capacity = 1024 * 1024;
    void clear() { first_ = end_ = 0; }

    // Return zero for a miss, positive for a hit and negative on I/O failure.
    // readMore advances the underlying stream, which must be at end_.
    template<class Read>
    int read(int64_t pos, uint8_t* out, int n, Read readMore) {
        if (pos < first_ || first_ == end_ || pos - end_ > capacity / 2)
            return 0;
        while (pos > end_) {
            const auto at = end_ % capacity;
            const int count = int(std::min<int64_t>({pos - end_, capacity - at, 32768}));
            const int got = readMore(bytes_.data() + at, count);
            if (got <= 0)
                return got;
            advance(got);
        }
        if (pos == end_)
            return 0;
        const auto at = pos % capacity;
        const int count = int(std::min<int64_t>({n, end_ - pos, capacity - at}));
        std::memcpy(out, bytes_.data() + at, count);
        return count;
    }

    void append(int64_t pos, const uint8_t* data, int n) {
        if (n > capacity) {
            const int skip = n - int(capacity);
            pos += skip;
            data += skip;
            n -= skip;
        }
        if (pos != end_)
            first_ = end_ = pos;
        if (bytes_.empty())
            bytes_.resize(capacity);
        const auto at = end_ % capacity;
        const int part = int(std::min<int64_t>(n, capacity - at));
        std::memcpy(bytes_.data() + at, data, part);
        if (part < n)
            std::memcpy(bytes_.data(), data + part, n - part);
        advance(n);
    }

private:
    void advance(int n) {
        end_ += n;
        first_ = std::max(first_, end_ - capacity);
    }
    std::vector<uint8_t> bytes_;
    int64_t first_ = 0, end_ = 0;
};
} // namespace misterplex::spelunkr
