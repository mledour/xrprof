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
// gpu_d3d12.cpp — D3D12 inline GPU span timer (Win32 / D3D, validated by CI).
//
// Per ring slot, TWO timestamp queries (open, close) in a shared query heap.
// openSpan/closeSpan inject EndQuery + ResolveQueryData into the LAYER'S command
// list (no command list of our own -> no sandwich floor). commitFrame signals a
// fence on the app's queue AFTER the layer submitted that list; pollResolved
// reads the readback buffer for a slot once the fence has passed its value.
//
// CONTRACT: the layer must submit (ExecuteCommandLists) the command list that
// carried the GpuScope BEFORE calling Probe::endFrame (which drives commitFrame)
// -- otherwise the fence would be signalled before the resolve executes. This
// holds for the normal flow (render+submit inside the frame, then endFrame).
//
// Slot reuse on a full ring is safe without the Monitor's skip-on-busy dance:
// we own no command allocator to Reset, and on a single FIFO queue the previous
// frame's ResolveQueryData executes before a later frame's EndQuery overwrites
// the same heap index. The overwritten frame is simply dropped (its row drains
// blank).
// =============================================================================

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <Windows.h>
#include <d3d12.h>
#include <wrl/client.h>

#include <array>
#include <cstdint>
#include <vector>

#include "gpu_d3d12.h"

#include "detail/gpu_slot_ring.h"
#include "detail/inline_gpu_timer.h"

namespace xrprof::detail {
    namespace {

        using Microsoft::WRL::ComPtr;

        constexpr std::size_t kGpuRingSize = 4;
        constexpr std::size_t kTimestampsPerSpan = 2;  // open + close
        constexpr std::size_t kQueryCount = kGpuRingSize * kTimestampsPerSpan;

        class GpuTimerD3D12 final : public IInlineGpuTimer {
          public:
            ~GpuTimerD3D12() override {
                // Drain in-flight GPU work before releasing the query heap /
                // readback the layer's submitted command lists still reference
                // (D3D12 debug layer is strict about object lifetime). Bounded
                // wait -- this runs on the frame thread at session teardown.
                if (m_queue && m_fence && m_fenceValue > 0) {
                    const UINT64 v = ++m_fenceValue;
                    if (SUCCEEDED(m_queue->Signal(m_fence.Get(), v)) &&
                        m_fence->GetCompletedValue() < v && m_event) {
                        if (SUCCEEDED(m_fence->SetEventOnCompletion(v, m_event))) {
                            WaitForSingleObject(m_event, 200);
                        }
                    }
                }
                if (m_readback && m_mapped) {
                    m_readback->Unmap(0, nullptr);
                    m_mapped = nullptr;
                }
                if (m_event) {
                    CloseHandle(m_event);
                    m_event = nullptr;
                }
            }

            bool init(ID3D12Device* device, ID3D12CommandQueue* queue) {
                if (!device || !queue) {
                    return false;
                }
                const D3D12_COMMAND_QUEUE_DESC queueDesc = queue->GetDesc();
                if (queueDesc.Type != D3D12_COMMAND_LIST_TYPE_DIRECT) {
                    return false;  // OpenXR's render queue is DIRECT
                }
                const UINT nodeMask = queueDesc.NodeMask;
                m_device = device;
                m_queue = queue;
                if (FAILED(m_queue->GetTimestampFrequency(&m_frequency)) ||
                    m_frequency == 0) {
                    return false;
                }

                D3D12_QUERY_HEAP_DESC qhDesc{};
                qhDesc.Type = D3D12_QUERY_HEAP_TYPE_TIMESTAMP;
                qhDesc.Count = static_cast<UINT>(kQueryCount);
                qhDesc.NodeMask = nodeMask;
                if (FAILED(m_device->CreateQueryHeap(
                        &qhDesc, IID_PPV_ARGS(m_queryHeap.GetAddressOf())))) {
                    return false;
                }

                // READBACK buffer: kQueryCount * UINT64. Its implicit initial
                // state COPY_DEST is exactly what ResolveQueryData needs.
                D3D12_HEAP_PROPERTIES heapProps{};
                heapProps.Type = D3D12_HEAP_TYPE_READBACK;
                heapProps.CreationNodeMask = nodeMask;
                heapProps.VisibleNodeMask = nodeMask;
                D3D12_RESOURCE_DESC bufDesc{};
                bufDesc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
                bufDesc.Width = sizeof(UINT64) * kQueryCount;
                bufDesc.Height = 1;
                bufDesc.DepthOrArraySize = 1;
                bufDesc.MipLevels = 1;
                bufDesc.Format = DXGI_FORMAT_UNKNOWN;
                bufDesc.SampleDesc.Count = 1;
                bufDesc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
                if (FAILED(m_device->CreateCommittedResource(
                        &heapProps, D3D12_HEAP_FLAG_NONE, &bufDesc,
                        D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                        IID_PPV_ARGS(m_readback.GetAddressOf())))) {
                    return false;
                }
                const D3D12_RANGE readRange{0, sizeof(UINT64) * kQueryCount};
                void* mapped = nullptr;
                if (FAILED(m_readback->Map(0, &readRange, &mapped)) || !mapped) {
                    return false;
                }
                m_mapped = static_cast<const UINT64*>(mapped);

                if (FAILED(m_device->CreateFence(
                        0, D3D12_FENCE_FLAG_NONE,
                        IID_PPV_ARGS(m_fence.GetAddressOf())))) {
                    return false;
                }
                m_event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
                if (!m_event) {
                    return false;
                }

                for (auto& f : m_slotFence) {
                    f = 0;
                }
                m_ring.Reset();
                m_fenceValue = 0;
                return true;
            }

