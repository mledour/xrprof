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
// frame_row.h — the on-disk CSV schema for an inline-profiled layer.
//
// Unlike the Monitor (two DLLs -> two CSVs -> offline merge), the inline probe
// is ONE DLL measuring itself, so it writes the FINAL per-frame values directly
// -- no pre/post, no displayTime join, no merge step. Pure (no Win32/D3D) so
// the format is unit-tested directly.
// =============================================================================

#include <cstdint>
#include <ostream>
#include <string>

namespace xrprof::detail {

    struct FrameRow {
        uint64_t display_time = 0;   // XrFrameEndInfo::displayTime (the frame key)
        uint32_t thread_id = 0;      // render thread that ran the scopes
        int64_t cpu_wall_ns = 0;     // sum of CpuScope QPC deltas (latency added)
        uint64_t cpu_cycles = 0;     // sum of CpuScope thread-cycle deltas (CPU consumed)
        int64_t gpu_ns = -1;         // <0 => not measured this frame (blank column)
        int64_t frame_interval_ns = 0;  // % denominator: the caller's frame period
                                        // (XR predicted period) if given to endFrame,
                                        // else the wall between endFrames; 0 = unknown
                                        // (first frame) -> excluded from the % stats
    };

    // The sink imbues std::locale::classic() before calling these, so a host
    // that installed a thousands-grouping global locale cannot inject separators
    // into the integer columns. These functions therefore just stream.
    inline void writeCsvHeader(std::ostream& s, const std::string& layerName) {
        s << "# xrprof v1\n"
          << "# layer=" << layerName << "\n"
          << "# cpu_wall_ns = QueryPerformanceCounter delta, ns (latency the layer added)\n"
          << "# cpu_cycles  = QueryThreadCycleTime delta (CPU consumed; NOT convertible to ns)\n"
          << "# gpu_ns      = inline GPU span, ns; blank = not measured this frame\n"
          << "# frame_interval_ns = wall between consecutive frames; denominator for the % stats\n"
          << "display_time,thread_id,cpu_wall_ns,cpu_cycles,gpu_ns,frame_interval_ns\n";
    }

    inline void writeCsvRow(std::ostream& s, const FrameRow& r) {
        s << r.display_time << ',' << r.thread_id << ',' << r.cpu_wall_ns << ','
          << r.cpu_cycles << ',';
        if (r.gpu_ns >= 0) {
            s << r.gpu_ns;  // else: blank gpu column
        }
        s << ',' << r.frame_interval_ns << '\n';
    }

} // namespace xrprof::detail
