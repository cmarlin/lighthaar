// LightHaar - MIT licence, see LICENSE.
//
// YUV4MPEG2 (Y4M) streams: 8-bit planar YUV 4:2:0, one picture per frame.
// Only stdio streams are used, so the same code serves files and pipes.
#pragma once

#include "lighthaar/lighthaar.h"
#include "stream.h"

#include <string>
#include <vector>

namespace lh {

enum class Y4mInterlace {
    Progressive,
    TopFieldFirst,
    BottomFieldFirst,
    Unknown     // 'I?': mixed or unspecified
};

struct Y4mHeader {
    int width = 0;
    int height = 0;
    uint32_t fps_num = 0;       // frame rate, num:den
    uint32_t fps_den = 0;
    bool has_aspect = false;
    uint32_t aspect_num = 0;    // sample aspect ratio, num:den
    uint32_t aspect_den = 0;
    bool has_interlace = false;
    Y4mInterlace interlace = Y4mInterlace::Progressive;
};

// True if the header describes a picture the codec can code.
bool y4m_header_valid(const Y4mHeader& header);

// Reads a Y4M stream. The frame planes are owned by the reader and stay
// valid until the next read_frame() call. Malformed input is reported through
// the error string, never by reading outside the buffers.
class Y4mReader {
public:
    // Parses the header. `stream` stays owned by the caller.
    bool open(FILE* stream, std::string* error);
    const Y4mHeader& header() const { return header_; }

    // Reads the next frame into `picture` (packed I420: no row padding).
    StreamResult read_frame(lh_picture* picture, std::string* error);

private:
    FILE* stream_ = nullptr;
    Y4mHeader header_;
    std::vector<uint8_t> frame_;
};

// Writes a Y4M stream with the chroma tag C420jpeg.
class Y4mWriter {
public:
    bool open(FILE* stream, const Y4mHeader& header, std::string* error);
    bool write_frame(const lh_picture& picture, std::string* error);

private:
    FILE* stream_ = nullptr;
    int width_ = 0, height_ = 0;
};

} // namespace lh
