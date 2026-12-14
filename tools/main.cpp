// LightHaar - MIT licence, see LICENSE.
//
// lighthaar: encode a Y4M stream into IVF, decode IVF back to Y4M, or
// describe an IVF file.
//
//     lighthaar encode [-q QUANT] [-g INTRA_PERIOD] [-t TILE_SHIFT] [--psnr] [--ssim] IN.y4m OUT.ivf
//     lighthaar decode IN.ivf OUT.y4m
//     lighthaar info IN.ivf
//
// A file name '-' means stdin or stdout. Statistics go to stderr, so that
// stdout only ever carries a stream.
#include "ivf.h"
#include "y4m.h"

#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <new>
#include <string>
#include <vector>

#if defined(_WIN32)
#include <fcntl.h>
#include <io.h>
#endif

namespace {

const char* kProgram = "lighthaar";

// The codec objects are released on every exit path, including the errors.
using EncoderPtr = std::unique_ptr<lh_encoder, decltype(&lh_encoder_destroy)>;
using DecoderPtr = std::unique_ptr<lh_decoder, decltype(&lh_decoder_destroy)>;

void print_usage(FILE* out)
{
    std::fprintf(out,
                 "usage: %s encode [-q QUANT] [-g INTRA_PERIOD] [-t TILE_SHIFT] [--psnr] [--ssim] IN.y4m OUT.ivf\n"
                 "       %s decode IN.ivf OUT.y4m\n"
                 "       %s info IN.ivf\n"
                 "\n"
                 "  -q QUANT         quantiser step, 0 (lossless) to 255, default 8\n"
                 "  -g INTRA_PERIOD  one key frame every N frames, default 12\n"
                 "  -t TILE_SHIFT    log2 of the tile size, 4..8 (6 = 64x64), 0 = full frame, default 6\n"
                 "  --psnr           print the mean PSNR of the encoded pictures\n"
                 "  --ssim           print the mean SSIM of the luma plane (8x8 windows)\n"
                 "  -                read stdin, or write stdout\n"
                 "  -h, --help       show this help\n"
                 "\n"
                 "  -q, -g, -t, --psnr and --ssim are only accepted by encode.\n",
                 kProgram, kProgram, kProgram);
}

int fail(const std::string& message)
{
    std::fprintf(stderr, "%s: %s\n", kProgram, message.c_str());
    return 1;
}

int fail(const std::string& path, const std::string& message)
{
    return fail(path + ": " + message);
}

// A stdio stream, either an opened file or stdin/stdout, in binary mode.
class FileStream {
public:
    bool open(const std::string& path, bool write, std::string* error)
    {
        if (path == "-") {
            stream_ = write ? stdout : stdin;
        } else {
            stream_ = std::fopen(path.c_str(), write ? "wb" : "rb");
            if (!stream_) {
                *error = "cannot open the file";
                return false;
            }
            owned_ = true;
        }
        set_binary(stream_);
        return true;
    }

    // Reports a failed flush or close (full disk, closed pipe).
    bool close(std::string* error)
    {
        if (!stream_) return true;
        const bool ok = owned_ ? std::fclose(stream_) == 0 : std::fflush(stream_) == 0;
        stream_ = nullptr;
        if (!ok) {
            *error = "write error";
            return false;
        }
        return true;
    }

    ~FileStream()
    {
        if (owned_ && stream_) std::fclose(stream_);
    }

    FileStream() = default;
    FileStream(const FileStream&) = delete;
    FileStream& operator=(const FileStream&) = delete;

    FILE* get() const { return stream_; }

private:
    static void set_binary(FILE* stream)
    {
#if defined(_WIN32)
        _setmode(_fileno(stream), _O_BINARY);
#else
        (void)stream;
#endif
    }

