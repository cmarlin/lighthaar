# Roadmap

Goal: a basic video codec, simple and clean, with decent quality and a speed
that suits a small platform. Integer arithmetic, sequential memory access, no
heavy search.

## Done

- **Portable core** (0.2): reversible CDF 5/3 wavelet, per-band dead-zone
  quantisation, adaptive range coder, intra and frame-difference inter frames,
  validated packets, CMake + CTest, clean under ASan/UBSan.
- **Command line tool**: `lighthaar encode/decode/info`, Y4M <-> IVF, PSNR.
- **GStreamer plugin**: `lighthaarenc` / `lighthaardec`
  (`video/x-raw,format=I420` <-> `video/x-lighthaar`).

LightHaar is also a **testbed**: a simple base that keeps the classic
stages of video coding, so that "different" ideas can be plugged in and
measured. Each stage has a simple reference implementation; a variant sits
next to it, chosen in the encoder configuration (an "experimental profile"
byte in the header lets the decoder follow). A variant becomes the
reference only if the benchmark shows a clear gain: the reference stays the
simplest. The bitstream stays free until 1.0.

| Stage | Today | Ideas to try |
|---|---|---|
| Prediction | none (I) / previous frame (P) | integer-pel block MC, OBMC, LL-only prediction |
| Transform | full-frame 5/3 lifting | tiles, line-based lifting, Haar, integer 9/7, fewer vertical levels |
| Quantisation | dead zone, step per band | perceptual weights, per-block adaptation |
| Entropy | binary range coder, neighbour contexts | Golomb, rANS (more parallel), other contexts |
| Stream layout | band after band | precincts, tiles, independent chunks for the GPU |

## Next

1. **Quality measurements**
   - First a benchmark tool of our own (C++, no ffmpeg needed): size, PSNR,
     speed, peak memory and rate-distortion curves for each variant at the
     same quant on the same sequences. Every experiment below relies on it.
   - SSIM in the tool (`--ssim`, luma, 8x8 windows), next to `--psnr`.
   - Benchmark script with ffmpeg (PSNR, SSIM, VMAF) on the Xiph test
     sequences: rate-distortion curves against MJPEG, JPEG 2000 and VC-2,
     BD-rate, and encoding/decoding speed in frames per second per core.
2. **Tiles: measure, then decide** (changes the bitstream, so before motion
   compensation). *In progress: independent tiles are in (packet version 2,
   `tile_shift` in the header byte 9, default 64x64, one range coder stream
   per tile; `-t` in the CLI). First measurements on a 320x240 sequence:
   128x128 stays within ~2-17% of full frame in size, 64x64 costs ~9-65% more
   (context reset + 4-byte stream headers dominate at high quant), 32x32 is
   clearly worse; PSNR is comparable. Still to measure: 4K memory traffic,
   visible tile edges at low rate, decode parallelism.* The full-frame wavelet
   reads and writes the whole picture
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
   - Third variant to measure: line-based lifting (Chrysafis-Ortega). The
     5/3 inverse only needs about 3-4 lines per level, levels pipelined:
     each coefficient read once, each pixel written once, no tile edges.
     It needs a precinct-ordered stream (groups of lines of every band,
     interleaved in the order the inverse consumes them, as in JPEG XS):
     today band after band forces a full coefficient buffer. Less natural
     on a GPU (slices bring horizontal edges back).
   - Alternatives to keep in mind: line-based transform (JPEG XS style, no
     tile edges, rolling buffer of a few lines per level); a light filter on
     tile edges if they show. No VP8-style dependencies between blocks.
   - Tile size in the stream header. Motion blocks (16x16) aligned on the
     tile grid, so a tile is a complete unit: prediction, residual, transform,
     entropy.
