// LightHaar - MIT licence, see LICENSE.
#include "wavelet.h"

#include <algorithm>
#include <cstring>

namespace lh {

namespace {

constexpr int kMaxLevels = 6;
constexpr int kMinBandSize = 16; // stop splitting below this size

// One forward lifting step on a 1D signal of n samples, stride 1.
// Result is interleaved (even = low, odd = high).
void lift_forward_1d(int16_t* x, int n)
{
    const int nh = n / 2, nl = (n + 1) / 2;
    for (int i = 0; i < nh; ++i) {                       // predict
        const int right = (2 * i + 2 < n) ? x[2 * i + 2] : x[2 * i];
        x[2 * i + 1] = int16_t(x[2 * i + 1] - ((x[2 * i] + right) >> 1));
    }
    for (int i = 0; i < nl; ++i) {                       // update
        const int dl = (i > 0) ? x[2 * i - 1] : x[1];
        const int dr = (2 * i + 1 < n) ? x[2 * i + 1] : x[2 * i - 1];
        x[2 * i] = int16_t(x[2 * i] + ((dl + dr + 2) >> 2));
    }
}

void lift_inverse_1d(int16_t* x, int n)
{
    const int nh = n / 2, nl = (n + 1) / 2;
    for (int i = 0; i < nl; ++i) {                       // undo update
        const int dl = (i > 0) ? x[2 * i - 1] : x[1];
        const int dr = (2 * i + 1 < n) ? x[2 * i + 1] : x[2 * i - 1];
        x[2 * i] = int16_t(x[2 * i] - ((dl + dr + 2) >> 2));
    }
    for (int i = 0; i < nh; ++i) {                       // undo predict
        const int right = (2 * i + 2 < n) ? x[2 * i + 2] : x[2 * i];
        x[2 * i + 1] = int16_t(x[2 * i + 1] + ((x[2 * i] + right) >> 1));
    }
}

// Same lifting, applied to whole rows at once (vertical pass). Working row by
// row keeps the memory accesses sequential, which matters on small CPUs.
template <typename RowFn>
void lift_forward_rows(RowFn row, int w, int h)
{
    const int nh = h / 2, nl = (h + 1) / 2;
    for (int i = 0; i < nh; ++i) {
        const int16_t* a = row(2 * i);
        const int16_t* b = row((2 * i + 2 < h) ? 2 * i + 2 : 2 * i);
        int16_t* o = row(2 * i + 1);
        for (int x = 0; x < w; ++x)
            o[x] = int16_t(o[x] - ((a[x] + b[x]) >> 1));
    }
    for (int i = 0; i < nl; ++i) {
        const int16_t* dl = row((i > 0) ? 2 * i - 1 : 1);
        const int16_t* dr = row((2 * i + 1 < h) ? 2 * i + 1 : 2 * i - 1);
        int16_t* e = row(2 * i);
        for (int x = 0; x < w; ++x)
            e[x] = int16_t(e[x] + ((dl[x] + dr[x] + 2) >> 2));
    }
}

template <typename RowFn>
void lift_inverse_rows(RowFn row, int w, int h)
{
    const int nh = h / 2, nl = (h + 1) / 2;
    for (int i = 0; i < nl; ++i) {
        const int16_t* dl = row((i > 0) ? 2 * i - 1 : 1);
        const int16_t* dr = row((2 * i + 1 < h) ? 2 * i + 1 : 2 * i - 1);
        int16_t* e = row(2 * i);
        for (int x = 0; x < w; ++x)
            e[x] = int16_t(e[x] - ((dl[x] + dr[x] + 2) >> 2));
    }
    for (int i = 0; i < nh; ++i) {
        const int16_t* a = row(2 * i);
        const int16_t* b = row((2 * i + 2 < h) ? 2 * i + 2 : 2 * i);
        int16_t* o = row(2 * i + 1);
        for (int x = 0; x < w; ++x)
            o[x] = int16_t(o[x] + ((a[x] + b[x]) >> 1));
    }
}

} // namespace

int wavelet_levels(int width, int height)
{
    int levels = 0;
    while (levels < kMaxLevels && width >= kMinBandSize && height >= kMinBandSize) {
        width = (width + 1) / 2;
        height = (height + 1) / 2;
        ++levels;
    }
    return levels;
}

void wavelet_level_size(int width, int height, int level, int* w, int* h)
{
    for (int l = 0; l < level; ++l) {
        width = (width + 1) / 2;
        height = (height + 1) / 2;
    }
    *w = width;
    *h = height;
}

void Wavelet53::reserve(int width, int height)
{
    scratch_.resize(size_t(width) * size_t(height));
}

void Wavelet53::forward(int16_t* data, int stride, int width, int height, int levels)
{
    reserve(width, height);
    int16_t* tmp = scratch_.data();
    int w = width, h = height;
    for (int l = 0; l < levels; ++l) {
        const int wl = (w + 1) / 2, hl = (h + 1) / 2;
        // Horizontal: lift each row, then de-interleave low | high.
        if (w >= 2) {
            for (int y = 0; y < h; ++y) {
                int16_t* r = data + size_t(y) * stride;
                lift_forward_1d(r, w);
                for (int i = 0; i < wl; ++i) tmp[i] = r[2 * i];
                for (int i = 0; i < w / 2; ++i) tmp[wl + i] = r[2 * i + 1];
                std::memcpy(r, tmp, size_t(w) * sizeof(int16_t));
            }
        }
        // Vertical: lift whole rows, then reorder rows low | high.
        if (h >= 2) {
            lift_forward_rows([&](int y) { return data + size_t(y) * stride; }, w, h);
            for (int y = 0; y < h; ++y) {
                const int dst = (y & 1) ? hl + y / 2 : y / 2;
                std::memcpy(tmp + size_t(dst) * w, data + size_t(y) * stride, size_t(w) * sizeof(int16_t));
            }
            for (int y = 0; y < h; ++y)
                std::memcpy(data + size_t(y) * stride, tmp + size_t(y) * w, size_t(w) * sizeof(int16_t));
        }
        w = wl;
        h = hl;
    }
}

void Wavelet53::inverse(int16_t* data, int stride, int width, int height, int levels)
{
    reserve(width, height);
    int16_t* tmp = scratch_.data();
    for (int l = levels - 1; l >= 0; --l) {
        int w, h;
        wavelet_level_size(width, height, l, &w, &h);
        const int wl = (w + 1) / 2, hl = (h + 1) / 2;
        if (h >= 2) {
            // Re-interleave rows into scratch, undo lifting there, copy back.
            for (int y = 0; y < h; ++y) {
                const int src = (y & 1) ? hl + y / 2 : y / 2;
                std::memcpy(tmp + size_t(y) * w, data + size_t(src) * stride, size_t(w) * sizeof(int16_t));
            }
            lift_inverse_rows([&](int y) { return tmp + size_t(y) * w; }, w, h);
            for (int y = 0; y < h; ++y)
                std::memcpy(data + size_t(y) * stride, tmp + size_t(y) * w, size_t(w) * sizeof(int16_t));
        }
        if (w >= 2) {
            for (int y = 0; y < h; ++y) {
                int16_t* r = data + size_t(y) * stride;
                for (int i = 0; i < wl; ++i) tmp[2 * i] = r[i];
                for (int i = 0; i < w / 2; ++i) tmp[2 * i + 1] = r[wl + i];
                lift_inverse_1d(tmp, w);
                std::memcpy(r, tmp, size_t(w) * sizeof(int16_t));
            }
        }
    }
}

} // namespace lh
