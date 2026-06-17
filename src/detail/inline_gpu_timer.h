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
// inline_gpu_timer.h — backend interface for the inline GPU span timer.
//
// A span = TWO timestamps (open + close) recorded into the CALLER's command
// stream (the context/list the layer renders on), NOT self-submitted -> no
// D3D12 sandwich floor. The duration resolves a few frames later; pollResolved
// drains what's ready. The Probe ties resolved spans back to CPU rows via the
// pending deque (pending.h).
//
// Sequence per frame:
//   openSpanD3D11(ctx) / openSpanD3D12(list)   -- record the OPEN timestamp now
//   ... the layer's own draws ...
//   closeSpan()                                -- record the CLOSE timestamp
//   commitFrame(display_time)                  -- stamp the span's frame key
//   pollResolved(out)                          -- drain resolved spans (any frame)
//
// Concrete backends (Phase 2b part 2+): GpuTimerD3D11, GpuTimerD3D12. The
// openSpan* methods default to no-op so a D3D11 backend ignores a D3D12 open
// call and vice-versa; the Probe forwards whichever matches the attached device.
//
// Forward-declared D3D types keep this header D3D-free and includable anywhere.
// =============================================================================

#include <cstdint>
#include <vector>

struct ID3D11DeviceContext;
struct ID3D12GraphicsCommandList;

namespace xrprof::detail {

    // One resolved GPU span. valid == false => the measurement is unusable
    // (D3D11 disjoint reported Disjoint, or a zero frequency); the Probe leaves
    // gpu_ns blank for that frame.
    struct ResolvedGpuSpan {
        uint64_t display_time;
        int64_t gpu_ns;
        bool valid;
    };

    class IInlineGpuTimer {
      public:
        virtual ~IInlineGpuTimer() = default;

        // Record the OPEN timestamp into the given stream. Backend keeps the
        // handle for the matching closeSpan(). Defaults no-op so a mismatched
        // backend (D3D12 timer asked for a D3D11 open) safely ignores it.
        virtual void openSpanD3D11(ID3D11DeviceContext*) {}
        virtual void openSpanD3D12(ID3D12GraphicsCommandList*) {}

        // Record the CLOSE timestamp into the same stream as the open.
        virtual void closeSpan() = 0;

        // Stamp the just-closed span with the frame's display_time (known only
        // at endFrame, after the span's draws were submitted).
        virtual void commitFrame(uint64_t display_time) = 0;

        // Drain every span whose GPU result has resolved (oldest first),
        // appending to `out`. Non-blocking.
        virtual void pollResolved(std::vector<ResolvedGpuSpan>& out) = 0;

        // Drop all in-flight spans (new monitoring session).
        virtual void reset() = 0;
    };

} // namespace xrprof::detail
