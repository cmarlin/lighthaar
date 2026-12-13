# Legacy code (2012-2014)

The original LightHaar: a Video for Windows (VfW) codec DLL, built with
Visual Studio 2008 for Win32. Kept for reference only: it is not built, not
maintained, and superseded by the library at the root of the repository.

Known problems, which the new library fixes or avoids:

- The CDF 5/3 transform works on `int8_t` and quantises between levels: from
  quality 2 upwards the picture is destroyed (about 6 dB PSNR at the default
  quality 15).
- The decoder trusts the sizes read from the stream: a crafted AVI overflows
  the heap of the host application.
- Mismatched `new[]` / `delete`, an allocator called with its arguments in the
  wrong order, an unbounded output buffer, P frames that may keep the key
  frame flag.
- The unit tests do not test the codec (`test_cdf53` checks its own local
  floating-point transform) and have no pass/fail criterion.

## Licence

`src/drvproc.cpp` and the VfW glue in `src/lighthaarWrapperWin32.*` are
derived from Huffyuv 2.1.1 by Ben Rudiak-Gould, distributed under the GNU
General Public License v2 or later. This directory as a whole must therefore
be treated as GPL v2+. The library outside `legacy/` contains no code from it
and is under the MIT licence (see `LICENSE`).
