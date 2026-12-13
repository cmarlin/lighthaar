// LightHaar - MIT licence, see LICENSE.
#include "check.h"
#include "wavelet.h"

#include <algorithm>
#include <cmath>
#include <vector>

using namespace lh;

// Forward + inverse must give back the input bit for bit, for every size
// (odd ones included) and every number of levels.
static void test_exact_round_trip()
{
    Rng rng(1);
    Wavelet53 wv;
    for (int h = 1; h <= 40; ++h)
        for (int w = 1; w <= 40; ++w)
            for (int levels = 0; levels <= 4; ++levels) {
                const int stride = w + 3; // stride larger than width
                std::vector<int16_t> a(size_t(stride) * h, 777), b;
                for (int y = 0; y < h; ++y)
                    for (int x = 0; x < w; ++x) a[size_t(y) * stride + x] = int16_t(rng.range(-255, 255));
                b = a;
                wv.forward(b.data(), stride, w, h, levels);
                wv.inverse(b.data(), stride, w, h, levels);
                CHECK_MSG(a == b, "%dx%d, %d levels", w, h, levels);
            }
}

// For 8-bit residuals (the widest input: inter frames), coefficients must
// stay far from the int16 limits.
static void test_range()
{
    Rng rng(2);
    Wavelet53 wv;
    const int w = 256, h = 256, levels = wavelet_levels(w, h);
    std::vector<int16_t> a(size_t(w) * h);
    // Worst cases: random extremes, and a checkerboard of +-255.
    for (int pass = 0; pass < 2; ++pass) {
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < w; ++x)
                a[size_t(y) * w + x] = int16_t(pass ? (((x ^ y) & 1) ? 255 : -255) : (rng.next() & 1 ? 255 : -255));
        wv.forward(a.data(), w, w, h, levels);
        int peak = 0;
        for (int16_t v : a) peak = std::max(peak, std::abs(int(v)));
        CHECK_MSG(peak < 8192, "peak %d", peak);
    }
}

// A constant plane has all its energy in the LL band.
static void test_constant()
{
    Wavelet53 wv;
    const int w = 37, h = 23, levels = 2;
    std::vector<int16_t> a(size_t(w) * h, 42);
    wv.forward(a.data(), w, w, h, levels);
    int lw, lh_;
    wavelet_level_size(w, h, levels, &lw, &lh_);
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
            const bool in_ll = x < lw && y < lh_;
            CHECK(a[size_t(y) * w + x] == (in_ll ? 42 : 0));
        }
}

static void test_levels()
{
    CHECK(wavelet_levels(1, 1) == 0);
    CHECK(wavelet_levels(15, 1000) == 0);
    CHECK(wavelet_levels(16, 16) == 1);
    CHECK(wavelet_levels(1920, 1080) == 6);
    CHECK(wavelet_levels(176, 144) == 4);
}

int main()
{
    test_exact_round_trip();
    test_range();
    test_constant();
    test_levels();
    return test_result("test_wavelet");
}