            void openSpanD3D12(ID3D12GraphicsCommandList* list) override {
                if (!list) {
                    return;
                }
                const auto reserved = m_ring.Reserve(0);  // key stamped at commit
                m_curSlot = reserved.slot_index;
                m_curList = list;
                m_haveSpan = true;
                list->EndQuery(m_queryHeap.Get(), D3D12_QUERY_TYPE_TIMESTAMP,
                               static_cast<UINT>(m_curSlot * kTimestampsPerSpan));
            }

            void closeSpan() override {
                if (!m_haveSpan || !m_curList) {
                    return;
                }
                const UINT base =
                    static_cast<UINT>(m_curSlot * kTimestampsPerSpan);
                m_curList->EndQuery(m_queryHeap.Get(),
                                    D3D12_QUERY_TYPE_TIMESTAMP, base + 1);
                m_curList->ResolveQueryData(
                    m_queryHeap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, base,
                    static_cast<UINT>(kTimestampsPerSpan), m_readback.Get(),
                    static_cast<UINT64>(base) * sizeof(UINT64));
            }

            void commitFrame(uint64_t display_time) override {
                if (!m_haveSpan) {
                    return;
                }
                m_ring.SetFrameIndex(m_curSlot, display_time);
                // Signal AFTER the layer submitted the list carrying our
                // EndQuery+Resolve (the endFrame contract), so this fence value
                // marks "that slot's readback is ready once reached".
                const UINT64 v = ++m_fenceValue;
                m_queue->Signal(m_fence.Get(), v);
                m_slotFence[m_curSlot] = v;
                m_haveSpan = false;
                m_curList = nullptr;
            }

            void pollResolved(std::vector<ResolvedGpuSpan>& out) override {
                const UINT64 completed = m_fence->GetCompletedValue();
                while (true) {
                    std::size_t slot = 0;
                    uint64_t display_time = 0;
                    if (!m_ring.PeekOldest(slot, display_time)) {
                        break;
                    }
                    const UINT64 want = m_slotFence[slot];
                    if (want == 0 || completed < want) {
                        break;  // oldest not resolved yet -> FIFO, stop
                    }
                    const UINT64 tOpen = m_mapped[slot * kTimestampsPerSpan + 0];
                    const UINT64 tClose = m_mapped[slot * kTimestampsPerSpan + 1];
                    const bool valid = (m_frequency != 0) && (tClose >= tOpen);
                    int64_t gpu_ns = 0;
                    if (valid) {
                        const uint64_t delta = tClose - tOpen;
                        const uint64_t whole = delta / m_frequency;
                        const uint64_t rem = delta % m_frequency;
                        gpu_ns = static_cast<int64_t>(
                            whole * 1'000'000'000ULL +
                            (rem * 1'000'000'000ULL) / m_frequency);
                    }
                    out.push_back(ResolvedGpuSpan{display_time, gpu_ns, valid});
                    m_ring.ConsumeOldest();
                }
            }

            void reset() override {
                m_ring.Reset();
                for (auto& f : m_slotFence) {
                    f = 0;
                }
                m_haveSpan = false;
                m_curList = nullptr;
            }

          private:
            ComPtr<ID3D12Device> m_device;
            ComPtr<ID3D12CommandQueue> m_queue;
            ComPtr<ID3D12QueryHeap> m_queryHeap;
            ComPtr<ID3D12Resource> m_readback;
            ComPtr<ID3D12Fence> m_fence;
            HANDLE m_event = nullptr;
            const UINT64* m_mapped = nullptr;  // persistent map of m_readback
            UINT64 m_frequency = 0;
            UINT64 m_fenceValue = 0;
            GpuSlotRing<kGpuRingSize> m_ring;
            std::array<UINT64, kGpuRingSize> m_slotFence{};
            std::size_t m_curSlot = 0;
            ID3D12GraphicsCommandList* m_curList = nullptr;  // caller's list, not owned
            bool m_haveSpan = false;
        };

    } // namespace

    std::unique_ptr<IInlineGpuTimer> MakeD3D12InlineGpuTimer(
        ID3D12Device* device, ID3D12CommandQueue* queue) {
        auto timer = std::make_unique<GpuTimerD3D12>();
        if (!timer->init(device, queue)) {
            return nullptr;
        }
        return timer;
    }

} // namespace xrprof::detail
