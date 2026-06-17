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
// gpu_d3d11.h — factory for the D3D11 inline GPU span timer.
//
// Builds a GpuTimerD3D11 (implements detail::IInlineGpuTimer) on the device the
// layer renders on. Timestamps are issued on that device's IMMEDIATE context
// (the single-threaded context the layer's draws go on), so the open/close
// markers bracket the layer's GPU work inline in its own stream -- no separate
// submission, hence none of the Monitor's D3D12-style sandwich floor.
//
// Forward-declared ID3D11Device keeps this header D3D-free; gpu_d3d11.cpp pulls
// <d3d11.h>.
// =============================================================================

#include <memory>

#include "detail/inline_gpu_timer.h"

struct ID3D11Device;

namespace xrprof::detail {

    // Returns nullptr if `device` is null or any query creation fails -- the
    // caller (Probe::attachD3D11) then stays CPU-only (gpu_ns blank). Never throws.
    std::unique_ptr<IInlineGpuTimer> MakeD3D11InlineGpuTimer(ID3D11Device* device);

} // namespace xrprof::detail
