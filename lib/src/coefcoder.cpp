// LightHaar - MIT licence, see LICENSE.
#include "coefcoder.h"

#include "wavelet.h"

#include <algorithm>
#include <cstdlib>

namespace lh {

namespace {

// L2 norms of the CDF 5/3 synthesis basis functions, x256, measured by
// inverse-transforming an impulse placed in each band (see tests).
// Index = level - 1.
constexpr int kNormHLLH[6] = {266, 408, 747, 1460, 2904, 5800};
constexpr int kNormHH[6]   = {184, 236, 406, 779, 1541, 3075};
constexpr int kNormLL[6]   = {384, 704, 1376, 2736, 5464, 10918}; // after N levels

int step_for(int quant, int norm_q8)
{
    if (quant <= 0) return 16;
    const int step = (quant * 16 * 256 + norm_q8 / 2) / norm_q8;
    return std::max(16, step);
}

int16_t clamp16(int v)
{
    return int16_t(std::min(32767, std::max(-32767, v)));
}

// Context from the magnitude of already coded neighbours (left, top,
// top-left, top-right) inside the band.
template <typename Get>
int neighbour_ctx(Get get, int x, int y, int w)
{
    const int l = x > 0 ? std::abs(get(x - 1, y)) : 0;
    const int t = y > 0 ? std::abs(get(x, y - 1)) : 0;
    const int tl = (x > 0 && y > 0) ? std::abs(get(x - 1, y - 1)) : 0;
    const int tr = (y > 0 && x + 1 < w) ? std::abs(get(x + 1, y - 1)) : 0;
    const int m = 2 * l + 2 * t + tl + tr;
    return m == 0 ? 0 : m <= 3 ? 1 : m <= 8 ? 2 : 3;
}

// LOCO-I / JPEG-LS median edge detector.
int med_predict(int a, int b, int c)
{
    if (c >= std::max(a, b)) return std::min(a, b);
    if (c <= std::min(a, b)) return std::max(a, b);
    return a + b - c;
}

template <typename Get>
int ll_predict(Get get, int x, int y)
{
    if (x == 0 && y == 0) return 0;
    if (y == 0) return get(x - 1, y);
    if (x == 0) return get(x, y - 1);
    return med_predict(get(x - 1, y), get(x, y - 1), get(x - 1, y - 1));
}

int floor_log2(unsigned v)
{
    int k = 0;
    while (v >>= 1) ++k;
    return k;
}

} // namespace

std::vector<Band> make_bands(int width, int height, int levels, int quant)
{
    std::vector<Band> bands;
    int w, h;
    wavelet_level_size(width, height, levels, &w, &h);
    bands.push_back({0, 0, w, h, step_for(quant, levels > 0 ? kNormLL[levels - 1] : 256), 0, true});
    for (int l = levels; l >= 1; --l) {
        wavelet_level_size(width, height, l - 1, &w, &h);
        const int wl = (w + 1) / 2, hl = (h + 1) / 2;
        const Band detail[3] = {
            {wl, 0, w - wl, hl, step_for(quant, kNormHLLH[l - 1]), 1 + 3 * (l - 1) + 0, false},
            {0, hl, wl, h - hl, step_for(quant, kNormHLLH[l - 1]), 1 + 3 * (l - 1) + 1, false},
            {wl, hl, w - wl, h - hl, step_for(quant, kNormHH[l - 1]), 1 + 3 * (l - 1) + 2, false},
        };
        for (const Band& b : detail)
            if (b.w > 0 && b.h > 0) bands.push_back(b);
    }
    return bands;
}

void quantize(int16_t* plane, int stride, const std::vector<Band>& bands)
{
    for (const Band& b : bands) {
        if (b.step_q4 == 16) continue;
        for (int y = 0; y < b.h; ++y) {
            int16_t* row = plane + size_t(b.y0 + y) * stride + b.x0;
            for (int x = 0; x < b.w; ++x) {
                const int c = row[x];
                const int q = (std::abs(c) * 16) / b.step_q4; // dead zone by truncation
                row[x] = int16_t(c < 0 ? -q : q);
            }
        }
    }
}

void dequantize(int16_t* plane, int stride, const std::vector<Band>& bands)
{
    for (const Band& b : bands) {
        if (b.step_q4 == 16) continue;
        const int bias = (3 * b.step_q4) >> 3; // reconstruct at 3/8 of the interval
        for (int y = 0; y < b.h; ++y) {
            int16_t* row = plane + size_t(b.y0 + y) * stride + b.x0;
            for (int x = 0; x < b.w; ++x) {
                const int q = row[x];
                if (q == 0) continue;
                const int m = (std::abs(q) * b.step_q4 + bias + 8) >> 4;
                row[x] = clamp16(q < 0 ? -m : m);
            }
        }
    }
}

void CoefCoder::reset()
{
    for (auto& set : ctx_)
        for (Contexts& c : set) {
            c.band_nonzero = kProbInit;
            for (auto& p : c.nonzero) p = kProbInit;
            for (auto& p : c.gt1) p = kProbInit;
            for (auto& p : c.prefix) p = kProbInit;
        }
}

void CoefCoder::encode_value(RangeEncoder& rc, Contexts& c, int ctx, int v)
{
    rc.encode(c.nonzero[ctx], v != 0);
    if (v == 0) return;
    const int m = std::min(std::abs(v), 32767); // keeps the prefix below kPrefix - 1
    rc.encode_direct(v < 0, 1);
    rc.encode(c.gt1[ctx], m > 1);
    if (m == 1) return;
    // Exp-Golomb (order 0) of m - 1 >= 1, with an adaptive unary prefix.
    const unsigned n = unsigned(m - 1);
    const int k = floor_log2(n);
    for (int i = 0; i < k; ++i) rc.encode(c.prefix[i], 1);
    rc.encode(c.prefix[k], 0);
    rc.encode_direct(n - (1u << k), k);
}

int CoefCoder::decode_value(RangeDecoder& rc, Contexts& c, int ctx)
{
    if (!rc.decode(c.nonzero[ctx])) return 0;
    const bool negative = rc.decode_direct(1) != 0;
    int m = 1;
    if (rc.decode(c.gt1[ctx])) {
        int k = 0;
        while (k < kPrefix - 1 && rc.decode(c.prefix[k])) ++k;
        const unsigned n = (1u << k) | rc.decode_direct(k);
        m = int(std::min(n + 1u, 32767u));
    }
    return negative ? -m : m;
}

void CoefCoder::encode(RangeEncoder& rc, bool chroma, const int16_t* plane, int stride,
                       const std::vector<Band>& bands)
{
    for (const Band& b : bands) {
        Contexts& c = ctx_[chroma][b.cls];
        auto at = [&](int x, int y) -> int { return plane[size_t(b.y0 + y) * stride + b.x0 + x]; };
        if (b.ll) {
            residual_.assign(size_t(b.w) * b.h, 0);
            auto res = [&](int x, int y) -> int { return residual_[size_t(y) * b.w + x]; };
            for (int y = 0; y < b.h; ++y)
                for (int x = 0; x < b.w; ++x) {
                    const int r = at(x, y) - ll_predict(at, x, y);
                    encode_value(rc, c, neighbour_ctx(res, x, y, b.w), r);
                    residual_[size_t(y) * b.w + x] = clamp16(r);
                }
            continue;
        }
        bool nonzero = false;
        for (int y = 0; y < b.h && !nonzero; ++y)
            for (int x = 0; x < b.w; ++x)
                if (at(x, y) != 0) { nonzero = true; break; }
        rc.encode(c.band_nonzero, nonzero);
        if (!nonzero) continue;
        for (int y = 0; y < b.h; ++y)
            for (int x = 0; x < b.w; ++x)
                encode_value(rc, c, neighbour_ctx(at, x, y, b.w), at(x, y));
    }
}

void CoefCoder::decode(RangeDecoder& rc, bool chroma, int16_t* plane, int stride,
                       const std::vector<Band>& bands)
{
    for (const Band& b : bands) {
        Contexts& c = ctx_[chroma][b.cls];
        auto ref = [&](int x, int y) -> int16_t& { return plane[size_t(b.y0 + y) * stride + b.x0 + x]; };
        auto at = [&](int x, int y) -> int { return ref(x, y); };
        if (b.ll) {
            residual_.assign(size_t(b.w) * b.h, 0);
            auto res = [&](int x, int y) -> int { return residual_[size_t(y) * b.w + x]; };
            for (int y = 0; y < b.h; ++y)
                for (int x = 0; x < b.w; ++x) {
                    const int r = decode_value(rc, c, neighbour_ctx(res, x, y, b.w));
                    residual_[size_t(y) * b.w + x] = clamp16(r);
                    ref(x, y) = clamp16(ll_predict(at, x, y) + r);
                }
            continue;
        }
        if (!rc.decode(c.band_nonzero)) {
            for (int y = 0; y < b.h; ++y)
                for (int x = 0; x < b.w; ++x) ref(x, y) = 0;
            continue;
        }
        for (int y = 0; y < b.h; ++y)
            for (int x = 0; x < b.w; ++x)
                ref(x, y) = int16_t(decode_value(rc, c, neighbour_ctx(at, x, y, b.w)));
    }
}

} // namespace lh
