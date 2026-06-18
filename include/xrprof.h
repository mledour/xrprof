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
// xrprof.h — inline self-profiling for OpenXR layers.   PUBLIC API.
//
// STATUS (Phase 2 complete): CPU + D3D11 + D3D12 inline GPU paths implemented --
// QPC wall time + QueryThreadCycleTime summed across scopes; GPU spans injected
// into the layer's own command stream (D3D11 immediate context / D3D12 command
// list -> no sandwich floor), resolved async and written to one CSV per process.
//
// USAGE (one Probe per session, on the render thread):
//   m_probe = xrprof::Probe::Create({cfgDir, "XR_APILAYER_..._name", flag});
//   ...
//   {
//       xrprof::Probe::CpuScope cpu(*m_probe);   // bracket THIS layer's work
//       ... the layer's own code ...
//   }                                            // multiple scopes per frame sum
//   m_probe->endFrame(displayTime);              // once per frame, last
//
// PIMPL: the public header stays free of <Windows.h> / D3D / the CSV writer.
// All of that lives in src/xrprof.cpp behind Probe::Impl.
// =============================================================================

#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>

// Forward-declared: the consumer passes the device/context/queue it ACTUALLY
// renders on. The .cpp pulls the real D3D headers (Phase 2b).
struct ID3D11Device;
struct ID3D11DeviceContext;
struct ID3D12Device;
struct ID3D12CommandQueue;
struct ID3D12GraphicsCommandList;

namespace xrprof {

    // Where + whether to record. The LAYER fills this from its own config;
    // the library never imposes a config system, it only reads `enabled`.
    struct Config {
        // Directory for the CSV -- the layer's own %LOCALAPPDATA% subfolder.
        // The library appends "xrprof-<layerName>-<pid>.csv" so two instrumented
        // layers in one process (and concurrent processes) never collide.
        std::filesystem::path csvDir;
        // Goes into the CSV filename + the "# layer=" header line.
        std::string layerName;
        // Master switch. false => scopes + endFrame are cheap no-ops. The layer
        // flips it from its config and/or a hotkey (see setEnabled).
        bool enabled = false;
    };

    class Probe {
      public:
        // Never returns null: on a later attach failure it stays a live but
        // GPU-inert Probe, so call sites need no null guards. Opens the CSV
        // lazily (on the first row), so a disabled session writes nothing.
        static std::unique_ptr<Probe> Create(const Config&);
        ~Probe();

        Probe(const Probe&) = delete;
        Probe& operator=(const Probe&) = delete;

        // Bind the GPU backend to the device/queue the layer renders on -- call
        // from wherever that device exists (for a lazily-built private overlay
        // device, that is the renderer's build site, not xrCreateSession).
        // Optional: skip for CPU-only. NO-OP until Phase 2b. Idempotent.
        void attachD3D11(ID3D11Device*);
        void attachD3D12(ID3D12Device*, ID3D12CommandQueue*);

        // Live toggle (the layer's hotkey path). Cheap.
        void setEnabled(bool);
        bool enabled() const;

        // Commit this frame's row (sum of all CpuScopes since the last call + the
        // resolved GPU span) keyed on displayTime, and drain resolved GPU results.
        // No-op when disabled. Call once per frame, last.
        //
        // frameIntervalNs is the % denominator for the stats footer. Pass the XR
        // predicted display period (XrFrameState::predictedDisplayPeriod) when you
        // have it -- it's gap-free, so the % stays correct even when the layer
        // measures intermittently. Leave 0 (default) to fall back to the wall time
        // between consecutive endFrame calls (inflated across gaps -> understated %).
        void endFrame(uint64_t displayTime, int64_t frameIntervalNs = 0);

        // ---- per-frame measurement scopes (RAII) --------------------------
        //
        // CpuScope: QueryPerformanceCounter (+ QueryThreadCycleTime) over its
        // lifetime. MULTIPLE per frame are summed -- so a layer whose work
        // straddles the forward (work before AND after OpenXrApi::xrEndFrame,
        // like XrTelemetry) brackets each part with its own scope, and the
        // runtime call between them is naturally excluded.
        //   wall_ns  = latency the layer added on the render thread
        //   cycles   = CPU it actually consumed (excludes blocking/preemption)
        class CpuScope {
          public:
            explicit CpuScope(Probe& p)
                : probe_(p), qpc0_(p.sampleQpc()), cyc0_(p.sampleCycles()) {}
            ~CpuScope() {
                probe_.accumulateCpu(qpc0_, probe_.sampleQpc(),
                                     cyc0_, probe_.sampleCycles());
            }
            CpuScope(const CpuScope&) = delete;
            CpuScope& operator=(const CpuScope&) = delete;

          private:
            Probe& probe_;
            int64_t qpc0_;
            uint64_t cyc0_;
        };

        // GpuScope: inserts a timestamp into the CALLER'S command stream at ctor
        // (open) and another at dtor (close) -- so it MUST be constructed where
        // the draws are submitted, on the same context/list the layer renders
        // on. Inline => no separate submission => none of the Monitor's D3D12
        // ~290us sandwich floor. NO-OP until Phase 2b.
        class GpuScope {
          public:
            GpuScope(Probe& p, ID3D11DeviceContext* ctx) : probe_(p) {
                probe_.gpuOpenD3D11(ctx);
            }
            GpuScope(Probe& p, ID3D12GraphicsCommandList* list) : probe_(p) {
                probe_.gpuOpenD3D12(list);
            }
            ~GpuScope() { probe_.gpuClose(); }
            GpuScope(const GpuScope&) = delete;
            GpuScope& operator=(const GpuScope&) = delete;

          private:
            Probe& probe_;
        };

      private:
        Probe();  // built by Create()

        // Called by the nested scopes (C++11: a nested class may access the
        // enclosing class's private members). Defined in src/xrprof.cpp.
        int64_t sampleQpc() const;
        uint64_t sampleCycles() const;
        void accumulateCpu(int64_t qpc0, int64_t qpc1,
                           uint64_t cyc0, uint64_t cyc1);
        void gpuOpenD3D11(ID3D11DeviceContext*);
        void gpuOpenD3D12(ID3D12GraphicsCommandList*);
        void gpuClose();

        class Impl;
        std::unique_ptr<Impl> p_;
    };

} // namespace xrprof