3. **Entropy coding: ANS against the binary range coder** (changes the
   bitstream too: same measurement campaign as the tiles, before freezing).
   Today an adaptive binary range coder (LZMA style): several bits per
   coefficient, each one decoded with a 32-bit multiply and a branch,
   strictly sequential.
   - Symbol form: code the *class* of each coefficient (log2 bucket of the
     magnitude, like the JPEG categories) with ANS, write the low bits and
     the sign raw. Decoding is then a table lookup plus a few raw bits.
   - **rANS**: one multiply per symbol; adaptive probabilities possible (the
     encoder buffers and encodes backwards).
   - **tANS** (FSE / Zstd style): no multiply, a table lookup per symbol;
     static tables per frame or per tile, a few tables per context (band
     class, neighbour activity) to win back part of the adaptivity. On the
     Saturn the decoding table should fit the 2 KB on-chip RAM (about 2^9
     states).
   - **Interleaved states** (Giesen, "Interleaved entropy coders", 2014):
     several independent states in one stream, one per SIMD lane or GPU
     thread. One interleaved stream per tile gives the independent chunks
     the GPU and the second SH-2 need. (Bink 2, by RAD, decodes partly on
     the GPU; whether it uses ANS there is not public.)
   - Measure the three coders at the same quant: size (loss of adaptivity
     against speed), decoding speed on PC, instruction count on SH-2
     (`sh-elf-gcc -m2`, `sh-elf-run`), table memory.
4. **Motion compensation**, MPEG-1 level at most
   - Integer-pel vectors on 16x16 blocks, small search window (about +-16),
     fast diamond search on SAD, differentially coded vectors.
   - Measure plain block compensation against OBMC (overlapped blocks,
     still integer-pel), which avoids the block edges that wavelets code
     badly.
   - Intra/inter choice per block. I and P frames only, no B frames.
   - Test case: a scrolling pattern (`videotestsrc pattern=smpte
     horizontal-speed=2`). Without MC it shows ghost edges and pumping at
     each key frame; with a (2, 0) vector per block the residual is almost
     zero. Measure rate and PSNR before and after.
   - No sub-pixel search.

5. **Target platform tests**: check that the decoder really suits small and
   unusual platforms, and measure it there.
   - **Sega Saturn** (2x SH-2 at 28.6 MHz, 2 MB RAM, big-endian, no FPU):
     SH toolchain (sh-elf GCC, e.g. libyaul), test in an emulator (Mednafen,
     Kronos) then on hardware if possible. Points to watch: memory budget at
     320x224 (reference + coefficients + scratch), cost of the 32-bit multiply
     of the range coder, sharing the work between the two SH-2.
     - Arithmetic: int16 storage (halves RAM and bus traffic, `MOV.W`
       sign-extends for free), int32 computation (32-bit registers: int16
       arithmetic gains nothing). SH-2 has no variable shift (`SHAD`/`SHLD`
       come with SH-3): only shifts by 1, 2, 8, 16, and the arithmetic right
       shift is 1 bit at a time. Fine for the 5/3 lifting (`>>1`, `>>2`),
       a few extra instructions in the range coder (`>>11`, `>>5`).
       `MULS.W` (16x16) is fast: keep dequantisation steps in 16 bits.
     - On-chip memory: the 4 KB cache can be split into 2 KB cache + 2 KB
       fast RAM. A band of lines or a small tile in it is another argument
       for tiles or a line-based transform.
     - **SWAR inverse vertical pass**: one `MOV.L` loads two neighbouring
       columns, which go through the same lifting steps. Biased lanes
       (`x + 0x4000`) avoid carries between lanes: add as is, shift as
       `((ua + ub) >> 1) & 0x7FFF7FFF` (exactly the floor of the 5/3,
       reversibility kept), add `0x40004000` before a subtraction.
       Constraint: coefficients within 15 bits signed, to be checked by the
       tests. Endian independent (both lanes do the same work). The
       horizontal pass stays scalar (neighbouring samples depend on each
       other), or works on two rows at once. Expected gain about x1.5-2 on
       the vertical pass: an estimate, to be measured.
       1. Portable C variant (`uint32_t` lanes) next to the reference, bit
          exact on every size, lossless and lossy.
       2. Instruction count of the inner loops with `sh-elf-gcc -O2 -m2`,
          then run both in the GDB SH simulator (`sh-elf-run`).
       3. Later in a Saturn emulator (Mednafen) for the real memory and
          cache effects.
     - **Measure the entropy decoding on SH-2 first**: the range decoder is
       sequential, bit by bit, with a 32-bit multiply and branches; SWAR
       does nothing for it and it may well dominate the decoding time.
       Independent chunks (tiles, slices) would let each SH-2 decode half.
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
