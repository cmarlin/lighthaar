# LightHaar

A small, simple wavelet video codec, meant to run at a useful speed on modest
CPUs. Portable C++17, no dependency, a C API.

Status: version 0.2, work in progress. The bitstream may still change.

## Design

- 8-bit YUV 4:2:0 (I420) pictures, any size from 1x1 to 16384x16384.
- Reversible integer CDF 5/3 wavelet (the JPEG 2000 lossless filter), up to 6
  levels, lifting with symmetric extension. Vertical pass processes whole rows
  for sequential memory access.
- Quantisation per sub-band with a dead zone; each band's step is scaled by
  the norm of its synthesis basis, so `quant` is a step in pixel units.
  `quant = 0` is lossless.
- Entropy coding with an adaptive binary range coder (LZMA style). Detail
  coefficients use contexts from their coded neighbours, the low band is
  predicted with the LOCO-I median predictor.
- Intra frames, and inter frames coding the difference with the previous
  decoded picture. Motion compensation (integer-pel, block based) is planned.
- Every packet carries its own header and is validated: corrupt or truncated
  input gives an error or a damaged picture, never an out-of-bounds access.

Packet layout: see the comment at the top of `lib/src/codec.cpp`.

## Build

```sh
cmake -S . -B build
cmake --build build
ctest --test-dir build        # or: cd build && ctest
```

Options: `-DLH_SANITIZE=ON` (AddressSanitizer + UBSan, for the tests),
`-DLH_BUILD_TESTS=OFF`.

## Use

```c
#include <lighthaar/lighthaar.h>

lh_encoder_config cfg;
lh_encoder_config_default(&cfg);
cfg.width = 1280; cfg.height = 720; cfg.quant = 8;
lh_encoder* enc;
lh_encoder_create(&cfg, &enc);
uint8_t* packet = malloc(lh_encoder_max_packet_size(enc));
size_t size; int key;
lh_encode(enc, &picture, 0, packet, lh_encoder_max_packet_size(enc), &size, &key);

lh_decoder* dec;
lh_decoder_create(&dec);
lh_picture out;
lh_decode(dec, packet, size, &out);
```

## Layout

- `lib/include/lighthaar/lighthaar.h` public API
- `lib/src/` codec, wavelet, quantisation and coefficient coding, range coder
- `tests/` unit and integration tests (CTest)
- `legacy/` the original 2012-2014 Video for Windows codec, kept for
  reference (GPL-derived parts, see `legacy/README.md`)

## Licence

MIT, see `LICENSE` (except `legacy/`).
