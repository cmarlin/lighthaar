// LightHaar - MIT licence, see LICENSE.
#include "check.h"
#include "y4m.h"

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace {

using namespace lh;

// A temporary file holding the stream under test.
struct TempFile {
    std::FILE* file = std::tmpfile();
    ~TempFile() { if (file) std::fclose(file); }
    void write(const void* data, size_t size) { CHECK(std::fwrite(data, 1, size, file) == size); }
    void rewind() { CHECK(std::fseek(file, 0, SEEK_SET) == 0); }
};

bool open_text(const std::string& text, Y4mHeader* header, std::string* error)
{
    TempFile file;
    file.write(text.data(), text.size());
    file.rewind();
    Y4mReader reader;
    if (!reader.open(file.file, error)) return false;
    *header = reader.header();
    return true;
}

// A packed I420 frame preceded by its FRAME line. `params` is appended to the line.
std::string frame_text(int w, int h, uint8_t seed, const char* params = "")
{
    std::string f = std::string("FRAME") + params + "\n";
    const size_t n = size_t(w) * size_t(h) + 2 * size_t((w + 1) / 2) * size_t((h + 1) / 2);
    for (size_t i = 0; i < n; ++i) f.push_back(char((i * 7 + seed) & 0xFF));
    return f;
}

// Compares the planes of `picture` with the packed frame `data` (no FRAME line).
bool same_frame(const lh_picture& picture, const std::string& data)
{
    size_t offset = 0;
    for (int p = 0; p < 3; ++p) {
        const int w = p ? (picture.width + 1) / 2 : picture.width;
        const int h = p ? (picture.height + 1) / 2 : picture.height;
        if (picture.stride[p] != w) return false;
        for (int y = 0; y < h; ++y) {
            const uint8_t* row = picture.plane[p] + size_t(y) * size_t(picture.stride[p]);
            if (std::memcmp(row, data.data() + offset, size_t(w)) != 0) return false;
            offset += size_t(w);
        }
    }
    return offset == data.size();
}

void test_header()
{
    Y4mHeader h;
    std::string e;
    CHECK(open_text("YUV4MPEG2 W64 H48 F30:1 Ip A1:1 C420jpeg\n", &h, &e));
    CHECK(h.width == 64 && h.height == 48 && h.fps_num == 30 && h.fps_den == 1);
    CHECK(h.has_interlace && h.interlace == Y4mInterlace::Progressive);
    CHECK(h.has_aspect && h.aspect_num == 1 && h.aspect_den == 1);

    // Minimum header: C, I and A are optional.
    CHECK(open_text("YUV4MPEG2 W1 H1 F30000:1001\n", &h, &e));
    CHECK(h.width == 1 && h.height == 1 && h.fps_num == 30000 && h.fps_den == 1001);
    CHECK(!h.has_interlace && h.interlace == Y4mInterlace::Progressive && !h.has_aspect);

    // Tags in another order, unknown tag ignored, other accepted values.
    CHECK(open_text("YUV4MPEG2 F25:1 H17 W16 C420paldv Ib XY=1\n", &h, &e));
    CHECK(h.width == 16 && h.height == 17 && h.fps_num == 25 && h.fps_den == 1);
    CHECK(h.has_interlace && h.interlace == Y4mInterlace::BottomFieldFirst && !h.has_aspect);
    CHECK(open_text("YUV4MPEG2 W16 H16 F25:1 I?\n", &h, &e));
    CHECK(h.has_interlace && h.interlace == Y4mInterlace::Unknown);
    for (const char* chroma : {"C420jpeg", "C420", "C420paldv", "C420mpeg2"}) {
        const std::string text = std::string("YUV4MPEG2 W16 H16 F25:1 ") + chroma + "\n";
        CHECK_MSG(open_text(text, &h, &e), "%s", text.c_str());
    }
    CHECK(open_text("YUV4MPEG2 W16384 H16384 F25:1\n", &h, &e));

    // Rejected headers.
    const char* const bad[] = {
        "",
        "\n",
        "YUV4MPEG1 W64 H48 F30:1\n",
        "YUV4MPEG2W64 H48 F30:1\n",
        "YUV4MPEG2 H48 F30:1\n",
        "YUV4MPEG2 W64 F30:1\n",
        "YUV4MPEG2 W64 H48\n",
        "YUV4MPEG2 W0 H48 F30:1\n",
        "YUV4MPEG2 W64 H0 F30:1\n",
        "YUV4MPEG2 W16385 H48 F30:1\n",
        "YUV4MPEG2 W-64 H48 F30:1\n",
        "YUV4MPEG2 W64x H48 F30:1\n",
        "YUV4MPEG2 W H48 F30:1\n",
        "YUV4MPEG2 W64 H48 F30\n",
        "YUV4MPEG2 W64 H48 F0:1\n",
        "YUV4MPEG2 W64 H48 F1:0\n",
        "YUV4MPEG2 W64 H48 F1:1:1\n",
        "YUV4MPEG2 W64 H48 F30:1 A1\n",
        "YUV4MPEG2 W64 H48 F30:1 Ix\n",
        "YUV4MPEG2 W64 H48 F30:1 I\n",
        "YUV4MPEG2 W64 H48 F30:1 C444\n",
        "YUV4MPEG2 W64 H48 F30:1 C422\n",
        "YUV4MPEG2 W64 H48 F30:1 C420p10\n",
        "YUV4MPEG2 W64 H48 F30:1 Cmono\n",
        "YUV4MPEG2 W64 H48 F30:1 C\n",
        "YUV4MPEG2 W64  H48 F30:1\n",
        "YUV4MPEG2 W64 H48 F30:1 ",
        "YUV4MPEG2 W64 H48 F30:1 C420jpeg"
    };
    for (const char* text : bad) {
        const bool ok = open_text(text, &h, &e);
        CHECK_MSG(!ok, "accepted: '%s'", text);
        CHECK_MSG(!e.empty(), "no error message for: '%s'", text);
    }
    // A header line longer than the bound is refused without reading it all.
    std::string long_line = "YUV4MPEG2 W64 H48 F30:1 C420jpeg X";
    long_line.append(8192, 'x');
    long_line += "\n";
    CHECK(!open_text(long_line, &h, &e));
}

void test_reader_frames()
{
    const int w = 17, h = 9;    // odd sizes: chroma is 9x5
    const std::string header = "YUV4MPEG2 W17 H9 F25:1 C420jpeg\n";
    const std::string f1 = frame_text(w, h, 1), f2 = frame_text(w, h, 2);
    const std::string pixels1 = f1.substr(6), pixels2 = f2.substr(6);
    lh_picture picture;

    // Two plain frames, then a clean end.
    {
        TempFile file;
        const std::string text = header + f1 + f2;
        file.write(text.data(), text.size());
        file.rewind();
        Y4mReader reader;
        std::string e;
        CHECK(reader.open(file.file, &e));
        CHECK_MSG(reader.read_frame(&picture, &e) == StreamResult::Ok, "%s", e.c_str());
        CHECK(picture.width == w && picture.height == h && same_frame(picture, pixels1));
        CHECK_MSG(reader.read_frame(&picture, &e) == StreamResult::Ok, "%s", e.c_str());
        CHECK(same_frame(picture, pixels2));
        CHECK(reader.read_frame(&picture, &e) == StreamResult::End);
        CHECK(reader.read_frame(&picture, &e) == StreamResult::End);
    }
    // FRAME with parameters: "FRAME I? X1=2\n".
    {
        TempFile file;
        std::string f3 = "FRAME I? X1=2\n";
        f3 += f1.substr(6);
        const std::string text = header + f3;
        file.write(text.data(), text.size());
        file.rewind();
        Y4mReader reader;
        std::string e;
        CHECK(reader.open(file.file, &e));
        CHECK_MSG(reader.read_frame(&picture, &e) == StreamResult::Ok, "%s", e.c_str());
        CHECK(same_frame(picture, pixels1));
        CHECK(reader.read_frame(&picture, &e) == StreamResult::End);
    }
    // A header without frames ends cleanly.
    {
        TempFile file;
        file.write(header.data(), header.size());
        file.rewind();
        Y4mReader reader;
        std::string e;
        CHECK(reader.open(file.file, &e));
        CHECK(reader.read_frame(&picture, &e) == StreamResult::End);
    }
    // Truncated frame: a few bytes are missing from the second frame.
    {
        TempFile file;
        std::string text = header + f1 + f2;
        text.resize(text.size() - 1);
        file.write(text.data(), text.size());
        file.rewind();
        Y4mReader reader;
        std::string e;
        CHECK(reader.open(file.file, &e));
        CHECK(reader.read_frame(&picture, &e) == StreamResult::Ok);
        CHECK_MSG(reader.read_frame(&picture, &e) == StreamResult::Error, "truncated frame accepted");
        CHECK(!e.empty());
    }
    // Bad frame lines, after one good frame.
    const std::string tails[] = {
        "\n",
        "FRAM\n",
        "FRAMEX\n",
        "FRA",
        "FRAME\n" + pixels1.substr(1),                    // one byte short
        "FRAME " + std::string(8192, 'x') + "\n" + pixels1 // line too long
    };
    for (const std::string& tail : tails) {
        TempFile file;
        const std::string text = header + f1 + tail;
        file.write(text.data(), text.size());
        file.rewind();
        Y4mReader reader;
        std::string e;
        CHECK(reader.open(file.file, &e));
        CHECK(reader.read_frame(&picture, &e) == StreamResult::Ok);
        CHECK_MSG(reader.read_frame(&picture, &e) == StreamResult::Error, "accepted: '%s'", tail.substr(0, 12).c_str());
        CHECK_MSG(!e.empty(), "no error message");
    }
}

void test_writer_round_trip()
{
    const int w = 33, h = 17, pad = 3;
    Y4mHeader header;
    header.width = w;
    header.height = h;
    header.fps_num = 25;
    header.fps_den = 1;
    header.has_interlace = true;
    header.interlace = Y4mInterlace::TopFieldFirst;
    header.has_aspect = true;
    header.aspect_num = 128;
    header.aspect_den = 117;

    TempFile file;
    Y4mWriter writer;
    std::string e;
    CHECK(writer.open(file.file, header, &e));
    Rng rng(4);
    std::vector<std::string> frames;
    for (int t = 0; t < 3; ++t) {
        // Packed content and the same picture with padded strides.
        std::string packed;
        lh_picture picture;
        picture.width = w;
        picture.height = h;
        std::vector<uint8_t> planes[3];
        for (int p = 0; p < 3; ++p) {
            const int pw = p ? (w + 1) / 2 : w, ph = p ? (h + 1) / 2 : h;
            picture.stride[p] = pw + pad;
            planes[p].assign(size_t(picture.stride[p]) * size_t(ph), 0xEE);
            picture.plane[p] = planes[p].data();
            for (int y = 0; y < ph; ++y)
                for (int x = 0; x < pw; ++x) {
                    const uint8_t v = uint8_t(rng.next());
                    planes[p][size_t(y) * size_t(picture.stride[p]) + size_t(x)] = v;
                    packed.push_back(char(v));
                }
        }
        CHECK(writer.write_frame(picture, &e));
        frames.push_back(packed);
    }
    // The padding bytes must not be written, and the header is canonical.
    {
        std::string all;
        uint8_t buf[4096];
        file.rewind();
        for (size_t n; (n = std::fread(buf, 1, sizeof(buf), file.file)) > 0;)
            all.append(reinterpret_cast<const char*>(buf), n);
        const std::string expected_header = "YUV4MPEG2 W33 H17 F25:1 It A128:117 C420jpeg\n";
        CHECK(all.compare(0, expected_header.size(), expected_header) == 0);
        size_t offset = expected_header.size();
        for (const std::string& f : frames) {
            CHECK(all.compare(offset, 6, "FRAME\n") == 0);
            offset += 6;
            CHECK(all.compare(offset, f.size(), f) == 0);
            offset += f.size();
        }
        CHECK(offset == all.size());
    }
    // Read back.
    file.rewind();
    Y4mReader reader;
    CHECK(reader.open(file.file, &e));
    const Y4mHeader& h2 = reader.header();
    CHECK(h2.width == w && h2.height == h && h2.fps_num == 25 && h2.fps_den == 1);
    CHECK(h2.has_interlace && h2.interlace == Y4mInterlace::TopFieldFirst);
    CHECK(h2.has_aspect && h2.aspect_num == 128 && h2.aspect_den == 117);
    lh_picture picture;
    for (const std::string& f : frames) {
        CHECK_MSG(reader.read_frame(&picture, &e) == StreamResult::Ok, "%s", e.c_str());
        CHECK(same_frame(picture, f));
    }
    CHECK(reader.read_frame(&picture, &e) == StreamResult::End);

    // A writer refuses a picture of another size.
    lh_picture wrong = picture;
    wrong.width = 32;
    CHECK(!writer.write_frame(wrong, &e));
    // An invalid header is refused before anything is written.
    Y4mWriter w2;
    Y4mHeader bad = header;
    bad.fps_den = 0;
    TempFile empty;
    CHECK(!w2.open(empty.file, bad, &e));
    CHECK(std::ftell(empty.file) == 0);
}

} // namespace

int main()
{
    test_header();
    test_reader_frames();
    test_writer_round_trip();
    return test_result("test_y4m");
}
