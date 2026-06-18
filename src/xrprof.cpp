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

// =============================================================================
// xrprof.cpp — Probe implementation (Win32). The ONLY translation unit that
// touches <Windows.h>; everything else is portable C++.
//
// Phase 2 status: CPU + D3D11 + D3D12 inline GPU paths complete (Phase 2b done).
// =============================================================================

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <Windows.h>

#include <atomic>
#include <deque>
#include <string>
#include <vector>

#include "xrprof.h"
#include "csv_sink.h"
#include "gpu_d3d11.h"
#include "gpu_d3d12.h"
#include "detail/inline_gpu_timer.h"
#include "detail/pending.h"

namespace xrprof {

    namespace {
        // Per-process session counter -> a unique CSV filename per Probe so
        // sequential sessions in one process don't truncate each other's file
        // (review #3). First session (0) gets no suffix; later ones get -s<n>.
        std::atomic<uint64_t> g_sessionCounter{0};

        // QPC delta ticks -> ns, split so (delta * 1e9) never overflows int64
        // for any realistic interval (same trick as the Monitor / XrTelemetry).
        int64_t qpcDeltaToNs(int64_t ticks, int64_t freq) {
            if (freq <= 0 || ticks <= 0) return 0;
            const int64_t whole = ticks / freq;
            const int64_t rem = ticks % freq;
            return whole * 1'000'000'000LL + (rem * 1'000'000'000LL) / freq;
        }
    } // namespace

    // ---- PIMPL: all Win32 + CSV state lives here -------------------------
    class Probe::Impl {
      public:
        explicit Impl(const Config& cfg)
            : m_layerName(cfg.layerName) {
            m_enabled.store(cfg.enabled, std::memory_order_relaxed);

            LARGE_INTEGER f{};
            QueryPerformanceFrequency(&f);
            m_qpcFreq = f.QuadPart;

            // <csvDir>/xrprof-<layerName>-<pid>[-s<n>].csv -- layer name + PID keep
            // two instrumented layers in one process (and concurrent processes)
            // from colliding; the per-process session counter -s<n> (n>0) keeps
            // SEQUENTIAL sessions in one process from truncating each other (review
            // #3 -- each Probe lazy-opens with trunc). The first session has no
            // suffix so the common single-session name stays clean. The sink
            // lazy-opens, so a disabled run writes nothing.
            const uint64_t session =
                g_sessionCounter.fetch_add(1, std::memory_order_relaxed);
            std::string file = "xrprof-" + cfg.layerName + "-" +
                               std::to_string(GetCurrentProcessId());
            if (session > 0) {
                file += "-s" + std::to_string(session);
            }
            file += ".csv";
            m_sink.Start(cfg.csvDir / file, m_layerName);
        }

        ~Impl() {
            // Write out any rows still waiting on a GPU result (blank gpu_ns)
            // before closing the sink, so a session's last frames aren't lost.
            detail::flushPendingUnresolved(
                m_pending, [this](const detail::FrameRow& r) { m_sink.Append(r); });
            m_sink.Stop();
        }

        std::atomic<bool> m_enabled{false};
        int64_t m_qpcFreq = 0;
        std::string m_layerName;

        // Per-frame CPU accumulators. Single render thread (OpenXR serialises
        // per-session frame calls) -> plain members, no atomics needed.
        int64_t m_cpuWallNs = 0;
        uint64_t m_cpuCycles = 0;
        int64_t m_lastEndFrameQpc = 0;  // for frame_interval_ns (wall between endFrames)

        // GPU (inline span). Null until attachD3D11/12 succeeds -> CPU-only.
        // When present, a row is held in m_pending until its GPU span resolves
        // (a few frames later), then patched + drained in display_time order.
        std::unique_ptr<detail::IInlineGpuTimer> m_gpu;
        bool m_spanThisFrame = false;
        std::deque<detail::FrameRow> m_pending;
        std::vector<detail::ResolvedGpuSpan> m_resolved;  // reused scratch, no per-frame alloc

        detail::CsvSink m_sink;
    };

    // ---- ctor / dtor / factory -------------------------------------------
    Probe::Probe() = default;
    Probe::~Probe() = default;  // p_ dtor flushes + joins the writer

    std::unique_ptr<Probe> Probe::Create(const Config& cfg) {
        auto probe = std::unique_ptr<Probe>(new Probe());
        probe->p_ = std::make_unique<Impl>(cfg);
        return probe;
    }

    // ---- enable / lifecycle ----------------------------------------------
    void Probe::setEnabled(bool on) {
        const bool was = p_->m_enabled.exchange(on, std::memory_order_relaxed);
        if (on && !was) {
            // Fresh session: drop stale in-flight GPU spans, held rows, and CPU
            // accumulators so the new session starts clean.
            if (p_->m_gpu) {
                p_->m_gpu->reset();
            }
            p_->m_pending.clear();
            p_->m_spanThisFrame = false;
            p_->m_cpuWallNs = 0;
            p_->m_cpuCycles = 0;
            p_->m_lastEndFrameQpc = 0;
        }
    }
    bool Probe::enabled() const {
        return p_->m_enabled.load(std::memory_order_relaxed);
    }

    // ---- CPU sampling (called by CpuScope) -------------------------------
    int64_t Probe::sampleQpc() const {
        LARGE_INTEGER n{};
        QueryPerformanceCounter(&n);
        return n.QuadPart;
    }
    uint64_t Probe::sampleCycles() const {
        ULONG64 c = 0;
        QueryThreadCycleTime(GetCurrentThread(), &c);
        return c;
    }
    void Probe::accumulateCpu(int64_t qpc0, int64_t qpc1,
                              uint64_t cyc0, uint64_t cyc1) {
        if (!p_->m_enabled.load(std::memory_order_relaxed)) return;
        p_->m_cpuWallNs += qpcDeltaToNs(qpc1 - qpc0, p_->m_qpcFreq);
        if (cyc1 > cyc0) p_->m_cpuCycles += (cyc1 - cyc0);
    }

    // ---- per-frame commit -------------------------------------------------
    void Probe::endFrame(uint64_t displayTime, int64_t frameIntervalNs) {
        if (!p_->m_enabled.load(std::memory_order_relaxed)) {
            p_->m_spanThisFrame = false;  // don't leak a span into a later session
            return;
        }

        detail::FrameRow row;
        row.display_time = displayTime;
        row.thread_id = GetCurrentThreadId();
        row.cpu_wall_ns = p_->m_cpuWallNs;
        row.cpu_cycles = p_->m_cpuCycles;
        row.gpu_ns = -1;  // patched below once the GPU span resolves (if any)
        p_->m_cpuWallNs = 0;
        p_->m_cpuCycles = 0;

        // Frame interval = the % denominator for the stats footer. Prefer the
        // caller-supplied value (the XR predicted display period -- gap-free, so
        // the % is right even when the layer measures intermittently, review #4).
        // Fall back to the wall between consecutive endFrames (inflated across
        // gaps); 0 on the first frame -> excluded from the % aggregates.
        if (frameIntervalNs > 0) {
            row.frame_interval_ns = frameIntervalNs;
        } else {
            const int64_t nowQpc = sampleQpc();
            if (p_->m_lastEndFrameQpc > 0 && nowQpc > p_->m_lastEndFrameQpc) {
                row.frame_interval_ns =
                    qpcDeltaToNs(nowQpc - p_->m_lastEndFrameQpc, p_->m_qpcFreq);
            }
            p_->m_lastEndFrameQpc = nowQpc;
        }

        const auto sink = [this](const detail::FrameRow& r) {
            p_->m_sink.Append(r);
        };

        // Route the row. With a GPU span in flight, hold it in the pending deque
        // until its duration resolves; otherwise write straight through. The
        // middle branch keeps CSV order when a no-span frame follows still-
        // pending span frames.
        if (p_->m_gpu && p_->m_spanThisFrame) {
            p_->m_gpu->commitFrame(displayTime);
            p_->m_pending.push_back(row);
        } else if (p_->m_gpu && !p_->m_pending.empty()) {
            p_->m_pending.push_back(row);
        } else {
            sink(row);
        }
        p_->m_spanThisFrame = false;

        // Drain GPU spans that resolved since the last frame, patching each onto
        // its row (matched by display_time) and emitting in order.
        if (p_->m_gpu) {
            p_->m_resolved.clear();
            p_->m_gpu->pollResolved(p_->m_resolved);
            for (const auto& span : p_->m_resolved) {
                detail::patchAndDrainPending(
                    p_->m_pending, span.display_time,
                    span.valid ? span.gpu_ns : -1, sink);
            }
        }
    }

    // ---- GPU (inline span) -----------------------------------------------
    // Both D3D11 and D3D12 implemented. Span markers go into the layer's own
    // command stream (no self-submission -> no D3D12 sandwich floor), resolve a
    // few frames late, and endFrame above patches each onto its row via the
    // pending deque. A backend ignores an open call for the other API.
    void Probe::attachD3D11(ID3D11Device* device) {
        // Build the inline timer on the device the layer renders on (app
        // device, or a private overlay device). Null on failure -> CPU-only
        // (gpu_ns stays blank). Never throws.
        p_->m_gpu = detail::MakeD3D11InlineGpuTimer(device);
    }
    void Probe::attachD3D12(ID3D12Device* device, ID3D12CommandQueue* queue) {
        // Build the inline timer on the app's (device, DIRECT queue). Null on
        // failure (non-DIRECT queue / resource creation) -> CPU-only.
        p_->m_gpu = detail::MakeD3D12InlineGpuTimer(device, queue);
    }
    void Probe::gpuOpenD3D11(ID3D11DeviceContext* ctx) {
        if (p_->m_gpu && p_->m_enabled.load(std::memory_order_relaxed)) {
            p_->m_gpu->openSpanD3D11(ctx);
            p_->m_spanThisFrame = true;
        }
    }
    void Probe::gpuOpenD3D12(ID3D12GraphicsCommandList* list) {
        if (p_->m_gpu && p_->m_enabled.load(std::memory_order_relaxed)) {
            p_->m_gpu->openSpanD3D12(list);
            p_->m_spanThisFrame = true;
        }
    }
    void Probe::gpuClose() {
        if (p_->m_gpu && p_->m_spanThisFrame) {
            p_->m_gpu->closeSpan();
        }
    }

} // namespace xrprof
