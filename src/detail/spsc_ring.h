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
// SpscRing — single-producer / single-consumer lock-free ring buffer.
//
// Lifted verbatim (semantics-wise) from the Monitor's layer.cpp so the inline
// library and the Monitor share ONE proven implementation once they consume the
// same source. Pure: no Win32, no D3D -- so it is unit-tested in isolation
// (tests/test_xrprof.cpp) without a frame loop.
//
// Producer = the render thread (the xr* call thread). Consumer = the CSV writer
// thread. The OpenXR spec serialises per-session frame calls, so there is
// exactly one producer; concurrent producers would tear a slot (plain
// load+store on m_head, not a CAS).
// =============================================================================

#include <atomic>
#include <cstddef>

namespace xrprof::detail {

    template <typename T, std::size_t N>
    class SpscRing {
        static_assert((N & (N - 1)) == 0, "N must be a power of two");
        static constexpr std::size_t kMask = N - 1;

        // Each slot on its own cache line: aligning only the array base would
        // let adjacent rows share a 64-byte line and recreate the
        // producer/consumer false-sharing the head/tail padding avoids.
        struct alignas(64) Slot {
            T value;
        };

      public:
        // Producer: returns false if full (caller bumps a drop counter; the
        // frame thread never blocks).
        bool Push(const T& item) {
            const std::size_t head = m_head.load(std::memory_order_relaxed);
            const std::size_t next = (head + 1) & kMask;
            if (next == m_tail.load(std::memory_order_acquire)) {
                return false;
            }
            m_buffer[head].value = item;
            m_head.store(next, std::memory_order_release);
            return true;
        }

        // Consumer: returns false if empty.
        bool Pop(T& out) {
            const std::size_t tail = m_tail.load(std::memory_order_relaxed);
            if (tail == m_head.load(std::memory_order_acquire)) {
                return false;
            }
            out = m_buffer[tail].value;
            m_tail.store((tail + 1) & kMask, std::memory_order_release);
            return true;
        }

        bool ConsumerEmpty() const {
            return m_tail.load(std::memory_order_relaxed) ==
                   m_head.load(std::memory_order_acquire);
        }

        static constexpr std::size_t Capacity() { return N; }

      private:
        alignas(64) std::atomic<std::size_t> m_head{0};
        alignas(64) std::atomic<std::size_t> m_tail{0};
        alignas(64) Slot m_buffer[N]{};
    };

} // namespace xrprof::detail
