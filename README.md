# xrprof

Inline self-profiling for OpenXR layers. A layer you **own** drops `xrprof` in,
brackets its own per-frame work, and gets a CSV of how much **CPU and GPU** its
own code costs — with no separate process and no merge.

It is the inline counterpart to [`OpenXR-Layer-Monitor`](../OpenXR-Layer-Monitor):

| | Monitor (sandwich) | xrprof (inline) |
|---|---|---|
| Measures | a layer you **can't** recompile | a layer you **own** |
| Method | two DLLs around the target, subtract | timestamps **inside** the target |
| GPU on private device | invisible | visible (you pass it the device) |
| Output | two CSVs + offline merge | **one CSV, already final** |

> Status: **Phase 2 complete — CPU + GPU (D3D11 & D3D12) inline paths working.**
> GPU spans are injected into the layer's own command stream (no D3D12 sandwich
> floor) and resolved asynchronously. Vulkan / OpenGL have no GPU backend yet
> (CPU still works; `gpu_ns` stays blank).

## Layout

```
xrprof/
├── include/xrprof.h          ← public API (PIMPL; no <Windows.h>/D3D leak)
├── src/
│   ├── xrprof.cpp            ← Probe impl (Win32: QPC + cycles + GPU routing)
│   ├── gpu_d3d11.cpp/.h      ← D3D11 inline GPU span timer
│   ├── gpu_d3d12.cpp/.h      ← D3D12 inline GPU span timer
│   ├── csv_sink.h            ← background CSV writer (portable C++)
│   └── detail/
│       ├── spsc_ring.h        ← lock-free SPSC ring (pure, tested)
│       ├── gpu_slot_ring.h    ← in-flight GPU query slots (pure, tested)
│       ├── pending.h          ← async-GPU hold-and-patch deque (pure, tested)
│       ├── inline_gpu_timer.h ← GPU backend interface
│       └── frame_row.h        ← CSV schema + formatting (pure, tested)
├── tests/test_xrprof.cpp     ← pure-logic tests (no Win32/D3D)
└── CMakeLists.txt            ← lib + tests; lib is WIN32-only
```

## Build & test

```sh
cmake -S . -B build
cmake --build build
ctest --test-dir build --output-on-failure   # runs the pure tests anywhere
```

The pure tests build on any OS. The `xrprof` static lib builds on Windows only
(it uses `QueryPerformanceCounter` / `QueryThreadCycleTime`).

## Using it from a layer (preview)

```cpp
#include <xrprof.h>

// session create:
m_probe = xrprof::Probe::Create({cfgDir, LayerName, m_config.selfProfile});

// optional GPU: attach the device the layer renders on (app device, or a
// private overlay device), wherever it becomes available:
m_probe->attachD3D11(device);                 // or attachD3D12(device, queue)

// around the layer's own per-frame work (multiple CpuScopes per frame sum, so
// work straddling the forward call is handled by one scope each side):
{
    xrprof::Probe::CpuScope cpu(*m_probe);
    xrprof::Probe::GpuScope gpu(*m_probe, ctx);   // D3D11 context / D3D12 cmd list
    ... the layer's own draws ...
}
// once per frame, last. The 2nd arg is the % denominator: pass the XR predicted
// display period (gap-free); omit it to fall back to wall time between calls.
m_probe->endFrame(frameEndInfo->displayTime, frameState.predictedDisplayPeriod);

// session destroy:
m_probe.reset();
```

For **D3D12**, submit the command list that carried the `GpuScope` (Execute­Command­Lists)
**before** calling `endFrame` — `endFrame` signals the fence that gates the readback.

## CSV output

Written by a background thread to (CLAUDE.md: never outside `localAppData`):

```
<csvDir>/xrprof-<layerName>-<pid>.csv          first session in the process
<csvDir>/xrprof-<layerName>-<pid>-s<n>.csv     subsequent sessions (n = 1, 2, …)
```

```
# xrprof v1
# layer=XR_APILAYER_MLEDOUR_...
display_time,thread_id,cpu_wall_ns,cpu_cycles,gpu_ns,frame_interval_ns
   ... one row per measured frame ...
# frame_count=1842
# target_cpu_ms_mean=0.0123        (+ _min / _max)
# target_cpu_pct_mean=0.1110%      (+ _min / _max)
# gpu_frame_count=1839
# target_gpu_ms_mean=0.0840        (+ _min / _max)
# target_gpu_pct_mean=0.7560%      (+ _min / _max)
```

- `cpu_wall_ns` — QPC delta: **latency** the layer adds on the render thread.
- `cpu_cycles` — `QueryThreadCycleTime` delta: **CPU consumed** (excludes
  blocking/preemption; not convertible to ns — variable clock).
- `gpu_ns` — inline GPU span duration (ns); blank if not measured this frame
  (no GPU backend attached, Vulkan/OpenGL host, or the span was dropped/stale).
- `frame_interval_ns` — wall between consecutive frames; the denominator for the
  `_pct` stats. 0 on the first frame / after a gap (then excluded from `_pct`).

A **stats footer** (`# ...` lines) sits at the bottom — the same figures as the
Monitor's merged-CSV header. It's **rewritten live at the end of the file on each
flush** (the writer seeks back over the previous footer; EOF only grows, so no
truncation is needed), so it stays current and **survives a hard process kill**
(Ctrl+C / window close → ExitProcess, no clean shutdown) — it isn't only written
at session end. `_pct` = cost ÷ `frame_interval_ns`; `gpu_frame_count` counts only
frames with a resolved GPU span.

## Distribution

Vendored as a **git submodule under each consumer's `external/`** (same pattern
as the SDK submodules), linked **statically** or by adding the source to the
layer's vcxproj. **Never a shared DLL** — that would itself need signing, ACLs,
and presence next to every layer, and be one more module loaded into every game.