    FILE* stream_ = nullptr;
    bool owned_ = false;
};

struct Options {
    std::string command;
    std::string input, output;
    int quant = 8;
    int intra_period = 12;
    int tile_shift = 6;
    bool psnr = false;
    bool ssim = false;
    bool help = false;
};

bool parse_int(const char* text, int lo, int hi, int& value)
{
    char* end = nullptr;
    errno = 0;
    const long v = std::strtol(text, &end, 10);
    if (errno != 0 || end == text || *end != '\0' || v < lo || v > hi) return false;
    value = int(v);
    return true;
}

// Returns false on a usage error, with the reason in `error` unless help
// was requested.
bool parse_options(int argc, char** argv, Options* opt, std::string* error)
{
    if (argc < 2) return false;
    opt->command = argv[1];
    if (opt->command == "-h" || opt->command == "--help") {
        opt->help = true;
        return true;
    }
    const bool encode = opt->command == "encode";
    const bool decode = opt->command == "decode";
    if (!encode && !decode && opt->command != "info") {
        *error = "unknown command '" + opt->command + "'";
        return false;
    }

    std::vector<std::string> files;
    for (int i = 2; i < argc; ++i) {
        const std::string arg = argv[i];
        const bool encode_option = arg == "-q" || arg == "-g" || arg == "-t" || arg == "--psnr" || arg == "--ssim";
        if (encode_option && !encode) {
            *error = "option '" + arg + "' is only accepted by encode";
            return false;
        }
        if (arg == "--psnr") {
            opt->psnr = true;
        } else if (arg == "--ssim") {
            opt->ssim = true;
        } else if (encode_option) { // -q, -g or -t: they take a value
            if (++i == argc) {
                *error = "option " + arg + " needs a value";
                return false;
            }
            const bool is_quant = arg == "-q";
            const bool is_tile = arg == "-t";
            int* value = is_quant ? &opt->quant : is_tile ? &opt->tile_shift : &opt->intra_period;
            const int lo = is_quant ? 0 : is_tile ? 0 : 1;
            const int hi = is_quant ? 255 : is_tile ? 8 : 2147483647;
            if (!parse_int(argv[i], lo, hi, *value)) {
                *error = "invalid value for option " + arg + ": '" + argv[i] + "'";
                return false;
            }
        } else if (arg == "-h" || arg == "--help") {
            opt->help = true;
            return true;
        } else if (arg.size() > 1 && arg[0] == '-') {
            *error = "unknown option '" + arg + "'";
            return false;
        } else {
            files.push_back(arg);
        }
    }
    const size_t wanted = opt->command == "info" ? 1 : 2;
    if (files.size() != wanted) {
        *error = opt->command + " expects " + std::to_string(wanted) + " file argument(s)";
        return false;
    }
    opt->input = files[0];
    if (wanted == 2) opt->output = files[1];
    return true;
}

// Sum of squared errors per plane over all the frames: the mean PSNR is
// computed from the global MSE, so exact frames count for what they are.
struct Psnr {
    double sse[3] = {};
    uint64_t samples[3] = {};

    void add(const lh_picture& a, const lh_picture& b)
    {
        for (int p = 0; p < 3; ++p) {
            const int w = p ? (a.width + 1) / 2 : a.width;
            const int h = p ? (a.height + 1) / 2 : a.height;
            for (int y = 0; y < h; ++y) {
                const uint8_t* pa = a.plane[p] + size_t(y) * size_t(a.stride[p]);
                const uint8_t* pb = b.plane[p] + size_t(y) * size_t(b.stride[p]);
                for (int x = 0; x < w; ++x) {
                    const int d = int(pa[x]) - int(pb[x]);
                    sse[p] += double(d * d);
                }
                samples[p] += uint64_t(w);
            }
        }
    }

    // PSNR in dB, or infinity for identical planes.
    double value(int p) const
    {
        if (sse[p] == 0.0) return HUGE_VAL;
        return 10.0 * std::log10(255.0 * 255.0 * double(samples[p]) / sse[p]);
    }
};

void print_psnr(const Psnr& psnr)
{
    static const char* const kPlanes[3] = {"Y", "U", "V"};
    std::fprintf(stderr, "PSNR (mean):");
    for (int p = 0; p < 3; ++p) {
        const double v = psnr.value(p);
        if (std::isinf(v)) std::fprintf(stderr, "  %s inf", kPlanes[p]);
        else std::fprintf(stderr, "  %s %.2f dB", kPlanes[p], v);
    }
    std::fprintf(stderr, "\n");
}

// Mean SSIM of the luma plane, sliding uniform 8x8 windows (Wang et al. 2004,
// C1 = (0.01*255)^2, C2 = (0.03*255)^2). Pictures smaller than 8x8 use a
// single window over the whole plane. Exact frames give 1.
struct Ssim {
    static constexpr int kWin = 8;
    static constexpr double kC1 = 0.01 * 0.01 * 255.0 * 255.0;
    static constexpr double kC2 = 0.03 * 0.03 * 255.0 * 255.0;

    double sum = 0.0;
    uint64_t windows = 0;

