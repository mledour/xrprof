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
// pending.h — hold-and-patch bookkeeping for async GPU results.
//
// A GPU span's duration only resolves a few frames AFTER the CPU row is built
// (GPU->CPU readback latency). Since a CSV row can't be patched once written, a
// row that has a GPU span in flight is held in a pending deque and only emitted
// once its gpu_ns resolves (or flushed blank at session end). This mirrors
// XrTelemetry's patchAndDrainPending (telemetry_internals.h), adapted to key on
// display_time and patch gpu_ns. Pure -> unit-tested without a frame loop.
//
// Rows with NO GPU span (GPU inactive) are NOT placed here -- the Probe pushes
// them straight to the sink.
// =============================================================================

#include <cstdint>
#include <deque>

#include "frame_row.h"

namespace xrprof::detail {

    // Drain pending rows up to (and including) the one matching
    // `resolvedDisplayTime`, patching its gpu_ns. Rows older than the resolved
    // one (their GPU result never came -- ring overran) are drained as-is, so
    // their gpu_ns keeps its placeholder (blank in the CSV). Rows newer than the
    // resolved one stop the drain (they stay pending for their own resolution).
    //
    // `sink` is any callable taking `const FrameRow&` (production: push to the
    // CsvSink; tests: collect into a vector). It MUST NOT mutate `pending`.
    template <typename Sink>
    void patchAndDrainPending(std::deque<FrameRow>& pending,
                              uint64_t resolvedDisplayTime,
                              int64_t gpuNs,
                              Sink&& sink) {
        while (!pending.empty()) {
            FrameRow& front = pending.front();
            if (front.display_time > resolvedDisplayTime) {
                break;  // future entry -- stop
            }
            if (front.display_time == resolvedDisplayTime) {
                front.gpu_ns = gpuNs;
            }
            const bool wasMatch = (front.display_time == resolvedDisplayTime);
            sink(front);
            pending.pop_front();
            if (wasMatch) {
                break;
            }
        }
    }

    // Drain every remaining pending row as-is (placeholder gpu_ns -> blank).
    // Called at session end / probe teardown when no more GPU results will land.
    template <typename Sink>
    void flushPendingUnresolved(std::deque<FrameRow>& pending, Sink&& sink) {
        while (!pending.empty()) {
            sink(pending.front());
            pending.pop_front();
        }
    }

} // namespace xrprof::detail
