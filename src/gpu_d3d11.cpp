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
// gpu_d3d11.cpp — D3D11 inline GPU span timer (Win32 / D3D, validated by CI).
//
// Per ring slot: one TIMESTAMP_DISJOINT bracket + two TIMESTAMP queries (open,
// close). openSpan issues Begin(disjoint)/End(open); closeSpan issues
// End(close)/End(disjoint) -- all on the device's immediate context, inline in
// the layer's command stream. PollResolved reads the pair back (oldest-first,
// FIFO) once the GPU has caught up and emits a duration. Ring bookkeeping lives
// in the unit-tested detail::GpuSlotRing.
// =============================================================================

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <Windows.h>
#include <d3d11.h>
#include <wrl/client.h>

#include <array>
#include <cstdint>
#include <vector>

#include "gpu_d3d11.h"

#include "detail/gpu_slot_ring.h"
#include "detail/inline_gpu_timer.h"

namespace xrprof::detail {
    namespace {

        using Microsoft::WRL::ComPtr;

        // 4 slots -> ~44 ms in flight at 90 Hz, well above the 1-3 frame GPU->CPU
        // readback latency. Same constant the Monitor uses.
        constexpr std::size_t kGpuRingSize = 4;

        class GpuTimerD3D11 final : public IInlineGpuTimer {
          public:
            bool init(ID3D11Device* device) {
                if (!device) {
                    return false;
                }
                m_device = device;
                m_device->GetImmediateContext(m_context.ReleaseAndGetAddressOf());
                if (!m_context) {
                    m_device.Reset();
                    return false;
                }
                const D3D11_QUERY_DESC disjointDesc{D3D11_QUERY_TIMESTAMP_DISJOINT, 0};
                const D3D11_QUERY_DESC tsDesc{D3D11_QUERY_TIMESTAMP, 0};
                for (auto& slot : m_slots) {
                    if (FAILED(m_device->CreateQuery(&disjointDesc,
                                                     slot.disjoint.GetAddressOf())) ||
                        FAILED(m_device->CreateQuery(&tsDesc, slot.open.GetAddressOf())) ||
                        FAILED(m_device->CreateQuery(&tsDesc, slot.close.GetAddressOf()))) {
                        return false;  // ComPtr RAII releases the partial set
                    }
                }
                m_ring.Reset();
                return true;
            }

            // Open the span: reserve a slot (with a placeholder key -- the real
            // display_time arrives at commitFrame) and mark the OPEN timestamp.
            void openSpanD3D11(ID3D11DeviceContext* /*ctx*/) override {
                const auto reserved = m_ring.Reserve(0);
                m_curSlot = reserved.slot_index;
                m_haveSpan = true;
                auto& slot = m_slots[m_curSlot];
                m_context->Begin(slot.disjoint.Get());
                m_context->End(slot.open.Get());
            }

            void closeSpan() override {
                if (!m_haveSpan) {
                    return;
                }
                auto& slot = m_slots[m_curSlot];
                m_context->End(slot.close.Get());
                m_context->End(slot.disjoint.Get());
            }

            void commitFrame(uint64_t display_time) override {
                if (!m_haveSpan) {
                    return;
                }
                m_ring.SetFrameIndex(m_curSlot, display_time);
                m_haveSpan = false;
            }

            void pollResolved(std::vector<ResolvedGpuSpan>& out) override {
                // Oldest-first. GPU timestamps complete in command-stream (FIFO)
                // order, so a not-ready oldest slot means nothing behind it is
                // ready either -- stop and retry next poll, preserving order.
                while (true) {
                    std::size_t slot_index = 0;
                    uint64_t display_time = 0;
                    if (!m_ring.PeekOldest(slot_index, display_time)) {
                        break;
                    }
                    auto& slot = m_slots[slot_index];
                    D3D11_QUERY_DATA_TIMESTAMP_DISJOINT dj{};
                    if (m_context->GetData(slot.disjoint.Get(), &dj, sizeof(dj),
                                           D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK) {
                        break;  // not ready yet
                    }
                    UINT64 tOpen = 0;
                    UINT64 tClose = 0;
                    const HRESULT hO = m_context->GetData(
                        slot.open.Get(), &tOpen, sizeof(tOpen),
                        D3D11_ASYNC_GETDATA_DONOTFLUSH);
                    const HRESULT hC = m_context->GetData(
                        slot.close.Get(), &tClose, sizeof(tClose),
                        D3D11_ASYNC_GETDATA_DONOTFLUSH);
                    if (hO != S_OK || hC != S_OK) {
                        // Disjoint ready but a timestamp wasn't -- not expected
                        // from a conformant driver. Drop rather than stall.
                        m_ring.ConsumeOldest();
                        continue;
                    }
                    const bool valid =
                        !dj.Disjoint && dj.Frequency != 0 && tClose >= tOpen;
                    int64_t gpu_ns = 0;
                    if (valid) {
                        // Split so (delta * 1e9) never overflows uint64.
                        const uint64_t delta = tClose - tOpen;
                        const uint64_t whole = delta / dj.Frequency;
                        const uint64_t rem = delta % dj.Frequency;
                        gpu_ns = static_cast<int64_t>(
                            whole * 1'000'000'000ULL +
                            (rem * 1'000'000'000ULL) / dj.Frequency);
                    }
                    out.push_back(ResolvedGpuSpan{display_time, gpu_ns, valid});
                    m_ring.ConsumeOldest();
                }
            }

            void reset() override {
                // Abandon in-flight slots. Re-Begin on a never-read query is
                // well-defined in D3D11 (starts a new query; stale result
                // discarded), so this is pure CPU bookkeeping.
                m_ring.Reset();
                m_haveSpan = false;
            }

          private:
            struct Slot {
                ComPtr<ID3D11Query> disjoint;
                ComPtr<ID3D11Query> open;
                ComPtr<ID3D11Query> close;
            };
            ComPtr<ID3D11Device> m_device;
            ComPtr<ID3D11DeviceContext> m_context;
            std::array<Slot, kGpuRingSize> m_slots;
            GpuSlotRing<kGpuRingSize> m_ring;
            std::size_t m_curSlot = 0;
            bool m_haveSpan = false;
        };

    } // namespace

    std::unique_ptr<IInlineGpuTimer> MakeD3D11InlineGpuTimer(ID3D11Device* device) {
        auto timer = std::make_unique<GpuTimerD3D11>();
        if (!timer->init(device)) {
            return nullptr;
        }
        return timer;
    }

} // namespace xrprof::detail
