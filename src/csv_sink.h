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
// CsvSink — background CSV writer for FrameRow.
//
// Adapted from the Monitor's CsvSink (layer.cpp): the frame thread only does a
// lock-free SpscRing::Push (~20 ns, never blocks); a writer thread drains the
// ring to disk on a ~10 ms poll and wakes instantly on Stop. Portable C++
// (std::thread / std::ofstream) -- no Win32 -- so it builds anywhere.
//
//   - LAZY OPEN: the file is truncated + the header written on the FIRST row,
//     so a session that records nothing leaves any prior file untouched.
//   - classic locale: integer columns can't get thousands-separated by a host
//     that installed a grouping global locale.
//   - binary mode: '\n' stays LF on every platform (no MSVC CRLF translation).
// =============================================================================

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <locale>
#include <mutex>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

#include "detail/frame_row.h"
#include "detail/spsc_ring.h"
#include "detail/stats.h"

namespace xrprof::detail {

    class CsvSink {
      public:
        // ~45 s of 90 Hz frames in flight before overflow -- absorbs any disk
        // hiccup. Overflow drops the row and bumps m_dropped; never blocks.
        static constexpr std::size_t kRingSize = 4096;

        ~CsvSink() { Stop(); }

        // Idempotent-ish: a second Start while running is ignored. `path` and
        // `layerName` are captured for the lazy open in Run().
        void Start(std::filesystem::path path, std::string layerName) {
            bool expected = false;
            if (!m_running.compare_exchange_strong(expected, true)) {
                return;
            }
            m_path = std::move(path);
            m_layerName = std::move(layerName);
            m_dropped.store(0, std::memory_order_relaxed);
            try {
                m_thread = std::thread([this] { Run(); });
            } catch (...) {
                m_running.store(false, std::memory_order_release);
                throw;
            }
        }

        // noexcept: a joinable thread left at process teardown would otherwise
        // std::terminate. Wakes the writer via the cv (no full poll-tick wait).
        void Stop() noexcept {
            bool expected = true;
            if (!m_running.compare_exchange_strong(expected, false)) {
                return;
            }
            {
                std::lock_guard<std::mutex> lock(m_wakeMutex);
            }
            m_wakeCv.notify_all();
            if (m_thread.joinable()) {
                try {
                    m_thread.join();
                } catch (...) {
                    // Last resort: don't let a join failure crash teardown.
                    try { m_thread.detach(); } catch (...) {}
                }
            }
        }

        // Frame-thread hot path: a single lock-free push. No mutex, no alloc.
        void Append(const FrameRow& row) {
            if (!m_ring.Push(row)) {
                m_dropped.fetch_add(1, std::memory_order_relaxed);
            }
        }

        uint64_t Dropped() const {
            return m_dropped.load(std::memory_order_acquire);
        }

      private:
        void Run() {
            std::ofstream stream;
            bool openFailed = false;
            std::streamoff footerPos = 0;  // byte offset where the footer begins
            const auto ensureOpen = [&]() -> bool {
                if (stream.is_open()) return true;
                if (openFailed) return false;
                std::error_code ec;
                std::filesystem::create_directories(m_path.parent_path(), ec);
                stream.open(m_path, std::ios::out | std::ios::trunc | std::ios::binary);
                if (!stream) {
                    openFailed = true;
                    return false;
                }
                stream.imbue(std::locale::classic());
                writeCsvHeader(stream, m_layerName);
                footerPos = static_cast<std::streamoff>(stream.tellp());
                return true;
            };
            // Drain the ring into a batch, then rewrite the footer at EOF.
            // Keeping the footer LIVE on disk (not only at Stop) means a hard
            // process kill -- Ctrl+C / window close -> ExitProcess, no static
            // dtors, no Stop -- still leaves a current footer in the file.
            // appendRowsAndFooter seeks back over the old footer; EOF only grows,
            // so no truncation is ever needed.
            std::vector<FrameRow> batch;
            const auto drainBatch = [&]() {
                batch.clear();
                FrameRow row{};
                while (m_ring.Pop(row)) {
                    batch.push_back(row);
                }
                if (batch.empty() || !ensureOpen()) {
                    return;
                }
                appendRowsAndFooter(stream, footerPos, batch, m_stats);
                stream.flush();
            };

            while (true) {
                drainBatch();

                if (!m_running.load(std::memory_order_acquire)) {
                    drainBatch();  // final (producer may have pushed at the flip)
                    const uint64_t drops = Dropped();
                    if (drops > 0 && stream.is_open()) {
                        // One-time at clean Stop, after the (live) footer.
                        stream << "# session_end dropped_queue_full=" << drops << "\n";
                        stream.flush();
                    }
                    return;
                }

                std::unique_lock<std::mutex> lock(m_wakeMutex);
                m_wakeCv.wait_for(lock, std::chrono::milliseconds(10), [this] {
                    return !m_running.load(std::memory_order_acquire);
                });
            }
        }

        std::atomic<bool> m_running{false};
        std::atomic<uint64_t> m_dropped{0};
        std::thread m_thread;
        std::mutex m_wakeMutex;
        std::condition_variable m_wakeCv;
        std::filesystem::path m_path;
        std::string m_layerName;
        SpscRing<FrameRow, kRingSize> m_ring;
        Stats m_stats;  // writer-thread only; folded per row, emitted at Stop
    };

} // namespace xrprof::detail
