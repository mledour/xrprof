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
// Pure-logic tests: SpscRing semantics + CSV row/header formatting.
// No Win32, no D3D -> builds & runs on any platform (incl. CI on macOS/Linux),
// which is the point: the risky bookkeeping is verifiable without a headset.
// =============================================================================

#include <cstdint>
#include <cstdio>
#include <deque>
#include <locale>
#include <sstream>
#include <string>
#include <vector>

#include "detail/frame_row.h"
#include "detail/gpu_slot_ring.h"
#include "detail/pending.h"
#include "detail/spsc_ring.h"
#include "detail/stats.h"

using namespace xrprof::detail;

static int g_failures = 0;
#define CHECK(cond)                                                        \
    do {                                                                   \
        if (!(cond)) {                                                     \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);    \
            ++g_failures;                                                  \
        }                                                                  \
    } while (0)

static void test_ring_fifo() {
    SpscRing<int, 4> r;
    int out = 0;
    CHECK(!r.Pop(out));  // empty
    CHECK(r.Push(1));
    CHECK(r.Push(2));
    CHECK(r.Pop(out));
    CHECK(out == 1);
    CHECK(r.Pop(out));
    CHECK(out == 2);
    CHECK(!r.Pop(out));  // empty again
}

static void test_ring_full() {
    // N=4 holds N-1=3 (one slot reserved to disambiguate full from empty).
    SpscRing<int, 4> r;
    CHECK(r.Push(10));
    CHECK(r.Push(20));
    CHECK(r.Push(30));
    CHECK(!r.Push(40));  // full
    int out = 0;
    CHECK(r.Pop(out));
    CHECK(out == 10);
    CHECK(r.Push(40));   // room freed
}

static std::string rowStr(const FrameRow& r) {
    std::ostringstream os;
    os.imbue(std::locale::classic());
    writeCsvRow(os, r);
    return os.str();
}

static void test_row_gpu_present() {
    FrameRow r;
    r.display_time = 1234567;
    r.thread_id = 42;
    r.cpu_wall_ns = 5000;
    r.cpu_cycles = 99999;
    r.gpu_ns = 7000;
    r.frame_interval_ns = 8000;
    CHECK(rowStr(r) == "1234567,42,5000,99999,7000,8000\n");
}

static void test_row_gpu_blank() {
    FrameRow r;
    r.display_time = 1;
    r.thread_id = 2;
    r.cpu_wall_ns = 3;
    r.cpu_cycles = 4;
    r.gpu_ns = -1;  // not measured this frame
    CHECK(rowStr(r) == "1,2,3,4,,0\n");  // blank gpu column, frame_interval=0
}

static void test_header() {
    std::ostringstream os;
    os.imbue(std::locale::classic());
    writeCsvHeader(os, "XR_APILAYER_X");
    const std::string h = os.str();
    CHECK(h.find("# layer=XR_APILAYER_X\n") != std::string::npos);
    CHECK(h.find("display_time,thread_id,cpu_wall_ns,cpu_cycles,gpu_ns,"
                 "frame_interval_ns\n") != std::string::npos);
}

// ---- GpuSlotRing (in-flight GPU query slots) ------------------------------

static void test_gpu_ring_reserve_peek_consume() {
    GpuSlotRing<3> r;
    auto a = r.Reserve(0);  // open-span reserves with a placeholder key
    CHECK(!a.overwrote_pending);
    r.SetFrameIndex(a.slot_index, 100);  // endFrame stamps the real display_time
    std::size_t idx = 999;
    uint64_t dt = 0;
    CHECK(r.PeekOldest(idx, dt));
    CHECK(idx == a.slot_index);
    CHECK(dt == 100);
    r.ConsumeOldest();
    CHECK(!r.PeekOldest(idx, dt));  // empty
}

