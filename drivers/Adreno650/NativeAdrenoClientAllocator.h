/* SPDX-License-Identifier: MIT */
#ifndef NATIVE_ADRENO_CLIENT_ALLOCATOR_H
#define NATIVE_ADRENO_CLIENT_ALLOCATOR_H
#include <stddef.h>
#include <stdint.h>

/* Dynamic GPU client slot and coalescing VA window allocator.
 * Replaces the fixed 4-slot / static kClientWindows[] table so many Metal
 * processes can coexist dynamically inside the shared GPU VA aperture.
 *
 * Pure C++ (no IOKit headers) so allocation, non-overlap, fallback sizing,
 * and interval coalescing are host-testable. */
class NativeAdrenoClientAllocator final {
public:
    enum : uint32_t { MaxClients = 32u };
    enum : size_t { MaxFreeIntervals = 64u };
    enum : uint64_t {
        PageBytes = 4096ull,
        RenderServerSizes = 4u,
        ClientSizes = 3u
    };

    struct Interval {
        uint64_t start = 0;
        uint64_t bytes = 0;
    };

    void init(uint64_t aperture_start, uint64_t aperture_bytes) {
        aperture_start_ = aperture_start & ~(PageBytes - 1ull);
        aperture_bytes_ = aperture_bytes & ~(PageBytes - 1ull);
        slots_mask_ = 0u;
        split_=false;
        free_count_ = 0u;
        if (aperture_bytes_ >= PageBytes) {
            free_[0] = {aperture_start_, aperture_bytes_};
            free_count_ = 1u;
        }
    }

    // The DBY GPU page tables cover all 32 bits. Keep the bridge and
    // the highest 256 MiB completely outside the native address allocator.
    bool extendDby(unsigned input) {
        if(input!=32u || split_ || slots_mask_ || free_count_!=1 ||
           free_[0].start!=0x04000000ull || free_[0].bytes!=0x74000000ull)return false;
        free_[1]={0x80000000ull,0x70000000ull};
        free_count_=2;split_=true;
        return true;
    }
    bool allocate(bool is_render_server, uint32_t *slot_out,
                  uint64_t *va_start_out, uint64_t *va_bytes_out, bool compactDesktop=false, bool lightPeer=false, bool decoder=false) {
        if (!slot_out || !va_start_out || !va_bytes_out) return false;
        *slot_out = MaxClients;
        *va_start_out = 0;
        *va_bytes_out = 0;

        uint32_t slot = MaxClients;
        if (is_render_server && !(slots_mask_ & 1u)) {
            slot = 0u;
        } else {
            for (uint32_t i = 1u; i < MaxClients; ++i) {
                if (!(slots_mask_ & (1u << i))) {
                    slot = i;
                    break;
                }
            }
        }
        if (slot >= MaxClients) return false;

        static const uint64_t kRenderPrefs[RenderServerSizes] = {
            1024ull << 20, 768ull << 20, 512ull << 20, 256ull << 20
        };
        static const uint64_t kClientPrefs[ClientSizes] = {
            128ull << 20, 64ull << 20, 32ull << 20
        };
        const uint64_t *prefs = is_render_server ? kRenderPrefs : kClientPrefs;
        const size_t pref_count = is_render_server ? RenderServerSizes : ClientSizes;

        uint64_t chosen_start = 0, chosen_bytes = 0;
        // DBY U35 measured a 438 MiB render high-water mark. Reserve 576 MiB
        // only at creation. Never move a live mapping or borrow the bridge VA.
        static const uint64_t desktopRender[RenderServerSizes]={
            1024ull<<20,576ull<<20,512ull<<20,256ull<<20
        };
        if(compactDesktop && is_render_server && !split_)prefs=desktopRender;
        const size_t first=compactDesktop && (is_render_server || !decoder)?(!is_render_server && lightPeer?2u:1u):0u;
        for (size_t p = first; p < pref_count; ++p) {
            if (takeVa(prefs[p], is_render_server, &chosen_start)) {
                chosen_bytes = prefs[p];
                break;
            }
        }
        if (!chosen_bytes) return false;

        slots_mask_ |= (1u << slot);
        *slot_out = slot;
        *va_start_out = chosen_start;
        *va_bytes_out = chosen_bytes;
        return true;
    }

