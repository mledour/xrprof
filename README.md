# xrprof

Inline self-profiling for OpenXR layers. A layer you **own** drops `xrprof` in,
brackets its own per-frame work, and gets a CSV of how much **CPU** (and, from
Phase 2b, **GPU**) its own code costs — with no separate process and no merge.

It is the inline counterpart to [`OpenXR-Layer-Monitor`](../OpenXR-Layer-Monitor):

| | Monitor (sandwich) | xrprof (inline) |
|---|---|---|
| Measures | a layer you **can't** recompile | a layer you **own** |
| Method | two DLLs around the target, subtract | timestamps **inside** the target |
| GPU on private device | invisible | visible (you pass it the device) |
| Output | two CSVs + offline merge | **one CSV, already final** |

> Status: **Phase 2, step 1 — CPU path complete; GPU path is a no-op stub**
> (`attachD3D11/12`, `GpuScope` compile and do nothing; `gpu_ns` is blank).
> Step 2 fills the GPU inline timer, extracted from the Monitor's
> `utils/gpu_timer.*` in "inject into the caller's command stream" mode.

## Layout

```
xrprof/
├── include/xrprof.h          ← public API (PIMPL; no <Windows.h>/D3D leak)
├── src/
│   ├── xrprof.cpp            ← Probe impl (the ONLY Win32 TU: QPC + cycles)
│   ├── csv_sink.h            ← background CSV writer (portable C++)
│   └── detail/
│       ├── spsc_ring.h       ← lock-free SPSC ring (pure, tested)
│       └── frame_row.h       ← CSV schema + formatting (pure, tested)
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

// around the layer's own per-frame work (multiple scopes per frame are summed,
// so work that straddles the forward call is handled by one scope each side):
{
    xrprof::Probe::CpuScope cpu(*m_probe);
    ... the layer's own code ...
}
m_probe->endFrame(frameEndInfo->displayTime);   // once per frame, last

// session destroy:
m_probe.reset();
```

## CSV output

Written by a background thread to (CLAUDE.md: never outside `localAppData`):

```
<csvDir>/xrprof-<layerName>-<pid>.csv
```

```
# xrprof v1
# layer=XR_APILAYER_MLEDOUR_...
display_time,thread_id,cpu_wall_ns,cpu_cycles,gpu_ns
```

- `cpu_wall_ns` — QPC delta: **latency** the layer adds on the render thread.
- `cpu_cycles` — `QueryThreadCycleTime` delta: **CPU consumed** (excludes
  blocking/preemption; not convertible to ns — variable clock).
- `gpu_ns` — inline GPU span; **blank until Phase 2b**.

## Distribution

Vendored as a **git submodule under each consumer's `external/`** (same pattern
as the SDK submodules), linked **statically** or by adding the source to the
layer's vcxproj. **Never a shared DLL** — that would itself need signing, ACLs,
and presence next to every layer, and be one more module loaded into every game.