static void test_gpu_ring_overwrite_on_full() {
    GpuSlotRing<3> r;
    r.Reserve(1);
    r.Reserve(2);
    r.Reserve(3);                 // all 3 slots Pending
    auto ov = r.Reserve(4);       // overwrites the oldest (display_time 1)
    CHECK(ov.overwrote_pending);
    std::size_t idx = 0;
    uint64_t dt = 0;
    CHECK(r.PeekOldest(idx, dt));
    CHECK(dt == 2);               // oldest survivor is display_time 2
}

// ---- pending deque (hold row until its async GPU span resolves) -----------

static void test_pending_patch_and_drain() {
    std::deque<FrameRow> pend;
    FrameRow a;
    a.display_time = 10;
    a.gpu_ns = -1;
    FrameRow b;
    b.display_time = 20;
    b.gpu_ns = -1;
    pend.push_back(a);
    pend.push_back(b);
    std::vector<FrameRow> out;
    auto sink = [&](const FrameRow& r) { out.push_back(r); };
    patchAndDrainPending(pend, 10, 5000, sink);  // resolve display_time 10
    CHECK(out.size() == 1);
    CHECK(out[0].display_time == 10);
    CHECK(out[0].gpu_ns == 5000);     // patched
    CHECK(pend.size() == 1);          // display_time 20 stays pending
    CHECK(pend.front().display_time == 20);
}

static void test_pending_drains_stale_blank() {
    // Resolve display_time 20 while 10 (older) never resolved: 10 drains blank,
    // 20 patched.
    std::deque<FrameRow> pend;
    FrameRow a;
    a.display_time = 10;
    a.gpu_ns = -1;
    FrameRow b;
    b.display_time = 20;
    b.gpu_ns = -1;
    pend.push_back(a);
    pend.push_back(b);
    std::vector<FrameRow> out;
    auto sink = [&](const FrameRow& r) { out.push_back(r); };
    patchAndDrainPending(pend, 20, 7000, sink);
    CHECK(out.size() == 2);
    CHECK(out[0].display_time == 10);
    CHECK(out[0].gpu_ns == -1);       // stale -> blank
    CHECK(out[1].display_time == 20);
    CHECK(out[1].gpu_ns == 7000);     // patched
    CHECK(pend.empty());
}

static void test_pending_future_stops() {
    // A resolved key OLDER than the front means nothing to drain yet.
    std::deque<FrameRow> pend;
    FrameRow a;
    a.display_time = 10;
    pend.push_back(a);
    std::vector<FrameRow> out;
    auto sink = [&](const FrameRow& r) { out.push_back(r); };
    patchAndDrainPending(pend, 5, 1, sink);
    CHECK(out.empty());
    CHECK(pend.size() == 1);
}

static void test_flush_unresolved() {
    std::deque<FrameRow> pend;
    FrameRow a;
    a.display_time = 10;
    a.gpu_ns = -1;
    pend.push_back(a);
    std::vector<FrameRow> out;
    auto sink = [&](const FrameRow& r) { out.push_back(r); };
    flushPendingUnresolved(pend, sink);
    CHECK(out.size() == 1);
    CHECK(out[0].gpu_ns == -1);       // never resolved -> blank
    CHECK(pend.empty());
}

// ---- Stats footer ---------------------------------------------------------

static void test_stats_empty() {
    Stats st;
    std::ostringstream os;
    os.imbue(std::locale::classic());
    st.writeFooter(os);
    CHECK(os.str().empty());  // no rows -> no footer
}

