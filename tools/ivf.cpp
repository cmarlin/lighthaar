// LightHaar - MIT licence, see LICENSE.
//
// IVF container writer and reader.
//
// Header (little endian):
//    0  'D' 'K' 'I' 'F'
//    4  u16  version (0)
//    6  u16  header size (32)
//    8  u32  FourCC 'LGTH'
//   12  u16  width
//   14  u16  height
//   16  u32  timebase denominator
//   20  u32  timebase numerator
//   24  u32  frame count
//   28  u32  reserved (0)
// Frame header:
//    0  u32  packet size
//    4  u64  pts
#include "ivf.h"

#include "lighthaar/lighthaar.h"

namespace lh {

namespace {

constexpr size_t kHeaderSize = 32;

bool header_valid(const IvfHeader& h)
{
    return h.width >= 1 && h.height >= 1 && h.width <= LH_MAX_DIMENSION && h.height <= LH_MAX_DIMENSION &&
           h.timebase_den >= 1 && h.timebase_num >= 1;
}

} // namespace

bool IvfWriter::open(FILE* stream, const IvfHeader& header, std::string* error)
{
    if (!header_valid(header)) {
        *error = "invalid header";
        return false;
    }
    uint8_t buf[kHeaderSize] = {};
    std::memcpy(buf, "DKIF", 4);
    put_le16(buf + 4, 0);
    put_le16(buf + 6, uint16_t(kHeaderSize));
    put_le32(buf + 8, kIvfFourcc);
    put_le16(buf + 12, uint16_t(header.width));
    put_le16(buf + 14, uint16_t(header.height));
    put_le32(buf + 16, header.timebase_den);
    put_le32(buf + 20, header.timebase_num);
    put_le32(buf + 24, 0);
    if (!write_all(stream, buf, sizeof(buf))) {
        *error = "write error";
        return false;
    }
    stream_ = stream;
    header_ = header;
    frames_ = 0;
    return true;
}

bool IvfWriter::write_frame(const uint8_t* packet, size_t size, std::string* error)
{
    if (size > UINT32_MAX) {
        *error = "packet too large for IVF";
        return false;
    }
    uint8_t buf[kIvfFrameHeaderSize];
    put_le32(buf, uint32_t(size));
    put_le64(buf + 4, uint64_t(frames_) * header_.timebase_num);
    if (!write_all(stream_, buf, sizeof(buf)) || !write_all(stream_, packet, size)) {
        *error = "write error";
        return false;
    }
    ++frames_;
    return true;
}

bool IvfWriter::finish(std::string* error)
{
    uint8_t buf[4];
    put_le32(buf, frames_);
    if (std::fseek(stream_, 24, SEEK_SET) == 0) {
        const bool written = write_all(stream_, buf, sizeof(buf));
        std::fseek(stream_, 0, SEEK_END);  // leave the position at the end for the caller
        if (!written) {
            *error = "write error";
            return false;
        }
    }
    if (std::fflush(stream_) != 0) {
        *error = "write error";
        return false;
    }
    return true;
}

bool IvfReader::open(FILE* stream, std::string* error)
{
    uint8_t buf[kHeaderSize];
    if (!read_exact(stream, buf, sizeof(buf))) {
        *error = std::ferror(stream) ? "read error" : "not an IVF file: too short";
        return false;
    }
    if (std::memcmp(buf, "DKIF", 4) != 0) {
        *error = "not an IVF file: missing DKIF signature";
        return false;
    }
    const uint16_t header_size = get_le16(buf + 6);
    if (header_size < kHeaderSize) {
        *error = "invalid IVF header size";
        return false;
    }
    if (get_le32(buf + 8) != kIvfFourcc) {
        *error = "unsupported codec: the FourCC is not LGTH";
        return false;
    }
    IvfHeader h;
    h.width = int(get_le16(buf + 12));
    h.height = int(get_le16(buf + 14));
    h.timebase_den = get_le32(buf + 16);
    h.timebase_num = get_le32(buf + 20);
    if (!header_valid(h)) {
        *error = "invalid picture size or timebase in the IVF header";
        return false;
    }

    // Skip what a longer header may add (metadata).
    std::vector<uint8_t> skip(size_t(header_size) - kHeaderSize);
    if (!read_exact(stream, skip.data(), skip.size())) {
        *error = std::ferror(stream) ? "read error" : "truncated IVF header";
        return false;
    }
    header_ = h;
    frames_in_header_ = get_le32(buf + 24);
    max_frame_size_ = lh_max_packet_size(h.width, h.height);
    header_size_ = size_t(header_size);
    frames_read_ = 0;
    stream_ = stream;
    return true;
}

StreamResult IvfReader::read_frame(std::vector<uint8_t>* packet, uint64_t* pts, std::string* error)
{
    if (at_eof(stream_)) {
        if (std::ferror(stream_)) {
            *error = "read error";
            return StreamResult::Error;
        }
        return StreamResult::End;
    }
    uint8_t buf[kIvfFrameHeaderSize];
    if (!read_exact(stream_, buf, sizeof(buf))) {
        *error = std::ferror(stream_) ? "read error" : "truncated frame header";
        return StreamResult::Error;
    }
    const uint32_t size = get_le32(buf);
    if (size > max_frame_size_) {
        *error = "frame " + std::to_string(frames_read_) + ": size too large for the announced picture size";
        return StreamResult::Error;
    }
    packet->resize(size);
    if (!read_exact(stream_, packet->data(), size)) {
        *error = std::ferror(stream_) ? "read error" : "truncated frame";
        return StreamResult::Error;
    }
    if (pts) *pts = get_le64(buf + 4);
    ++frames_read_;
    return StreamResult::Ok;
}

} // namespace lh
