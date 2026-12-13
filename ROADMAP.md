# Roadmap

Goal: a basic video codec, simple and clean, with decent quality and a speed
that suits a small platform. Integer arithmetic, sequential memory access, no
heavy search.

## Done

- **Portable core** (0.2): reversible CDF 5/3 wavelet, per-band dead-zone
  quantisation, adaptive range coder, intra and frame-difference inter frames,
  validated packets, CMake + CTest, clean under ASan/UBSan.
- **Command line tool**: `lighthaar encode/decode/info`, Y4M <-> IVF, PSNR.

## Next

1. **GStreamer plugin**: `lighthaarenc` / `lighthaardec` elements
   (`video/x-raw,format=I420` <-> `video/x-lighthaar`).
2. **Quality measurements**
   - SSIM in the tool (`--ssim`, luma, 8x8 windows), next to `--psnr`.
   - Benchmark script with ffmpeg (PSNR, SSIM, VMAF) on the Xiph test
     sequences: rate-distortion curves against MJPEG, JPEG 2000 and VC-2,
     BD-rate, and encoding/decoding speed in frames per second per core.
3. **Tiles: measure, then decide** (changes the bitstream, so before motion
   compensation). The full-frame wavelet reads and writes the whole picture
   several times per level: about 100-150 MB per 4K frame for the transform
   alone, too much for small platforms and poor even on a GPU.
   - Independent tiles (JPEG 2000 style): one transform and one range coder
     stream per tile. A 64x64 int16 tile is 8 KB, it stays in L1 cache or in
     GPU shared memory: one memory round trip per picture. Tiles decode in
     parallel (CPU threads, GPU workgroups) and give the independently
     decodable chunks GPU decoding needs. No full-frame coefficient buffer,
     which matters for the Saturn.
   - Measure full frame against tiles of 32, 64 and 128: size and PSNR at the
     same quant, visible tile edges at low rate, speed, peak memory.
   - Alternatives to keep in mind: line-based transform (JPEG XS style, no
     tile edges, rolling buffer of a few lines per level); a light filter on
     tile edges if they show. No VP8-style dependencies between blocks.
   - Tile size in the stream header. Motion blocks (16x16) aligned on the
     tile grid, so a tile is a complete unit: prediction, residual, transform,
     entropy.
4. **Motion compensation**, MPEG-1 level at most
   - Integer-pel vectors on 16x16 blocks, small search window (about +-16),
     fast diamond search on SAD, differentially coded vectors.
   - Measure plain block compensation against OBMC (overlapped blocks,
     still integer-pel), which avoids the block edges that wavelets code
     badly.
   - Intra/inter choice per block. I and P frames only, no B frames.
   - No sub-pixel search.

5. **Target platform tests**: check that the decoder really suits small and
   unusual platforms, and measure it there.
   - **Sega Saturn** (2x SH-2 at 28.6 MHz, 2 MB RAM, big-endian, no FPU):
     SH toolchain (sh-elf GCC, e.g. libyaul), test in an emulator (Mednafen,
     Kronos) then on hardware if possible. Points to watch: memory budget at
     320x224 (reference + coefficients + scratch), cost of the 32-bit multiply
     of the range coder, sharing the work between the two SH-2.
   - **Wii** (PowerPC Broadway at 729 MHz, big-endian): devkitPPC/libogc,
     test in Dolphin then on hardware. Real-time 480p decoding as the target.
   - Big-endian correctness in CI without the consoles: run the unit tests
     under qemu-user (for instance qemu-ppc or qemu-sh4eb).
   - **GPU decoding with shaders** (Vulkan compute) for "intensive" uses:
     the inverse wavelet, dequantisation and frame reconstruction parallelise
     well; the range decoder is sequential, so either keep it on the CPU or
     split the bitstream into independently decodable chunks (per plane,
     band or slice). Decide this before freezing the bitstream.

## Later, if needed

- Speed: SIMD for the wavelet lifting and the prediction, multi-threading by
  plane or by band.
- Rate control (target bitrate instead of a fixed quantiser).
- Perceptual tuning of the per-band steps, chroma weighting.
- Freeze and document the bitstream (version 1.0).