    void release(uint32_t slot, uint64_t va_start, uint64_t va_bytes) {
        if (slot < MaxClients) {
            slots_mask_ &= ~(1u << slot);
        }
        if (va_bytes >= PageBytes) {
            giveVa(va_start, va_bytes);
        }
    }

    uint32_t activeClients() const {
        uint32_t n = 0;
        for (uint32_t i = 0; i < MaxClients; ++i) {
            if (slots_mask_ & (1u << i)) ++n;
        }
        return n;
    }

    uint64_t largestFreeBytes() const {
        uint64_t result=0;
        for(size_t i=0;i<free_count_;i++)if(free_[i].bytes>result)result=free_[i].bytes;
        return result;
    }
    size_t freeIntervalCount() const { return free_count_; }

    uint64_t totalFreeBytes() const {
        uint64_t total = 0;
        for (size_t i = 0; i < free_count_; ++i) total += free_[i].bytes;
        return total;
    }

private:
    bool split_=false;
    bool takeVa(uint64_t bytes, bool from_low, uint64_t *start_out) {
        int best = -1;
        for (size_t i = 0; i < free_count_; ++i) {
            if (free_[i].bytes < bytes) continue;
            if(split_) {
                const bool high=free_[i].start>=0x80000000ull;
                if(from_low && high)continue;
                // Use low space first. Keep the render server's contiguous
                // 768 MiB available even if helpers start before it.
                if(!from_low && !high && !(slots_mask_&1u) && free_[i].start<0x34000000ull &&
                   free_[i].start+free_[i].bytes-bytes<0x34000000ull)continue;
                if(high && best>=0 && free_[best].start<0x80000000ull)continue;
            }
            if (from_low) {
                /* Render server takes the lowest fitting interval (0x20000000..). */
                best = static_cast<int>(i);
                break;
            }
            /* Non-render-server clients use best-fit (preferring higher intervals to keep low space contiguous). */
            if (best < 0 || free_[i].bytes < free_[best].bytes ||
                (free_[i].bytes == free_[best].bytes && free_[i].start > free_[best].start)) {
                best = static_cast<int>(i);
            }
        }
        if (best < 0) return false;

        Interval &iv = free_[best];
        if (from_low) {
            *start_out = iv.start;
            iv.start += bytes;
            iv.bytes -= bytes;
        } else {
            /* Carve from the top of the interval so low space stays contiguous for render server. */
            *start_out = iv.start + iv.bytes - bytes;
            iv.bytes -= bytes;
        }
        if (iv.bytes == 0) {
            for (size_t i = static_cast<size_t>(best); i + 1 < free_count_; ++i) {
                free_[i] = free_[i + 1];
            }
            --free_count_;
        }
        return true;
    }

    void giveVa(uint64_t start, uint64_t bytes) {
        if (!bytes) return;
        size_t at = 0;
        while (at < free_count_ && free_[at].start < start) ++at;
        /* Coalesce with existing adjacent intervals before inserting a new slot so fragmented frees do not drop VA ranges. */
        const bool merge_prev = (at > 0 && free_[at - 1].start + free_[at - 1].bytes == start);
        const bool merge_next = (at < free_count_ && start + bytes == free_[at].start);
        if (merge_prev && merge_next) {
            free_[at - 1].bytes += bytes + free_[at].bytes;
            for (size_t i = at; i + 1 < free_count_; ++i) free_[i] = free_[i + 1];
            --free_count_;
            return;
        }
        if (merge_prev) {
            free_[at - 1].bytes += bytes;
            return;
        }
        if (merge_next) {
            free_[at].start = start;
            free_[at].bytes += bytes;
            return;
        }
        if (free_count_ >= MaxFreeIntervals) return;
        for (size_t i = free_count_; i > at; --i) free_[i] = free_[i - 1];
        free_[at] = {start, bytes};
        ++free_count_;
    }

    uint64_t aperture_start_ = 0;
    uint64_t aperture_bytes_ = 0;
    uint32_t slots_mask_ = 0;
    Interval free_[MaxFreeIntervals]{};
    size_t free_count_ = 0;
};
#endif
