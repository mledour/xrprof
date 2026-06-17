// MIT License
//
// Copyright (c) 2026 Michael Ledour
//
// Permission is hereby granted, free of charge, to any person obtaining a copy
// of this software and associated documentation files (the "Software"), to deal
// in the Software without restriction, including without limitation the rights
// to use, copy, modify, merge, publish, distribute, sublicense, and /or sell
// copies of the Software, and to permit persons to whom the Software is
// furnished to do so, subject to the following conditions :
//
// The above copyright notice and this permission notice shall be included in all
// copies or substantial portions of the Software.
//
// THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
// IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
// FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.IN NO EVENT SHALL THE
// AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
// LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
// OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
// SOFTWARE.

#pragma once

// =============================================================================
// GpuSlotRing — fixed-capacity, single-thread state machine for the in-flight
// GPU query slots. Lifted from the Monitor's utils/gpu_timer.h (detail::
// GpuSlotRing) so the inline lib and the Monitor share ONE proven, unit-tested
// implementation. Holds NO D3D objects -- the concrete backend keeps its query
// handles in a parallel array indexed by the slot_index this returns. Pure ->
// unit-tested without a D3D device.
//
// xrprof addition vs the Monitor: SetFrameIndex(). The inline probe opens a GPU
// span (RecordTimestamp-equivalent) BEFORE it knows the frame's display_time
// (that arrives at endFrame), so it Reserves with a placeholder key and stamps
// the real display_time in afterwards. The sandwich Monitor knew display_time at
// record time and never needed this.
//
// Thread model: every method runs on the render thread (the xr* call thread).
// No internal synchronisation.
// =============================================================================

#include <array>
#include <cstddef>
#include <cstdint>

namespace xrprof::detail {

    enum class GpuSlotState { Idle, Pending };

    template <std::size_t N>
    class GpuSlotRing {
        static_assert(N > 0, "GpuSlotRing capacity must be positive");

      public:
        struct ReserveResult {
            std::size_t slot_index;     // caller writes its query data here
            bool overwrote_pending;     // true => GPU hadn't caught up; bump drops
        };

        // Reserve the next write slot, mark Pending, advance the write cursor.
        // On a full ring, overwrites the oldest pending slot and bumps the read
        // cursor past it so PollResolved never sees a freshly-overwritten slot.
        ReserveResult Reserve(uint64_t display_time) {
            const bool overwriting =
                (m_ring[m_writeIdx].state == GpuSlotState::Pending);
            const std::size_t reserved = m_writeIdx;
            m_ring[m_writeIdx].frame_index = display_time;
            m_ring[m_writeIdx].state = GpuSlotState::Pending;
            m_writeIdx = (m_writeIdx + 1) % N;
            if (overwriting) {
                m_readIdx = m_writeIdx;
            }
            return {reserved, overwriting};
        }

        // xrprof-specific: stamp the real display_time into a slot reserved
        // earlier with a placeholder (open-span happens before endFrame).
        void SetFrameIndex(std::size_t slot_index, uint64_t display_time) {
            m_ring[slot_index].frame_index = display_time;
        }

        // Oldest Pending slot without consuming. false if none Pending.
        bool PeekOldest(std::size_t& slot_index, uint64_t& display_time) const {
            if (m_ring[m_readIdx].state != GpuSlotState::Pending) {
                return false;
            }
            slot_index = m_readIdx;
            display_time = m_ring[m_readIdx].frame_index;
            return true;
        }

        // Mark the oldest Pending slot Idle and advance the read cursor.
        // Precondition: PeekOldest just returned true.
        void ConsumeOldest() {
            m_ring[m_readIdx].state = GpuSlotState::Idle;
            m_readIdx = (m_readIdx + 1) % N;
        }

        // Drop every Pending slot and reset cursors (new monitoring session).
        void Reset() {
            for (auto& s : m_ring) {
                s.state = GpuSlotState::Idle;
                s.frame_index = 0;
            }
            m_writeIdx = 0;
            m_readIdx = 0;
        }

        // Test inspectors (const, inlinable -> zero release cost).
        std::size_t WriteIndex() const { return m_writeIdx; }
        std::size_t ReadIndex() const { return m_readIdx; }
        GpuSlotState SlotStateAt(std::size_t i) const { return m_ring[i].state; }
        uint64_t FrameIndexAt(std::size_t i) const { return m_ring[i].frame_index; }
        static constexpr std::size_t Capacity() { return N; }

      private:
        struct Slot {
            uint64_t frame_index = 0;
            GpuSlotState state = GpuSlotState::Idle;
        };
        std::array<Slot, N> m_ring{};
        std::size_t m_writeIdx = 0;
        std::size_t m_readIdx = 0;
    };

} // namespace xrprof::detail
