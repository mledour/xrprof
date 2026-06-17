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
// gpu_d3d12.h — factory for the D3D12 inline GPU span timer.
//
// Unlike the Monitor's sandwich D3D12 timer (which owns per-slot command lists
// and ExecuteCommandLists itself -> the ~290us idle floor), this injects its two
// EndQuery markers + the ResolveQueryData into the LAYER'S OWN command list (the
// one passed to GpuScope) -- no separate submission, no floor. It signals a
// fence on the app's queue at commitFrame (after the layer submitted that list)
// so pollResolved knows when the readback buffer is safe to read.
//
// The queue MUST be DIRECT (the OpenXR D3D12 binding's render queue); a
// compute/copy queue is refused -> nullptr -> caller stays CPU-only.
// =============================================================================

#include <memory>

#include "detail/inline_gpu_timer.h"

struct ID3D12Device;
struct ID3D12CommandQueue;

namespace xrprof::detail {

    // Returns nullptr if device/queue is null, the queue isn't DIRECT, or any
    // resource creation fails -- caller (Probe::attachD3D12) then stays CPU-only.
    // Never throws.
    std::unique_ptr<IInlineGpuTimer> MakeD3D12InlineGpuTimer(
        ID3D12Device* device, ID3D12CommandQueue* queue);

} // namespace xrprof::detail
