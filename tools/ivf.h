// LightHaar - MIT licence, see LICENSE.
//
// IVF container: a 32-byte header followed by frames of a 12-byte header
// (u32 size, u64 pts, little endian) and the packet. IVF is a thin container:
// the codec needs no per-file state beyond the picture size and the frame
// rate, both of which are in the header.
#pragma once

#include "stream.h"

#include <string>
#include <vector>

namespace lh {

constexpr uint32_t kIvfFourcc = uint32_t('L') | (uint32_t('G') << 8) | (uint32_t('T') << 16) |
                                (uint32_t('H') << 24);
constexpr size_t kIvfFrameHeaderSize = 12;

// The size field of a frame header is a u32; the largest packet the codec
// can produce for LH_MAX_DIMENSION x LH_MAX_DIMENSION (lh_max_packet_size)
// fits in it, so no frame is refused by the writer for its size.

struct IvfHeader {
    int width = 0;
    int height = 0;
    uint32_t timebase_den = 0;   // a frame lasts timebase_num / timebase_den seconds
    uint32_t timebase_num = 0;
};

// Writes an IVF stream. The frame count is written as 0 and rewritten at
// finish() when the stream is seekable (not a pipe).
class IvfWriter {
public:
    bool open(FILE* stream, const IvfHeader& header, std::string* error);
    // Appends one packet; the pts advances by timebase_num units per frame.
    bool write_frame(const uint8_t* packet, size_t size, std::string* error);
    // Rewrites the frame count when possible and flushes the stream.
    bool finish(std::string* error);
    uint32_t frame_count() const { return frames_; }

private:
    FILE* stream_ = nullptr;
    IvfHeader header_;
    uint32_t frames_ = 0;
};

// Reads an IVF stream. The frame size is bounded by lh_max_packet_size()
// for the announced dimensions, so a corrupt frame header cannot ask for a
// huge allocation.
class IvfReader {
public:
    bool open(FILE* stream, std::string* error);
    const IvfHeader& header() const { return header_; }
    uint32_t frame_count_in_header() const { return frames_in_header_; }
    size_t header_size() const { return header_size_; }

    // Reads the next packet; `pts` may be null.
    StreamResult read_frame(std::vector<uint8_t>* packet, uint64_t* pts, std::string* error);

private:
    FILE* stream_ = nullptr;
    IvfHeader header_;
    uint32_t frames_in_header_ = 0;
    size_t header_size_ = 0;
    size_t max_frame_size_ = 0;
    uint32_t frames_read_ = 0;
};

} // namespace lh