    void add(const lh_picture& a, const lh_picture& b)
    {
        const int w = a.width, h = a.height;
        const int win = std::min(kWin, std::min(w, h));
        const int n = win * win;
        for (int y0 = 0; y0 + win <= h; ++y0)
            for (int x0 = 0; x0 + win <= w; ++x0) {
                double sa = 0.0, sb = 0.0;
                for (int y = 0; y < win; ++y) {
                    const uint8_t* pa = a.plane[0] + size_t(y0 + y) * size_t(a.stride[0]) + x0;
                    const uint8_t* pb = b.plane[0] + size_t(y0 + y) * size_t(b.stride[0]) + x0;
                    for (int x = 0; x < win; ++x) {
                        sa += pa[x];
                        sb += pb[x];
                    }
                }
                const double ma = sa / n, mb = sb / n;
                double saa = 0.0, sbb = 0.0, sab = 0.0;
                for (int y = 0; y < win; ++y) {
                    const uint8_t* pa = a.plane[0] + size_t(y0 + y) * size_t(a.stride[0]) + x0;
                    const uint8_t* pb = b.plane[0] + size_t(y0 + y) * size_t(b.stride[0]) + x0;
                    for (int x = 0; x < win; ++x) {
                        const double da = pa[x] - ma, db = pb[x] - mb;
                        saa += da * da;
                        sbb += db * db;
                        sab += da * db;
                    }
                }
                const double va = saa / n, vb = sbb / n, cov = sab / n;
                sum += ((2.0 * ma * mb + kC1) * (2.0 * cov + kC2)) /
                       ((ma * ma + mb * mb + kC1) * (va + vb + kC2));
                ++windows;
            }
    }

