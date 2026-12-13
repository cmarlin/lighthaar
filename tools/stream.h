// LightHaar - MIT licence, see LICENSE.
//
// Small stdio helpers shared by the Y4M and IVF modules: exact reads and
// writes, and little endian integers.
#pragma once

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>

namespace lh {

enum class StreamResult {
    Ok,         // a frame was read
    End,        // clean end of stream
    Error       // the caller's error string says why
};

// True if all the bytes were transferred.
inline bool read_exact(FILE* stream, void* dst, size_t size)
{
    return size == 0 || std::fread(dst, 1, size, stream) == size;
}

inline bool write_all(FILE* stream, const void* src, size_t size)
{
    return std::fwrite(src, 1, size, stream) == size;
}

// Reads one line (without its '\n') of at most `max_size` bytes. Fails on a
// longer line or when the stream ends first.
inline bool read_line(FILE* stream, size_t max_size, std::string& line)
{
    line.clear();
    for (;;) {
        const int c = std::fgetc(stream);
        if (c == EOF) return false;
        if (c == '\n') return true;
        if (line.size() >= max_size) return false;
        line.push_back(char(c));
    }
}

// True at a clean end of stream; false when bytes follow. Leaves the stream
// position unchanged.
inline bool at_eof(FILE* stream)
{
    const int c = std::fgetc(stream);
    if (c == EOF) return true;
    std::ungetc(c, stream);
    return false;
}

inline void put_le16(uint8_t* p, uint16_t v)
{
    p[0] = uint8_t(v);
    p[1] = uint8_t(v >> 8);
}

inline void put_le32(uint8_t* p, uint32_t v)
{
    p[0] = uint8_t(v);
    p[1] = uint8_t(v >> 8);
    p[2] = uint8_t(v >> 16);
    p[3] = uint8_t(v >> 24);
}

inline void put_le64(uint8_t* p, uint64_t v)
{
    put_le32(p, uint32_t(v));
    put_le32(p + 4, uint32_t(v >> 32));
}

inline uint16_t get_le16(const uint8_t* p)
{
    return uint16_t(p[0] | (uint32_t(p[1]) << 8));
}

inline uint32_t get_le32(const uint8_t* p)
{
    return uint32_t(p[0]) | (uint32_t(p[1]) << 8) | (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24);
}

inline uint64_t get_le64(const uint8_t* p)
{
    return uint64_t(get_le32(p)) | (uint64_t(get_le32(p + 4)) << 32);
}

} // namespace lh
