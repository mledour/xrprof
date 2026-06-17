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
#include <locale>
#include <sstream>
#include <string>

#include "detail/frame_row.h"
#include "detail/spsc_ring.h"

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
    CHECK(rowStr(r) == "1234567,42,5000,99999,7000\n");
}

static void test_row_gpu_blank() {
    FrameRow r;
    r.display_time = 1;
    r.thread_id = 2;
    r.cpu_wall_ns = 3;
    r.cpu_cycles = 4;
    r.gpu_ns = -1;  // not measured this frame
    CHECK(rowStr(r) == "1,2,3,4,\n");
}

static void test_header() {
    std::ostringstream os;
    os.imbue(std::locale::classic());
    writeCsvHeader(os, "XR_APILAYER_X");
    const std::string h = os.str();
    CHECK(h.find("# layer=XR_APILAYER_X\n") != std::string::npos);
    CHECK(h.find("display_time,thread_id,cpu_wall_ns,cpu_cycles,gpu_ns\n") !=
          std::string::npos);
}

int main() {
    test_ring_fifo();
    test_ring_full();
    test_row_gpu_present();
    test_row_gpu_blank();
    test_header();

    if (g_failures == 0) {
        std::printf("xrprof tests: ALL PASS\n");
        return 0;
    }
    std::printf("xrprof tests: %d FAILURE(S)\n", g_failures);
    return 1;
}
