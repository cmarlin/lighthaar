# LightHaar

A small, simple wavelet video codec, meant to run at a useful speed on modest
CPUs. Portable C++17, no dependency, a C API.

Status: version 0.2, work in progress. The bitstream may still change.

## Design

- 8-bit YUV 4:2:0 (I420) pictures, any size from 1x1 to 16384x16384.
- Each plane is split into independent tiles (64x64 by default, configurable
  with `tile_shift` in the encoder config): one wavelet transform, one
  quantisation and one range coder stream per tile, so a tile is a complete
  unit that decodes alone. `tile_shift = 0` codes the full frame as a single
  tile.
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
`-DLH_BUILD_TESTS=OFF`, `-DLH_BUILD_TOOLS=OFF` (do not build the `lighthaar`
command line tool).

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
lh_decoder_set_max_size(dec, 1280, 720);   /* optional: refuse larger pictures */
lh_picture out;
lh_decode(dec, packet, size, &out);
```

`lh_max_packet_size(width, height)` gives the upper bound of a packet for
any picture of that size. A decoder refuses a packet whose picture is larger
than its limit (`LH_ERR_TOO_LARGE`, `16384x16384` by default) before
allocating anything, which lets a reader bound the memory a corrupt or
hostile file can ask for.

## Command line tool

`lighthaar` converts Y4M (YUV4MPEG2, 4:2:0 8-bit) streams to and from IVF
files. No dependency beyond the C++ standard library.

```sh
lighthaar encode [-q QUANT] [-g INTRA_PERIOD] [-t TILE_SHIFT] [--psnr] [--ssim] IN.y4m OUT.ivf
lighthaar decode IN.ivf OUT.y4m
lighthaar info IN.ivf
```

- `-q QUANT`: quantiser step, 0 (lossless) to 255, default 8, as in the
  library. `-q 0` is exact: `encode -q 0` then `decode` gives back the input
  frames byte for byte.
- `-g INTRA_PERIOD`: one key frame every N frames, default 12.
- `-t TILE_SHIFT`: log2 of the tile size, 4..8 (6 = 64x64 tiles), 0 = full
  frame, default 6.
- `--psnr`: also prints the mean PSNR of the Y, U and V planes of the
  encoded pictures.
- `--ssim`: also prints the mean SSIM of the luma plane, over sliding 8x8
  windows.
- `-q`, `-g`, `-t`, `--psnr` and `--ssim` are only accepted by `encode`: with
  `decode` or `info` they are a usage error (exit code 2).
- A file name `-` reads stdin or writes stdout, so the tool fits in a pipe,
  for instance `ffmpeg -i in.mp4 -pix_fmt yuv420p -f yuv4mpegpipe - |
  lighthaar encode -q 8 - out.ivf`.

`encode` always ends with a line on stderr giving the number of frames, the
total size in bytes, the average number of bits per luma pixel and the
encoding speed in frames per second (Y4M reading and IVF writing included).
`info` prints the picture size, the frame rate, the frame and key frame
counts, the total file size and the average rate in bits per pixel and
kbit/s. Statistics always go to stderr, so that stdout only carries a stream.
Errors go to stderr too, with a non-zero exit code.

The reader accepts the 4:2:0 8-bit chroma tags `C420jpeg` (the default when
`C` is absent), `C420`, `C420paldv` and `C420mpeg2`, and rejects anything else
(such as `C444` or `C420p10`) with a message. Unknown header tags and FRAME
parameters are ignored. When decoding, the Y4M header is rebuilt from the
IVF header: width, height and frame rate are kept, the chroma tag is
`C420jpeg`. IVF has no field for the aspect ratio or the interlacing, so the
`A` and `I` tags of the input do not survive a round trip.

The IVF files use the FourCC `LGTH`. The frame count in the header is
written at the end of the encoding, so it stays 0 when the output is a pipe
(decoding does not need it). When decoding, every packet must announce
exactly the picture size of the IVF header, and the decoder never allocates
more than that: a forged or corrupt frame is refused with
`frame N: picture size WxH differs from the IVF header`.

## GStreamer plugin

Built when the GStreamer development files are found (`gstreamer-1.0`,
`gstreamer-base-1.0`, `gstreamer-video-1.0`; option `-DLH_BUILD_GSTREAMER`).
It provides `lighthaarenc`: `video/x-raw,format=I420` to `video/x-lighthaar`,
one packet per frame, key frames flagged (no `DELTA_UNIT`).

- `quant` (0..255, default 8, 0 = lossless) and `intra-period` (default 12).
  A change takes effect at the next format change or forced key frame.
- Upstream force-key-unit events and flushes (seeks) start a new key frame.
- Input rows may be longer than the picture (`GstVideoMeta`).

And `lighthaardec`, back to `video/x-raw,format=I420`:

- the input caps give the largest packet accepted (checked before any
  allocation); a packet of another size is a fatal error;
- inter packets without a reference (stream joined mid-group, after a seek)
  are dropped until the next key frame;
- a damaged packet is dropped and counted against `max-errors`.

Watch a stream go through the codec:

```sh
GST_PLUGIN_PATH=build gst-launch-1.0 videotestsrc pattern=ball ! \
  video/x-raw,format=I420,width=640,height=480 ! \
  lighthaarenc quant=16 ! lighthaardec ! videoconvert ! autovideosink
```

The plugin tests (`test_gst_enc`, `test_gst_dec`, need `gstreamer-check-1.0`)
load only the plugin from the build tree, with their own registry.

## Layout

- `lib/include/lighthaar/lighthaar.h` public API
- `lib/src/` codec, wavelet, quantisation and coefficient coding, range coder
- `gst/` the GStreamer plugin
- `tools/` the `lighthaar` command line tool: Y4M and IVF stream readers and
  writers
- `tests/` unit and integration tests (CTest)
- `legacy/` the original 2012-2014 Video for Windows codec, kept for
  reference (GPL-derived parts, see `legacy/README.md`)

## Licence

MIT, see `LICENSE` (except `legacy/`).
