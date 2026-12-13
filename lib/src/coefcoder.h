// LightHaar - MIT licence, see LICENSE.
//
// Sub-band quantisation and entropy coding of wavelet coefficients.
#pragma once

#include "rangecoder.h"

#include <cstdint>
#include <vector>

namespace lh {

struct Band {
    int x0, y0, w, h;
    int step_q4;   // quantisation step, 4 fractional bits (16 = 1.0 = lossless)
    int cls;       // context class: 0 = LL, then 3 per level (HL, LH, HH)
    bool ll;
};

constexpr int kMaxClasses = 1 + 3 * 6;

// Bands of a plane, coarse to fine. `quant` is the base step in pixel units
// (0 = lossless). Each band's step is scaled by the inverse of the L2 norm of
// its synthesis basis, which spreads the error evenly in the pixel domain.
std::vector<Band> make_bands(int width, int height, int levels, int quant);

// In place, on the coefficient plane.
void quantize(int16_t* plane, int stride, const std::vector<Band>& bands);
void dequantize(int16_t* plane, int stride, const std::vector<Band>& bands);

class CoefCoder {
public:
    CoefCoder() { reset(); }
    void reset();

    // `chroma` selects a separate set of adaptive contexts.
    void encode(RangeEncoder& rc, bool chroma, const int16_t* plane, int stride,
                const std::vector<Band>& bands);
    void decode(RangeDecoder& rc, bool chroma, int16_t* plane, int stride,
                const std::vector<Band>& bands);

private:
    static constexpr int kCtx = 4;
    static constexpr int kPrefix = 16;
    struct Contexts {
        uint16_t band_nonzero;
        uint16_t nonzero[kCtx];
        uint16_t gt1[kCtx];
        uint16_t prefix[kPrefix];
    };

    void encode_value(RangeEncoder& rc, Contexts& c, int ctx, int v);
    int decode_value(RangeDecoder& rc, Contexts& c, int ctx);

    Contexts ctx_[2][kMaxClasses];
    std::vector<int16_t> residual_; // LL prediction residuals, for contexts
};

} // namespace lh
