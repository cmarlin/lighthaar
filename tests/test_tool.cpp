// LightHaar - MIT licence, see LICENSE.
//
// End-to-end test of the lighthaar binary: synthetic Y4M streams go through
// encode and decode, lossless and lossy, through files and pipes.
#include "check.h"
#include "ivf.h"
#include "y4m.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#if !defined(_WIN32)
#include <sys/types.h>
#include <sys/wait.h>
#endif

#ifndef LIGHTHAAR_BIN
#error "LIGHTHAAR_BIN must name the lighthaar binary"
#endif

namespace {

using namespace lh;

std::string g_dir;      // a writable directory for the files

std::string path(const char* name)
{
    return g_dir + "/" + name;
}

std::string quoted(const char* name)
{
    return "\"" + path(name) + "\"";
}

// The exit code behind a status returned by shell(), or -1.
int exit_code(int status)
{
#if defined(_WIN32)
    return status;
#else
    return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
#endif
}

bool write_file(const std::string& p, const std::string& data)
{
    std::FILE* f = std::fopen(p.c_str(), "wb");
    if (!f) return false;
    const bool ok = std::fwrite(data.data(), 1, data.size(), f) == data.size();
    std::fclose(f);
    return ok;
}

bool read_file(const std::string& p, std::string* data)
{
    std::FILE* f = std::fopen(p.c_str(), "rb");
    if (!f) return false;
    data->clear();
    char buf[4096];
    for (size_t n; (n = std::fread(buf, 1, sizeof(buf), f)) > 0;) data->append(buf, n);
    std::fclose(f);
    return true;
}

// Runs a shell command. Returns 0 when it succeeded.
int shell(const std::string& command)
{
    const int status = std::system(command.c_str());
    return status;
}

int run_tool(const std::string& arguments, std::string* output)
{
    const std::string log = path("tool_output.txt");
    const int status = shell(std::string("\"" LIGHTHAAR_BIN "\" ") + arguments + " > \"" + log + "\" 2>&1");
    if (!read_file(log, output)) output->clear();
    return status;
}

// Synthetic 4:2:0 sequence, as packed I420 frames: a gradient, a textured
// area, a moving rectangle and some noise.
struct Source {
    int w = 0, h = 0;
    std::vector<std::string> frames;

    void make(int width, int height, int count, int noise)
    {
        w = width;
        h = height;
        Rng rng(uint32_t(width * 31 + height));
        for (int t = 0; t < count; ++t) {
            std::string packed;
            for (int p = 0; p < 3; ++p) {
                const int pw = p ? (width + 1) / 2 : width, ph = p ? (height + 1) / 2 : height;
                const int scale = p ? 2 : 1;
                for (int y = 0; y < ph; ++y)
                    for (int x = 0; x < pw; ++x) {
                        const int X = x * scale, Y = y * scale;
                        int v = 40 + (X * 120) / width + (Y * 60) / height;
                        if (X > width / 2) v += int(30 * std::sin(X * 0.7) * std::cos(Y * 0.4));
                        const int rx = (t * 3) % width, ry = height / 4;
                        if (X >= rx && X < rx + width / 5 && Y >= ry && Y < ry + height / 3) v = p ? 90 : 220;
                        v += rng.range(-noise, noise);
                        packed.push_back(char(v < 0 ? 0 : v > 255 ? 255 : v));
                    }
            }
            frames.push_back(packed);
        }
    }