    double value() const { return windows ? sum / double(windows) : 1.0; }
};

void print_ssim(const Ssim& ssim)
{
    std::fprintf(stderr, "SSIM (mean): Y %.4f\n", ssim.value());
}

double bits_per_pixel(uint64_t bytes, uint64_t frames, int width, int height)
{
    if (frames == 0) return 0.0;
    return double(bytes) * 8.0 / (double(frames) * double(width) * double(height));
}

int cmd_encode(const Options& opt)
{
    FileStream in, out;
    std::string error;
    if (!in.open(opt.input, false, &error)) return fail(opt.input, error);
    lh::Y4mReader reader;
    if (!reader.open(in.get(), &error)) return fail(opt.input, error);
    const lh::Y4mHeader& y4m = reader.header();

    lh_encoder_config config;
    lh_encoder_config_default(&config);
    config.width = y4m.width;
    config.height = y4m.height;
    config.quant = opt.quant;
    config.intra_period = opt.intra_period;
    config.tile_shift = opt.tile_shift;
    lh_encoder* raw_encoder = nullptr;
    lh_status status = lh_encoder_create(&config, &raw_encoder);
    if (status != LH_OK) return fail(lh_status_string(status));
    const EncoderPtr encoder(raw_encoder, lh_encoder_destroy);
    std::vector<uint8_t> packet(lh_encoder_max_packet_size(encoder.get()));

    // The IVF timebase is the Y4M frame rate num:den seen the other way
    // around: a frame lasts den / num seconds, i.e. den ticks of 1 / num second.
    lh::IvfWriter writer;
    const lh::IvfHeader ivf = {y4m.width, y4m.height, y4m.fps_num, y4m.fps_den};
    if (!out.open(opt.output, true, &error)) return fail(opt.output, error);
    if (!writer.open(out.get(), ivf, &error)) return fail(opt.output, error);

    Psnr psnr;
    Ssim ssim;
    uint64_t bytes = 0;
    uint32_t frames = 0;
    lh_picture picture, reconstruction;
    const auto start = std::chrono::steady_clock::now();
    for (;;) {
        const lh::StreamResult result = reader.read_frame(&picture, &error);
        if (result == lh::StreamResult::Error) return fail(opt.input, error);
        if (result == lh::StreamResult::End) break;
        size_t size = 0;
        status = lh_encode(encoder.get(), &picture, 0, packet.data(), packet.size(), &size, nullptr);
        if (status != LH_OK) return fail("frame " + std::to_string(frames) + ": " + lh_status_string(status));
        if (!writer.write_frame(packet.data(), size, &error)) return fail(opt.output, error);
        if (opt.psnr || opt.ssim) {
            lh_encoder_reconstruction(encoder.get(), &reconstruction);
            if (opt.psnr) psnr.add(picture, reconstruction);
            if (opt.ssim) ssim.add(picture, reconstruction);
        }
        bytes += size;
        ++frames;
    }
    const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    if (!writer.finish(&error)) return fail(opt.output, error);
    if (!out.close(&error)) return fail(opt.output, error);
    in.close(&error);

    if (opt.psnr) print_psnr(psnr);
    if (opt.ssim) print_ssim(ssim);
    const double fps = seconds > 0.0 ? double(frames) / seconds : 0.0;
    std::fprintf(stderr, "encoded %u frames, %llu bytes, %.3f bits/pixel, %.1f frames/s\n", frames,
                 static_cast<unsigned long long>(bytes), bits_per_pixel(bytes, frames, ivf.width, ivf.height), fps);
    return 0;
}

int cmd_decode(const Options& opt)
{
    FileStream in, out;
    std::string error;
    if (!in.open(opt.input, false, &error)) return fail(opt.input, error);
    lh::IvfReader reader;
    if (!reader.open(in.get(), &error)) return fail(opt.input, error);
    const lh::IvfHeader& ivf = reader.header();

    lh_decoder* raw_decoder = nullptr;
    lh_status status = lh_decoder_create(&raw_decoder);
    if (status != LH_OK) return fail(lh_status_string(status));
    const DecoderPtr decoder(raw_decoder, lh_decoder_destroy);
    // Never allocate more than the IVF header announces: a packet claiming a
    // larger picture is refused below, this is the safety net behind it.
    status = lh_decoder_set_max_size(decoder.get(), ivf.width, ivf.height);
    if (status != LH_OK) return fail(lh_status_string(status));

    lh::Y4mHeader y4m;
    y4m.width = ivf.width;
    y4m.height = ivf.height;
    y4m.fps_num = ivf.timebase_den;
    y4m.fps_den = ivf.timebase_num;
    lh::Y4mWriter writer;
    if (!out.open(opt.output, true, &error)) return fail(opt.output, error);
    if (!writer.open(out.get(), y4m, &error)) return fail(opt.output, error);

    std::vector<uint8_t> packet;
    lh_picture picture;
    uint32_t frames = 0;
    for (;;) {
        const lh::StreamResult result = reader.read_frame(&packet, nullptr, &error);
        if (result == lh::StreamResult::Error) return fail(opt.input, error);
        if (result == lh::StreamResult::End) break;
        int width = 0, height = 0;
        status = lh_packet_info(packet.data(), packet.size(), &width, &height, nullptr);
        if (status != LH_OK) return fail("frame " + std::to_string(frames) + ": " + lh_status_string(status));
        if (width != ivf.width || height != ivf.height)
            return fail("frame " + std::to_string(frames) + ": picture size " + std::to_string(width) + "x" +
                        std::to_string(height) + " differs from the IVF header");
        status = lh_decode(decoder.get(), packet.data(), packet.size(), &picture);
        if (status != LH_OK) return fail("frame " + std::to_string(frames) + ": " + lh_status_string(status));
        if (!writer.write_frame(picture, &error)) return fail(opt.output, error);
        ++frames;
    }
    if (!out.close(&error)) return fail(opt.output, error);
    in.close(&error);
    std::fprintf(stderr, "decoded %u frames, %dx%d\n", frames, ivf.width, ivf.height);
    return 0;
}

int cmd_info(const Options& opt)
{
    FileStream in;
    std::string error;
    if (!in.open(opt.input, false, &error)) return fail(opt.input, error);
    lh::IvfReader reader;
    if (!reader.open(in.get(), &error)) return fail(opt.input, error);
    const lh::IvfHeader& ivf = reader.header();

    std::vector<uint8_t> packet;
    uint64_t bytes = 0;
    uint32_t frames = 0, key_frames = 0;
    for (;;) {
        const lh::StreamResult result = reader.read_frame(&packet, nullptr, &error);
        if (result == lh::StreamResult::Error) return fail(opt.input, error);
        if (result == lh::StreamResult::End) break;
        int width = 0, height = 0, key = 0;
        const lh_status status = lh_packet_info(packet.data(), packet.size(), &width, &height, &key);
        if (status != LH_OK) return fail("frame " + std::to_string(frames) + ": " + lh_status_string(status));
        bytes += packet.size();
        key_frames += key ? 1u : 0u;
        ++frames;
    }
    in.close(&error);

    const uint64_t total = reader.header_size() + uint64_t(frames) * lh::kIvfFrameHeaderSize + bytes;
    const double fps = double(ivf.timebase_den) / double(ivf.timebase_num);
    std::printf("picture:  %dx%d\n", ivf.width, ivf.height);
    std::printf("rate:     %u/%u frames/s\n", ivf.timebase_den, ivf.timebase_num);
    std::printf("frames:   %u (%u key frames)\n", frames, key_frames);
    std::printf("size:     %llu bytes\n", static_cast<unsigned long long>(total));
    std::printf("average:  %.3f bits/pixel, %.1f kbit/s\n",
                bits_per_pixel(bytes, frames, ivf.width, ivf.height), double(bytes) * 8.0 * fps / 1000.0);
    return 0;
}

} // namespace

int main(int argc, char** argv)
{
    Options options;
    std::string error;
    if (!parse_options(argc, argv, &options, &error)) {
        if (!error.empty()) std::fprintf(stderr, "%s: %s\n", kProgram, error.c_str());
        print_usage(stderr);
        return 2;
    }
    if (options.help) {
        print_usage(stdout);
        return 0;
    }
    try {
        if (options.command == "encode") return cmd_encode(options);
        if (options.command == "decode") return cmd_decode(options);
        return cmd_info(options);
    } catch (const std::bad_alloc&) {
        return fail("out of memory");
    }
}
