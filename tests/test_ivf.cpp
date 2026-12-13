// LightHaar - MIT licence, see LICENSE.
#include "check.h"
#include "ivf.h"
#include "lighthaar/lighthaar.h"

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace {

using namespace lh;

struct TempFile {
    std::FILE* file = std::tmpfile();
    ~TempFile() { if (file) std::fclose(file); }
    void write(const std::vector<uint8_t>& data)
    {
        CHECK(data.empty() || std::fwrite(data.data(), 1, data.size(), file) == data.size());
    }
    void rewind() { CHECK(std::fseek(file, 0, SEEK_SET) == 0); }
};

std::vector<uint8_t> read_all(TempFile& file)
{
    std::vector<uint8_t> all;
    uint8_t buf[4096];
    file.rewind();
    for (size_t n; (n = std::fread(buf, 1, sizeof(buf), file.file)) > 0;) all.insert(all.end(), buf, buf + n);
    return all;
}

std::vector<uint8_t> random_bytes(Rng& rng, size_t n)
{
    std::vector<uint8_t> v(n);
    for (uint8_t& b : v) b = uint8_t(rng.next());
    return v;
}

// A valid stream of `count` frames, as written by IvfWriter.
std::vector<uint8_t> make_stream(const IvfHeader& header, int count, std::vector<std::vector<uint8_t>>* frames)
{
    TempFile file;
    IvfWriter writer;
    std::string e;
    CHECK(writer.open(file.file, header, &e));
    Rng rng(6);
    for (int i = 0; i < count; ++i) {
        frames->push_back(random_bytes(rng, size_t(i) * 1000 + 10));
        CHECK(writer.write_frame(frames->back().data(), frames->back().size(), &e));
    }
    CHECK(writer.finish(&e));
    return read_all(file);
}

// Opens `data` as a stream; on success reads every frame.
bool read_stream(const std::vector<uint8_t>& data, std::vector<std::vector<uint8_t>>* frames,
                 std::vector<uint64_t>* pts, std::string* error)
{
    TempFile file;
    file.write(data);
    file.rewind();
    IvfReader reader;
    if (!reader.open(file.file, error)) return false;
    std::vector<uint8_t> packet;
    for (;;) {
        uint64_t p = 0;
        const StreamResult r = reader.read_frame(&packet, &p, error);
        if (r == StreamResult::End) return true;
        if (r == StreamResult::Error) return false;
        frames->push_back(packet);
        pts->push_back(p);
    }
}

void test_round_trip()
{
    const IvfHeader header = {64, 48, 30000, 1001};
    std::vector<std::vector<uint8_t>> frames;
    const std::vector<uint8_t> stream = make_stream(header, 3, &frames);

    // Header fields, little endian.
    CHECK(stream.size() == 32 + 3 * 12 + 10 + 1010 + 2010);
    CHECK(std::memcmp(stream.data(), "DKIF", 4) == 0);
    CHECK(get_le16(stream.data() + 4) == 0);
    CHECK(get_le16(stream.data() + 6) == 32);
    CHECK(get_le32(stream.data() + 8) == kIvfFourcc);
    CHECK(std::memcmp(stream.data() + 8, "LGTH", 4) == 0);
    CHECK(get_le16(stream.data() + 12) == 64 && get_le16(stream.data() + 14) == 48);
    CHECK(get_le32(stream.data() + 16) == 30000 && get_le32(stream.data() + 20) == 1001);
    CHECK(get_le32(stream.data() + 24) == 3);     // rewritten at finish()
    CHECK(get_le32(stream.data() + 28) == 0);
    CHECK(get_le32(stream.data() + 32) == 10 && get_le64(stream.data() + 36) == 0);
    CHECK(get_le32(stream.data() + 54) == 1010 && get_le64(stream.data() + 58) == 1001);

    TempFile file;
    file.write(stream);
    file.rewind();
    IvfReader reader;
    std::string e;
    CHECK_MSG(reader.open(file.file, &e), "%s", e.c_str());
    CHECK(reader.header().width == 64 && reader.header().height == 48);
    CHECK(reader.header().timebase_den == 30000 && reader.header().timebase_num == 1001);
    CHECK(reader.frame_count_in_header() == 3 && reader.header_size() == 32);
    std::vector<uint8_t> packet;
    for (size_t i = 0; i < frames.size(); ++i) {
        uint64_t pts = 1;
        CHECK_MSG(reader.read_frame(&packet, &pts, &e) == StreamResult::Ok, "%s", e.c_str());
        CHECK(packet == frames[i]);
        CHECK(pts == uint64_t(i) * 1001);
    }
    CHECK(reader.read_frame(&packet, nullptr, &e) == StreamResult::End);
    CHECK(reader.read_frame(&packet, nullptr, &e) == StreamResult::End);
}

void test_frame_size_bound()
{
    // lh_max_packet_size: the packet header plus the raw I420 picture, for
    // tiny, even and odd sizes; 0 for invalid dimensions.
    const int sizes[][2] = {{1, 1}, {64, 48}, {33, 17}, {1920, 1080}};
    for (const auto& size : sizes) {
        const size_t expected = 10 + size_t(size[0]) * size_t(size[1]) +
                                2 * size_t((size[0] + 1) / 2) * size_t((size[1] + 1) / 2);
        CHECK(lh_max_packet_size(size[0], size[1]) == expected);
        lh_encoder_config config;
        lh_encoder_config_default(&config);
        config.width = size[0];
        config.height = size[1];
        lh_encoder* encoder = nullptr;
        CHECK(lh_encoder_create(&config, &encoder) == LH_OK);
        CHECK(lh_encoder_max_packet_size(encoder) == expected);
        lh_encoder_destroy(encoder);
    }
    // No 64 Mio cap any more: the largest picture fits in the u32 of IVF.
    const size_t largest = lh_max_packet_size(LH_MAX_DIMENSION, LH_MAX_DIMENSION);
    // luma 4 x (N/2)^2 + two chroma planes of (N/2)^2 each = 6 x (N/2)^2
    CHECK(largest == 10 + 6 * size_t(LH_MAX_DIMENSION / 2) * size_t(LH_MAX_DIMENSION / 2));
    CHECK(largest > (64u << 20) && largest <= UINT32_MAX);
    CHECK(lh_max_packet_size(0, 48) == 0);
    CHECK(lh_max_packet_size(64, 0) == 0);
    CHECK(lh_max_packet_size(LH_MAX_DIMENSION + 1, 48) == 0);
    CHECK(lh_max_packet_size(64, LH_MAX_DIMENSION + 1) == 0);

    const IvfHeader header = {16, 16, 25, 1};   // bound: 10 + 384
    const size_t bound = lh_max_packet_size(16, 16);
    CHECK(bound == 394);
    std::vector<std::vector<uint8_t>> frames;
    std::vector<uint8_t> stream = make_stream(header, 1, &frames);
    std::vector<std::vector<uint8_t>> out;
    std::vector<uint64_t> pts;
    // A frame announcing more than the bound is refused before any allocation.
    std::vector<uint8_t> big = stream;
    put_le32(big.data() + 32, 395);
    std::string error;
    CHECK(!read_stream(big, &out, &pts, &error));
    CHECK(!error.empty());
    big = stream;
    put_le32(big.data() + 32, 0xFFFFFFFFu);
    error.clear();
    CHECK(!read_stream(big, &out, &pts, &error));
    // A frame of exactly the bound is read (the packet itself is invalid for the codec).
    std::vector<uint8_t> full = stream;
    Rng rng(1);
    const std::vector<uint8_t> payload = random_bytes(rng, bound - 10);
    full.resize(32);
    uint8_t fh[12];
    put_le32(fh, uint32_t(bound - 10));
    put_le64(fh + 4, 0);
    full.insert(full.end(), fh, fh + 12);
    full.insert(full.end(), payload.begin(), payload.end());
    out.clear();
    error.clear();
    CHECK_MSG(read_stream(full, &out, &pts, &error), "%s", error.c_str());
    CHECK(out.size() == 1 && out[0].size() == bound - 10);
}

void test_malformed()
{
    const IvfHeader header = {64, 48, 25, 1};
    std::vector<std::vector<uint8_t>> frames;
    const std::vector<uint8_t> stream = make_stream(header, 2, &frames);
    const uint32_t first_size = get_le32(stream.data() + 32);
    const size_t first_end = 44 + first_size;

    std::vector<std::vector<uint8_t>> out;
    std::vector<uint64_t> pts;
    std::string e;
    auto refused = [&](const std::vector<uint8_t>& bytes, const char* what) {
        out.clear();
        e.clear();
        CHECK_MSG(!read_stream(bytes, &out, &pts, &e), "%s accepted", what);
        CHECK_MSG(!e.empty(), "%s: no error message", what);
    };

    std::vector<uint8_t> data;
    refused(data, "empty file");
    data = stream;
    data.resize(31);
    refused(data, "truncated header");
    data = stream;
    data[0] = uint8_t('X');
    refused(data, "bad signature");
    data = stream;
    put_le16(data.data() + 6, 31);
    refused(data, "header size too small");
    data = stream;
    std::memcpy(data.data() + 8, "VP80", 4);
    refused(data, "other FourCC");
    const int bad_dims[][2] = {{0, 48}, {64, 0}, {16385, 48}, {64, 16385}};
    for (const auto& dims : bad_dims) {
        data = stream;
        put_le16(data.data() + 12, uint16_t(dims[0]));
        put_le16(data.data() + 14, uint16_t(dims[1]));
        refused(data, "invalid dimensions");
    }
    data = stream;
    put_le32(data.data() + 16, 0);
    refused(data, "zero timebase denominator");
    data = stream;
    put_le32(data.data() + 20, 0);
    refused(data, "zero timebase numerator");
    // Truncated first frame, then truncated second frame header and payload.
    data = stream;
    data.resize(first_end - 1);
    refused(data, "truncated frame");
    data = stream;
    data.resize(first_end + 5);
    refused(data, "truncated frame header");
    data = stream;
    data.resize(data.size() - 1);
    refused(data, "truncated last frame");
    // Trailing byte after the last frame.
    data = stream;
    data.push_back(0);
    refused(data, "trailing byte");
    // A header announcing more frames than there are is read as what it holds.
    data = stream;
    put_le32(data.data() + 24, 1000);
    out.clear();
    e.clear();
    CHECK_MSG(read_stream(data, &out, &pts, &e), "%s", e.c_str());
    CHECK(out.size() == 2);
}

} // namespace

int main()
{
    test_round_trip();
    test_frame_size_bound();
    test_malformed();
    return test_result("test_ivf");
}