static void test_stats_footer() {
    Stats st;
    FrameRow a;
    a.cpu_wall_ns = 1'000'000;          // 1 ms
    a.gpu_ns = 2'000'000;               // 2 ms
    a.frame_interval_ns = 10'000'000;   // 10 ms -> cpu 10%, gpu 20%
    FrameRow b;
    b.cpu_wall_ns = 3'000'000;          // 3 ms
    b.gpu_ns = -1;                      // no GPU this frame
    b.frame_interval_ns = 10'000'000;   // -> cpu 30%
    st.add(a);
    st.add(b);
    std::ostringstream os;
    os.imbue(std::locale::classic());
    st.writeFooter(os);
    const std::string f = os.str();
    CHECK(f.find("# frame_count=2\n") != std::string::npos);
    CHECK(f.find("# target_cpu_ms_mean=2.0000\n") != std::string::npos);   // (1+3)/2
    CHECK(f.find("# target_cpu_ms_min=1.0000\n") != std::string::npos);
    CHECK(f.find("# target_cpu_ms_max=3.0000\n") != std::string::npos);
    CHECK(f.find("# target_cpu_pct_mean=20.0000%\n") != std::string::npos); // (10+30)/2
    CHECK(f.find("# target_cpu_pct_max=30.0000%\n") != std::string::npos);
    CHECK(f.find("# gpu_frame_count=1\n") != std::string::npos);            // only a
    CHECK(f.find("# target_gpu_ms_mean=2.0000\n") != std::string::npos);
    CHECK(f.find("# target_gpu_pct_mean=20.0000%\n") != std::string::npos); // 2/10
}

static void test_stats_first_frame_excluded_from_pct() {
    Stats st;
    FrameRow a;
    a.cpu_wall_ns = 5'000'000;   // 5 ms
    a.frame_interval_ns = 0;     // unknown interval -> excluded from cpu_pct
    st.add(a);
    std::ostringstream os;
    os.imbue(std::locale::classic());
    st.writeFooter(os);
    const std::string f = os.str();
    CHECK(f.find("# frame_count=1\n") != std::string::npos);
    CHECK(f.find("# target_cpu_ms_mean=5.0000\n") != std::string::npos);
    CHECK(f.find("target_cpu_pct_mean") == std::string::npos);  // no valid interval
    CHECK(f.find("# gpu_frame_count=0\n") != std::string::npos);
}

static void test_footer_live_rewrite() {
    // Two batches: batch 2 seeks back over batch 1's footer, appends its row,
    // and rewrites the footer. Final content must be header + BOTH rows + exactly
    // ONE footer (counting both) -- no stale bytes from the overwritten footer.
    std::ostringstream os;
    os.imbue(std::locale::classic());
    writeCsvHeader(os, "L");
    std::streamoff footerPos = static_cast<std::streamoff>(os.tellp());
    Stats st;

    FrameRow a;
    a.display_time = 1;
    a.cpu_wall_ns = 1'000'000;
    a.frame_interval_ns = 10'000'000;
    appendRowsAndFooter(os, footerPos, std::vector<FrameRow>{a}, st);

    FrameRow b;
    b.display_time = 2;
    b.cpu_wall_ns = 3'000'000;
    b.frame_interval_ns = 10'000'000;
    appendRowsAndFooter(os, footerPos, std::vector<FrameRow>{b}, st);

    const std::string out = os.str();
    CHECK(out.find("1,0,1000000,0,,10000000\n") != std::string::npos);  // row a survives
    CHECK(out.find("2,0,3000000,0,,10000000\n") != std::string::npos);  // row b present
    CHECK(out.find("# frame_count=2\n") != std::string::npos);          // footer counts both
    const auto fc = out.find("# frame_count=");
    CHECK(fc != std::string::npos);
    CHECK(out.find("# frame_count=", fc + 1) == std::string::npos);     // exactly one footer
    CHECK(out.find("2,0,3000000,0,,10000000\n") < fc);                  // footer after the rows
}

int main() {
    test_ring_fifo();
    test_ring_full();
    test_row_gpu_present();
    test_row_gpu_blank();
    test_header();
    test_gpu_ring_reserve_peek_consume();
    test_gpu_ring_overwrite_on_full();
    test_pending_patch_and_drain();
    test_pending_drains_stale_blank();
    test_pending_future_stops();
    test_flush_unresolved();
    test_stats_empty();
    test_stats_footer();
    test_stats_first_frame_excluded_from_pct();
    test_footer_live_rewrite();

    if (g_failures == 0) {
        std::printf("xrprof tests: ALL PASS\n");
        return 0;
    }
    std::printf("xrprof tests: %d FAILURE(S)\n", g_failures);
    return 1;
}