    std::string y4m(const std::string& header, const char* frame_params = "") const
    {
        std::string s = header;
        for (const std::string& f : frames) s += std::string("FRAME") + frame_params + "\n" + f;
        return s;
    }
};

// Decodes `file` as Y4M with the library reader and compares its frames with
// the source. Returns the PSNR of the Y plane (from the total squared error),
// or -1 when the stream does not match the source in size or frame count.
double compare_decoded(const std::string& file, const Source& src, bool* identical)
{
    *identical = true;
    std::FILE* f = std::fopen(file.c_str(), "rb");
    if (!f) return -1.0;
    Y4mReader reader;
    std::string e;
    double se = 0;
    uint64_t samples = 0;
    size_t index = 0;
    lh_picture picture;
    if (!reader.open(f, &e) || reader.header().width != src.w || reader.header().height != src.h) {
        std::fclose(f); // frames of another size must not be compared with the source
        return -1.0;
    }
    bool ok = true;
    for (;;) {
        const StreamResult r = reader.read_frame(&picture, &e);
        if (r == StreamResult::End) break;
        if (r != StreamResult::Ok) {
            ok = false;
            break;
        }
        if (index >= src.frames.size()) {
            ok = false;
            break;
        }
        const std::string& expected = src.frames[index++];
        size_t offset = 0;
        for (int p = 0; p < 3; ++p) {
            const int pw = p ? (src.w + 1) / 2 : src.w, ph = p ? (src.h + 1) / 2 : src.h;
            for (int y = 0; y < ph; ++y) {
                const uint8_t* row = picture.plane[p] + size_t(y) * size_t(picture.stride[p]);
                if (std::memcmp(row, expected.data() + offset, size_t(pw)) != 0) *identical = false;
                if (p == 0)
                    for (int x = 0; x < pw; ++x) {
                        const int d = int(row[x]) - int(static_cast<unsigned char>(expected[offset + size_t(x)]));
                        se += double(d * d);
                    }
                offset += size_t(pw);
            }
            if (p == 0) samples += uint64_t(pw) * uint64_t(ph);
        }
    }
    std::fclose(f);
    if (!ok || index != src.frames.size()) return -1.0;
    return se == 0.0 ? HUGE_VAL : 10.0 * std::log10(255.0 * 255.0 * double(samples) / se);
}

// The header the tool writes when decoding: W, H and F are all IVF carries,
// so a stream with this header and no A or I tag comes back identical.
std::string canonical_header(int w, int h)
{
    char header[128];
    std::snprintf(header, sizeof(header), "YUV4MPEG2 W%d H%d F30000:1001 C420jpeg\n", w, h);
    return header;
}

uint32_t ivf_frame_count(const std::string& file)
{
    std::string data;
    if (!read_file(file, &data) || data.size() < 32) return UINT32_MAX;
    return get_le32(reinterpret_cast<const uint8_t*>(data.data()) + 24);
}

// -q 0: the decoded Y4M is identical to the input, byte for byte, with even
// and odd sizes.
void test_lossless_round_trip()
{
    const int sizes[][2] = {{64, 48}, {33, 17}, {32, 17}};
    for (const auto& s : sizes) {
        Source src;
        src.make(s[0], s[1], 7, 3);
        const std::string input = src.y4m(canonical_header(s[0], s[1]));
        CHECK(write_file(path("in.y4m"), input));
        std::string out;
        int status = run_tool("encode -q 0 " + quoted("in.y4m") + " " + quoted("out.ivf"), &out);
        CHECK_MSG(status == 0, "%dx%d: %s", s[0], s[1], out.c_str());
        CHECK_MSG(out.find("encoded 7 frames") != std::string::npos, "%dx%d: %s", s[0], s[1], out.c_str());
        CHECK_MSG(ivf_frame_count(path("out.ivf")) == 7, "%dx%d: frame count not written back", s[0], s[1]);
        status = run_tool("decode " + quoted("out.ivf") + " " + quoted("dec.y4m"), &out);
        CHECK_MSG(status == 0, "%dx%d: %s", s[0], s[1], out.c_str());
        std::string decoded;
        CHECK(read_file(path("dec.y4m"), &decoded));
        CHECK_MSG(decoded == input, "%dx%d: the decoded file differs from the input", s[0], s[1]);
        bool identical = false;
        CHECK_MSG(compare_decoded(path("dec.y4m"), src, &identical) == HUGE_VAL && identical, "%dx%d", s[0], s[1]);
    }
}

// A header in another order, other accepted chroma and interlacing tags and
// FRAME parameters: the frames survive. IVF carries neither the aspect ratio
// nor the interlacing, so the decoded header has no A or I tag.
void test_other_header()
{
    Source src;
    src.make(17, 9, 5, 2);
    const std::string input = src.y4m("YUV4MPEG2 F25:1 H9 W17 C420paldv I? A4:3 XY=1\n", " I? X1=2");
    CHECK(write_file(path("in.y4m"), input));
    std::string out;
    CHECK(run_tool("encode -q 0 " + quoted("in.y4m") + " " + quoted("out.ivf"), &out) == 0);
    CHECK(run_tool("decode " + quoted("out.ivf") + " " + quoted("dec.y4m"), &out) == 0);
    std::string decoded;
    CHECK(read_file(path("dec.y4m"), &decoded));
    const std::string expected_header = "YUV4MPEG2 W17 H9 F25:1 C420jpeg\n";
    CHECK_MSG(decoded.compare(0, expected_header.size(), expected_header) == 0, "%s", decoded.substr(0, 60).c_str());
    bool identical = false;
    const double psnr = compare_decoded(path("dec.y4m"), src, &identical);
    CHECK(psnr == HUGE_VAL && identical);
}

// -q 8: lossy, but the PSNR stays reasonable and the tool reports the value
// the frames actually have.
void test_lossy()
{
    Source src;
    src.make(64, 48, 7, 2);
    const std::string input = src.y4m(canonical_header(64, 48));
    CHECK(write_file(path("in.y4m"), input));
    std::string out;
    CHECK(run_tool("encode -q 8 -g 3 --psnr --ssim " + quoted("in.y4m") + " " + quoted("out.ivf"), &out) == 0);
    const char* tag = "PSNR (mean):  Y ";
    const size_t pos = out.find(tag);
    double reported = 0.0;
    CHECK_MSG(pos != std::string::npos && std::sscanf(out.c_str() + pos + std::strlen(tag), "%lf", &reported) == 1,
              "%s", out.c_str());
    CHECK_MSG(reported > 30.0 && reported < 60.0, "PSNR %.2f dB", reported);
    const char* stag = "SSIM (mean): Y ";
    const size_t spos = out.find(stag);
    double ssim = 0.0;
    CHECK_MSG(spos != std::string::npos && std::sscanf(out.c_str() + spos + std::strlen(stag), "%lf", &ssim) == 1,
              "%s", out.c_str());
    CHECK_MSG(ssim > 0.8 && ssim <= 1.0, "SSIM %.4f", ssim);

    CHECK(run_tool("info " + quoted("out.ivf"), &out) == 0);
    unsigned frames = 0, keys = 0;
    const size_t frames_line = out.find("frames:");
    CHECK_MSG(frames_line != std::string::npos &&
                  std::sscanf(out.c_str() + frames_line, "frames: %u (%u key", &frames, &keys) == 2,
              "%s", out.c_str());
    CHECK(frames == 7 && keys == 3);
    CHECK(out.find("64x48") != std::string::npos);
    std::string ivf;
    CHECK(read_file(path("out.ivf"), &ivf));
    CHECK_MSG(ivf.size() < input.size(), "no compression: %zu bytes for %zu", ivf.size(), input.size());

    CHECK(run_tool("decode " + quoted("out.ivf") + " " + quoted("dec.y4m"), &out) == 0);
    bool identical = true;
    const double actual = compare_decoded(path("dec.y4m"), src, &identical);
    CHECK_MSG(actual > 30.0, "PSNR %.2f dB", actual);
    CHECK_MSG(std::fabs(actual - reported) < 0.006, "reported %.3f dB, actual %.3f dB", reported, actual);
    CHECK(!identical);
}

// '-' uses stdin and stdout; a pipe cannot be seeked, so the frame count
// stays 0 and decoding must not rely on it.
void test_pipes()
{
#if !defined(_WIN32)
    Source src;
    src.make(32, 24, 4, 2);
    const std::string input = src.y4m(canonical_header(32, 24));
    CHECK(write_file(path("in.y4m"), input));
    const std::string bin = std::string("\"" LIGHTHAAR_BIN "\" ");
    const std::string log = quoted("pipe_log.txt");
    int status = shell(bin + "encode -q 0 - - < " + quoted("in.y4m") + " | cat > " + quoted("pipe.ivf") + " 2> " + log);
    std::string out;
    read_file(path("pipe_log.txt"), &out);
    CHECK_MSG(status == 0, "%s", out.c_str());
    CHECK_MSG(ivf_frame_count(path("pipe.ivf")) == 0, "frame count written on a pipe");
    status = shell(bin + "decode - - < " + quoted("pipe.ivf") + " | cat > " + quoted("pipe.y4m") + " 2> " + log);
    read_file(path("pipe_log.txt"), &out);
    CHECK_MSG(status == 0, "%s", out.c_str());
    std::string decoded;
    CHECK(read_file(path("pipe.y4m"), &decoded));
    CHECK(decoded == input);
#endif
}

void test_errors()
{
    std::string out;
    CHECK(write_file(path("junk.y4m"), "hello\n"));
    CHECK(run_tool("encode " + quoted("junk.y4m") + " " + quoted("out.ivf"), &out) != 0);
    CHECK(out.find("YUV4MPEG2") != std::string::npos);
    CHECK(write_file(path("junk.y4m"), "YUV4MPEG2 W64 H48 F25:1 C444\n"));
    CHECK(run_tool("encode " + quoted("junk.y4m") + " " + quoted("out.ivf"), &out) != 0);
    CHECK(out.find("4:2:0") != std::string::npos);

    std::string ivf(64, 'x');
    CHECK(write_file(path("garbage.ivf"), ivf));
    CHECK(run_tool("info " + quoted("garbage.ivf"), &out) != 0);
    CHECK(run_tool("decode " + quoted("garbage.ivf") + " " + quoted("out.y4m"), &out) != 0);

    Source src;
    src.make(32, 24, 3, 1);
    CHECK(write_file(path("in.y4m"), src.y4m(canonical_header(32, 24))));
    CHECK(run_tool("encode -q 0 " + quoted("in.y4m") + " " + quoted("out.ivf"), &out) == 0);
    CHECK(read_file(path("out.ivf"), &ivf));
    ivf.resize(ivf.size() / 2);
    CHECK(write_file(path("truncated.ivf"), ivf));
    CHECK(run_tool("decode " + quoted("truncated.ivf") + " " + quoted("out.y4m"), &out) != 0);
    CHECK(out.find("truncated") != std::string::npos);

    CHECK(run_tool("encode " + quoted("does_not_exist.y4m") + " " + quoted("out.ivf"), &out) != 0);
    CHECK(run_tool("encode -q 300 " + quoted("in.y4m") + " " + quoted("out.ivf"), &out) != 0);
    CHECK(run_tool("encode -g 0 " + quoted("in.y4m") + " " + quoted("out.ivf"), &out) != 0);
    CHECK(run_tool("encode", &out) != 0);
    CHECK(run_tool("frobnicate", &out) != 0);
    CHECK(run_tool("--help", &out) == 0);
    CHECK(out.find("usage") != std::string::npos);
}

// -q, -g, -t and --psnr do nothing outside encode: they are refused as a
// usage error (exit code 2), before any file is opened.
void test_encode_only_options()
{
    const char* const options[][2] = {{"-q 8", "'-q'"}, {"-g 4", "'-g'"}, {"-t 6", "'-t'"}, {"--psnr", "'--psnr'"},
                                      {"--ssim", "'--ssim'"}};
    for (const auto& option : options) {
        std::string out;
        int status = run_tool(std::string("decode ") + option[0] + " " + quoted("none.ivf") + " " + quoted("out.y4m"), &out);
        CHECK_MSG(exit_code(status) == 2, "decode %s: exit code %d", option[0], exit_code(status));
        CHECK_MSG(out.find("only accepted by encode") != std::string::npos, "decode %s: %s", option[0], out.c_str());
        CHECK_MSG(out.find(option[1]) != std::string::npos, "decode %s: %s", option[0], out.c_str());
        status = run_tool(std::string("info ") + option[0] + " " + quoted("none.ivf"), &out);
        CHECK_MSG(exit_code(status) == 2, "info %s: exit code %d", option[0], exit_code(status));
        CHECK_MSG(out.find("only accepted by encode") != std::string::npos, "info %s: %s", option[0], out.c_str());
    }
    // For comparison: a missing file is an ordinary error, exit code 1.
    std::string out;
    CHECK(exit_code(run_tool("decode " + quoted("none.ivf") + " " + quoted("out.y4m"), &out)) == 1);
    CHECK(exit_code(run_tool("info " + quoted("none.ivf"), &out)) == 1);
}

// A forged IVF file: the packets announce another picture size than the
// header (the first packet announces 16000x16000 to make the decoder
// allocate 1.6 GB). decode refuses it before decoding anything.
void test_forged_picture_size()
{
    Source src;
    src.make(32, 24, 3, 2);
    CHECK(write_file(path("in.y4m"), src.y4m(canonical_header(32, 24))));
    std::string out;
    CHECK(run_tool("encode -q 0 " + quoted("in.y4m") + " " + quoted("honest.ivf"), &out) == 0);
    std::string ivf;
    CHECK(read_file(path("honest.ivf"), &ivf));
    CHECK_MSG(ivf.size() > 32 + 12 + 10, "%zu bytes", ivf.size());

    const int forged[][2] = {{16000, 16000}, {32, 25}, {31, 24}};
    for (const auto& dims : forged) {
        std::string data = ivf;
        uint8_t* packet = reinterpret_cast<uint8_t*>(&data[44]);   // IVF header, then frame header
        put_le16(packet + 4, uint16_t(dims[0]));
        put_le16(packet + 6, uint16_t(dims[1]));
        CHECK(write_file(path("forged.ivf"), data));
        const int status = run_tool("decode " + quoted("forged.ivf") + " " + quoted("out.y4m"), &out);
        CHECK_MSG(status != 0, "%dx%d accepted", dims[0], dims[1]);
        const std::string expected = "frame 0: picture size " + std::to_string(dims[0]) + "x" +
                                     std::to_string(dims[1]) + " differs from the IVF header";
        CHECK_MSG(out.find(expected) != std::string::npos, "%dx%d: %s", dims[0], dims[1], out.c_str());
    }
    // The unmodified file still decodes.
    CHECK(run_tool("decode " + quoted("honest.ivf") + " " + quoted("out.y4m"), &out) == 0);
}

} // namespace

int main(int argc, char** argv)
{
    if (argc != 2) {
        std::fprintf(stderr, "usage: test_tool DIRECTORY\n");
        return EXIT_FAILURE;
    }
    g_dir = argv[1];
    test_lossless_round_trip();
    test_other_header();
    test_lossy();
    test_pipes();
    test_errors();
    test_encode_only_options();
    test_forged_picture_size();
    return test_result("test_tool");
}
