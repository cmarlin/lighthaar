// LightHaar - MIT licence, see LICENSE.
//
// Reversible integer CDF 5/3 wavelet (the JPEG 2000 lossless filter),
// lifting implementation with symmetric extension, any size >= 1.
//
// Layout after a forward transform of `levels` levels (Mallat): at each level
// the current low band [0,w)x[0,h) is split into
//   LL [0,wl)x[0,hl)   HL [wl,w)x[0,hl)   LH [0,wl)x[hl,h)   HH [wl,w)x[hl,h)
// with wl = (w+1)/2, hl = (h+1)/2. The next level works on LL.
#pragma once

#include <cstdint>
#include <vector>

namespace lh {

// Number of decomposition levels used for a plane of this size.
int wavelet_levels(int width, int height);

// Dimensions of the low band before decomposition level `level` (0-based):
// level 0 is the full plane.
void wavelet_level_size(int width, int height, int level, int* w, int* h);

class Wavelet53 {
public:
    // Scratch memory for a plane of at most width x height.
    void reserve(int width, int height);

    // In place, on a plane of int16 with the given stride (in elements).
    void forward(int16_t* data, int stride, int width, int height, int levels);
    void inverse(int16_t* data, int stride, int width, int height, int levels);

private:
    std::vector<int16_t> scratch_;
};

} // namespace lh
