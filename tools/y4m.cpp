// LightHaar - MIT licence, see LICENSE.
//
// YUV4MPEG2 stream reader and writer.
//
// Header: "YUV4MPEG2 W<width> H<height> F<fps num>:<fps den> [A<aspect>] [I<p|t|b|?>]
//         [C<chroma>]", then for each picture "FRAME\n" followed by the Y, U
// and V planes, packed. Only 4:2:0 8-bit is accepted: C420jpeg (the default
// when C is absent), C420, C420paldv and C420mpeg2, which differ only by the
// chroma siting. Unknown tags and FRAME parameters are ignored.
#include "y4m.h"

#include <algorithm>
#include <cstddef>
#include <string_view>

namespace lh {
namespace {

constexpr size_t kMaxLineBytes = 4096;    // header and FRAME lines
constexpr char kSignature[] = "YUV4MPEG2";

// Decimal digits only, no sign, no leading or trailing junk.
bool parse_uint(std::string_view s, uint32_t& value)
{
    if (s.empty() || s.size() > 10) return false;
    uint64_t v = 0;
    for (const char c : s) {
        if (c < '0' || c > '9') return false;
        v = v * 10 + uint64_t(c - '0');
    }
    if (v > UINT32_MAX) return false;
    value = uint32_t(v);
    return true;
}

bool parse_dimension(std::string_view s, int& value)
{
    uint32_t v = 0;
    if (!parse_uint(s, v) || v < 1 || v > uint32_t(LH_MAX_DIMENSION)) return false;
    value = int(v);
    return true;
}

bool parse_ratio(std::string_view s, bool allow_zero, uint32_t& num, uint32_t& den)
{
    const size_t colon = s.find(':');
    if (colon == std::string_view::npos) return false;
    if (!parse_uint(s.substr(0, colon), num) || !parse_uint(s.substr(colon + 1), den)) return false;
    return allow_zero || (num > 0 && den > 0);
}

bool parse_header(const std::string& line, Y4mHeader& header, std::string& error)
{
    std::string_view s(line);
    if (s.substr(0, 9) != kSignature || (s.size() > 9 && s[9] != ' ')) {
        error = "not a YUV4MPEG2 stream";
        return false;
    }
    s.remove_prefix(std::min<size_t>(s.size(), 9));

    Y4mHeader h;
    bool have_w = false, have_h = false, have_f = false;
    while (!s.empty()) {
        s.remove_prefix(1);     // the space that separates the tags
        const size_t space = s.find(' ');
        const std::string_view tag = s.substr(0, space);
        s.remove_prefix(std::min(space, s.size()));
        if (tag.size() < 2) {
            error = "malformed header: empty tag";
            return false;
        }
        const std::string_view value = tag.substr(1);
        switch (tag[0]) {
        case 'W':
            have_w = parse_dimension(value, h.width);
            if (!have_w) {
                error = "invalid width tag";
                return false;
            }
            break;
        case 'H':
            have_h = parse_dimension(value, h.height);
            if (!have_h) {
                error = "invalid height tag";
                return false;
            }
            break;
        case 'F':
            have_f = parse_ratio(value, false, h.fps_num, h.fps_den);
            if (!have_f) {
                error = "invalid frame rate tag";
                return false;
            }
            break;
        case 'A':
            h.has_aspect = parse_ratio(value, true, h.aspect_num, h.aspect_den);
            if (!h.has_aspect) {
                error = "invalid aspect ratio tag";
                return false;
            }
            break;
        case 'I':
            if (value == "p") h.interlace = Y4mInterlace::Progressive;
            else if (value == "t") h.interlace = Y4mInterlace::TopFieldFirst;
            else if (value == "b") h.interlace = Y4mInterlace::BottomFieldFirst;
            else if (value == "?") h.interlace = Y4mInterlace::Unknown;
            else {
                error = "invalid interlacing tag";
                return false;
            }
            h.has_interlace = true;
            break;
        case 'C':
            if (value != "420jpeg" && value != "420" && value != "420paldv" && value != "420mpeg2") {
                error = "unsupported chroma format '" + std::string(value) +
                        "': only 4:2:0 8-bit (C420jpeg, C420, C420paldv, C420mpeg2) is supported";
                return false;
            }
            break;
        default:
            break;  // unknown tag: ignored
        }
    }
    if (!have_w || !have_h) {
        error = "missing W or H tag in the header";
        return false;
    }
    if (!have_f) {
        error = "missing F tag in the header";
        return false;
    }
    header = h;
    return true;
}

void set_planes(lh_picture* picture, const Y4mHeader& header, uint8_t* data)
{
    picture->width = header.width;
    picture->height = header.height;
    for (int p = 0; p < 3; ++p) {
        picture->plane[p] = data;
        picture->stride[p] = p ? (header.width + 1) / 2 : header.width;
        data += size_t(picture->stride[p]) * (p ? (header.height + 1) / 2 : header.height);
    }
}

} // namespace

bool y4m_header_valid(const Y4mHeader& header)
{
    return header.width >= 1 && header.height >= 1 && header.width <= LH_MAX_DIMENSION &&
           header.height <= LH_MAX_DIMENSION && header.fps_num >= 1 && header.fps_den >= 1;
}

bool Y4mReader::open(FILE* stream, std::string* error)
{
    std::string line;
    if (!read_line(stream, kMaxLineBytes, line)) {
        *error = std::ferror(stream) ? "read error" : "truncated header";
        return false;
    }
    if (!parse_header(line, header_, *error)) return false;
    stream_ = stream;
    return true;
}

StreamResult Y4mReader::read_frame(lh_picture* picture, std::string* error)
{
    if (at_eof(stream_)) {
        if (std::ferror(stream_)) {
            *error = "read error";
            return StreamResult::Error;
        }
        return StreamResult::End;
    }
    std::string line;
    if (!read_line(stream_, kMaxLineBytes, line)) {
        *error = std::ferror(stream_) ? "read error" : "invalid FRAME line: truncated or too long";
        return StreamResult::Error;
    }
    if (line.compare(0, 5, "FRAME") != 0 || (line.size() > 5 && line[5] != ' ')) {
        *error = "expected a FRAME line";
        return StreamResult::Error;
    }

    const size_t chroma = size_t((header_.width + 1) / 2) * size_t((header_.height + 1) / 2);
    const size_t luma = size_t(header_.width) * size_t(header_.height);
    frame_.resize(luma + 2 * chroma);
    uint8_t* data = frame_.data();
    for (const size_t size : {luma, chroma, chroma}) {
        if (!read_exact(stream_, data, size)) {
            *error = std::ferror(stream_) ? "read error" : "truncated frame";
            return StreamResult::Error;
        }
        data += size;
    }
    set_planes(picture, header_, frame_.data());
    return StreamResult::Ok;
}

bool Y4mWriter::open(FILE* stream, const Y4mHeader& header, std::string* error)
{
    if (!y4m_header_valid(header)) {
        *error = "invalid header";
        return false;
    }
    std::string line = std::string(kSignature) + " W" + std::to_string(header.width) + " H" +
                       std::to_string(header.height) + " F" + std::to_string(header.fps_num) + ":" +
                       std::to_string(header.fps_den);
    if (header.has_interlace) {
        switch (header.interlace) {
        case Y4mInterlace::Progressive: line += " Ip"; break;
        case Y4mInterlace::TopFieldFirst: line += " It"; break;
        case Y4mInterlace::BottomFieldFirst: line += " Ib"; break;
        case Y4mInterlace::Unknown: line += " I?"; break;
        }
    }
    if (header.has_aspect) {
        line += " A" + std::to_string(header.aspect_num) + ":" + std::to_string(header.aspect_den);
    }
    line += " C420jpeg\n";
    if (!write_all(stream, line.data(), line.size())) {
        *error = "write error";
        return false;
    }
    stream_ = stream;
    width_ = header.width;
    height_ = header.height;
    return true;
}

bool Y4mWriter::write_frame(const lh_picture& picture, std::string* error)
{
    if (picture.width != width_ || picture.height != height_) {
        *error = "picture size differs from the stream header";
        return false;
    }
    for (int p = 0; p < 3; ++p) {
        const int w = p ? (width_ + 1) / 2 : width_;
        if (!picture.plane[p] || picture.stride[p] < w) {
            *error = "invalid picture";
            return false;
        }
    }
    if (!write_all(stream_, "FRAME\n", 6)) {
        *error = "write error";
        return false;
    }
    for (int p = 0; p < 3; ++p) {
        const int w = p ? (width_ + 1) / 2 : width_;
        const int h = p ? (height_ + 1) / 2 : height_;
        for (int y = 0; y < h; ++y) {
            if (!write_all(stream_, picture.plane[p] + size_t(y) * size_t(picture.stride[p]), size_t(w))) {
                *error = "write error";
                return false;
            }
        }
    }
    return true;
}

} // namespace lh
