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
// stats.h — running aggregate over the per-frame rows, emitted as a CSV FOOTER.
//
// The Monitor puts its stats in a HEADER because it merges offline (all rows
// known up front). xrprof STREAMS rows from a background writer, so the stats
// are only complete at session end -> a footer. Stats::add() folds one row in
// as it is written (O(1), no buffering); Stats::writeFooter() emits the block
// at Stop. Same figures as the Monitor's merged header:
//
//   # frame_count=N
//   # target_cpu_ms_{mean,min,max}=...
//   # target_cpu_pct_{mean,min,max}=...%        (cpu_wall / frame_interval)
//   # gpu_frame_count=M                         (rows with a resolved GPU span)
//   # target_gpu_ms_{mean,min,max}=...
//   # target_gpu_pct_{mean,min,max}=...%
//
// Pure (no Win32/D3D) -> unit-tested directly.
// =============================================================================

#include <cstdint>
#include <iomanip>
#include <ostream>
#include <vector>

#include "frame_row.h"

namespace xrprof::detail {

    class Stats {
      public:
        // Fold one written row into the running aggregate.
        void add(const FrameRow& r) {
            ++m_count;
            accum(m_cpuMs, static_cast<double>(r.cpu_wall_ns) / 1.0e6);
            if (r.frame_interval_ns > 0) {
                accum(m_cpuPct, static_cast<double>(r.cpu_wall_ns) * 100.0 /
                                    static_cast<double>(r.frame_interval_ns));
            }
            if (r.gpu_ns >= 0) {
                ++m_gpuCount;
                accum(m_gpuMs, static_cast<double>(r.gpu_ns) / 1.0e6);
                if (r.frame_interval_ns > 0) {
                    accum(m_gpuPct, static_cast<double>(r.gpu_ns) * 100.0 /
                                        static_cast<double>(r.frame_interval_ns));
                }
            }
        }

        bool empty() const { return m_count == 0; }

        // Emit the "# ..." footer block. No-op if no rows were recorded.
        void writeFooter(std::ostream& s) const {
            if (m_count == 0) {
                return;
            }
            const auto savedFlags = s.flags();
            const auto savedPrec = s.precision();
            s << std::fixed << std::setprecision(4);

            s << "# frame_count=" << m_count << "\n";
            writeAgg(s, "target_cpu_ms", m_cpuMs, /*pct=*/false);
            writeAgg(s, "target_cpu_pct", m_cpuPct, /*pct=*/true);
            s << "# gpu_frame_count=" << m_gpuCount << "\n";
            if (m_gpuCount > 0) {
                writeAgg(s, "target_gpu_ms", m_gpuMs, /*pct=*/false);
                writeAgg(s, "target_gpu_pct", m_gpuPct, /*pct=*/true);
            }

            s.flags(savedFlags);
            s.precision(savedPrec);
        }

      private:
        struct Agg {
            uint64_t n = 0;
            double sum = 0.0;
            double min = 0.0;
            double max = 0.0;
        };

        static void accum(Agg& a, double v) {
            if (a.n == 0) {
                a.min = a.max = v;
            } else {
                if (v < a.min) a.min = v;
                if (v > a.max) a.max = v;
            }
            a.sum += v;
            ++a.n;
        }

        static void writeAgg(std::ostream& s, const char* name, const Agg& a,
                             bool pct) {
            if (a.n == 0) {
                return;  // e.g. % with no valid frame interval yet
            }
            const char* suffix = pct ? "%" : "";
            s << "# " << name << "_mean=" << (a.sum / static_cast<double>(a.n))
              << suffix << "\n";
            s << "# " << name << "_min=" << a.min << suffix << "\n";
            s << "# " << name << "_max=" << a.max << suffix << "\n";
        }

        uint64_t m_count = 0;     // all rows
        uint64_t m_gpuCount = 0;  // rows with a resolved GPU span
        Agg m_cpuMs;
        Agg m_cpuPct;
        Agg m_gpuMs;
        Agg m_gpuPct;
    };

    // Append a batch of rows, then (re)write the footer at the END of `s`,
    // keeping the footer at EOF. Seeks back over the previous footer so the new
    // rows overwrite it, then writes a fresh footer. EOF only grows (a non-empty
    // batch is longer than any footer-length change), so no truncation/padding
    // is ever needed -- the footer stays present + current at EOF even when a
    // hard process kill (Ctrl+C / window close -> ExitProcess) skips the clean
    // Stop. `footerPos` is the byte offset where the footer begins; the caller
    // sets it just-after-the-header and this updates it in place. Requires `s`
    // opened in BINARY mode so '\n' is one byte and the offsets stay exact.
    inline void appendRowsAndFooter(std::ostream& s, std::streamoff& footerPos,
                                    const std::vector<FrameRow>& rows,
                                    Stats& stats) {
        if (rows.empty()) {
            return;  // nothing new -> leave the existing footer untouched
        }
        s.seekp(footerPos);
        for (const auto& r : rows) {
            writeCsvRow(s, r);
            stats.add(r);
        }
        footerPos = static_cast<std::streamoff>(s.tellp());
        stats.writeFooter(s);
    }

} // namespace xrprof::detail
