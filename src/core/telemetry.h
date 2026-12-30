// Consumer side of the DLL's frame-record ring (see protocol.h).
#pragma once
#include <algorithm>
#include <vector>
#include "protocol.h"

namespace cadence {

class RingReader {
public:
    // Starts reading at the current end (only new frames).
    void sync_to_end(const proto::Shared& s) { next_ = s.write_index.load(std::memory_order_acquire); }

    // Appends all records written since the last call. Records the producer may have
    // overwritten while we copied them are discarded and counted as lost.
    size_t read(const proto::Shared& s, std::vector<proto::FrameRecord>& out) {
        int64_t w = s.write_index.load(std::memory_order_acquire);
        if (next_ < 0 || next_ > w) next_ = w;
        int64_t from = next_;
        const int64_t cap = static_cast<int64_t>(proto::kRingSize) - 256;  // slack for the writer
        if (w - from > cap) { lost_ += (w - cap) - from; from = w - cap; }
        size_t base = out.size();
        for (int64_t i = from; i < w; i++) out.push_back(s.ring[static_cast<size_t>(i % proto::kRingSize)]);
        // Anything the writer lapped during the copy is unreliable.
        int64_t w2 = s.write_index.load(std::memory_order_acquire);
        int64_t safe_from = w2 - static_cast<int64_t>(proto::kRingSize);
        if (safe_from > from) {
            size_t bad = static_cast<size_t>(std::min<int64_t>(safe_from - from, w - from));
            out.erase(out.begin() + static_cast<ptrdiff_t>(base), out.begin() + static_cast<ptrdiff_t>(base + bad));
            lost_ += static_cast<int64_t>(bad);
        }
        next_ = w;
        return out.size() - base;
    }
    int64_t lost() const { return lost_; }

private:
    int64_t next_ = -1;
    int64_t lost_ = 0;
};

}  // namespace cadence
