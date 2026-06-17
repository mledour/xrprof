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
// Phase 2 status: CPU path complete; GPU path = no-op stubs (Phase 2b extracts
// the Monitor's gpu_timer in inline mode and fills gpuOpen*/gpuClose +
// endFrame's GPU drain).
// =============================================================================

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <Windows.h>

#include <atomic>
#include <string>

#include "xrprof.h"
#include "csv_sink.h"

namespace xrprof {

    namespace {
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

            // <csvDir>/xrprof-<layerName>-<pid>.csv -- layer name + PID keep two
            // instrumented layers in one process (and concurrent processes) from
            // colliding. The sink lazy-opens, so a disabled run writes nothing.
            const std::string file = "xrprof-" + cfg.layerName + "-" +
                                     std::to_string(GetCurrentProcessId()) + ".csv";
            m_sink.Start(cfg.csvDir / file, m_layerName);
        }

        ~Impl() { m_sink.Stop(); }

        std::atomic<bool> m_enabled{false};
        int64_t m_qpcFreq = 0;
        std::string m_layerName;

        // Per-frame CPU accumulators. Single render thread (OpenXR serialises
        // per-session frame calls) -> plain members, no atomics needed.
        int64_t m_cpuWallNs = 0;
        uint64_t m_cpuCycles = 0;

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
        p_->m_enabled.store(on, std::memory_order_relaxed);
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
    void Probe::endFrame(uint64_t displayTime) {
        if (!p_->m_enabled.load(std::memory_order_relaxed)) return;

        detail::FrameRow row;
        row.display_time = displayTime;
        row.thread_id = GetCurrentThreadId();
        row.cpu_wall_ns = p_->m_cpuWallNs;
        row.cpu_cycles = p_->m_cpuCycles;
        row.gpu_ns = -1;  // Phase 2b: drain the resolved inline GPU span here.

        p_->m_sink.Append(row);

        p_->m_cpuWallNs = 0;
        p_->m_cpuCycles = 0;
    }

    // ---- GPU: NO-OP STUBS (Phase 2b) -------------------------------------
    // Phase 2b extracts the Monitor's utils/gpu_timer.* in "inject into the
    // caller's command stream" mode: gpuOpenD3D11/12 record the open timestamp
    // on the passed context/list, gpuClose records the close, and endFrame above
    // drains whatever the GPU has resolved (a few frames late) into gpu_ns.
    void Probe::attachD3D11(ID3D11Device*) {}
    void Probe::attachD3D12(ID3D12Device*, ID3D12CommandQueue*) {}
    void Probe::gpuOpenD3D11(ID3D11DeviceContext*) {}
    void Probe::gpuOpenD3D12(ID3D12GraphicsCommandList*) {}
    void Probe::gpuClose() {}

} // namespace xrprof
