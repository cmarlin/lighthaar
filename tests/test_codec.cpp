// LightHaar - MIT licence, see LICENSE.
#include "check.h"
#include "lighthaar/lighthaar.h"

#include <cmath>
#include <cstring>
#include <vector>

namespace {

// Synthetic I420 sequence: smooth gradient, textured area, a moving
// rectangle and some noise. `pad` adds bytes at the end of each row.
struct Sequence {
    int w, h, pad;
    std::vector<uint8_t> plane[3];
    int stride[3];

    Sequence(int w_, int h_, int pad_ = 0) : w(w_), h(h_), pad(pad_)
    {
        for (int p = 0; p < 3; ++p) {
            stride[p] = (p ? (w + 1) / 2 : w) + pad;
            plane[p].assign(size_t(stride[p]) * (p ? (h + 1) / 2 : h), 0xEE);
        }
    }

    void make_frame(int t, Rng& rng, int noise)
    {
        for (int p = 0; p < 3; ++p) {
            const int pw = p ? (w + 1) / 2 : w, ph = p ? (h + 1) / 2 : h;
            const int scale = p ? 2 : 1;
            for (int y = 0; y < ph; ++y)
                for (int x = 0; x < pw; ++x) {
                    const int X = x * scale, Y = y * scale;
                    int v = 40 + (X * 120) / std::max(1, w) + (Y * 60) / std::max(1, h);
                    if (X > w / 2) v += int(30 * std::sin(X * 0.7) * std::cos(Y * 0.4));
                    const int rx = (t * 3) % std::max(1, w), ry = h / 4;
                    if (X >= rx && X < rx + w / 5 && Y >= ry && Y < ry + h / 3) v = p ? 90 : 220;
                    if (noise) v += rng.range(-noise, noise);
                    plane[p][size_t(y) * stride[p] + x] = uint8_t(std::min(255, std::max(0, v)));
                }
        }
    }

    lh_picture picture() const
    {
        lh_picture pic;
        pic.width = w;
        pic.height = h;
        for (int p = 0; p < 3; ++p) {
            pic.plane[p] = plane[p].data();
            pic.stride[p] = stride[p];
        }
        return pic;
    }
};

bool same_picture(const lh_picture& a, const lh_picture& b)
{
    if (a.width != b.width || a.height != b.height) return false;
    for (int p = 0; p < 3; ++p) {
        const int pw = p ? (a.width + 1) / 2 : a.width, ph = p ? (a.height + 1) / 2 : a.height;
        for (int y = 0; y < ph; ++y)
            if (std::memcmp(a.plane[p] + size_t(y) * a.stride[p], b.plane[p] + size_t(y) * b.stride[p], size_t(pw)))
                return false;
    }
    return true;
}

double psnr_y(const lh_picture& a, const lh_picture& b)
{
    double se = 0;
    for (int y = 0; y < a.height; ++y)
        for (int x = 0; x < a.width; ++x) {
            const int d = a.plane[0][size_t(y) * a.stride[0] + x] - b.plane[0][size_t(y) * b.stride[0] + x];
            se += d * d;
        }
    const double mse = se / (double(a.width) * a.height);
    return mse > 0 ? 10 * std::log10(255.0 * 255.0 / mse) : 99.0;
}

struct RunResult {
    double min_psnr = 99, avg_psnr = 0;
    size_t bytes = 0;
    bool decoder_matches_encoder = true;
    bool ok = true;
};

RunResult run(int w, int h, int quant, int intra_period, int frames, int noise, int pad = 0,
              int tile_shift = 6)
{
    RunResult r;
    lh_encoder_config cfg;
    lh_encoder_config_default(&cfg);
    cfg.width = w;
    cfg.height = h;
    cfg.quant = quant;
    cfg.intra_period = intra_period;
    cfg.tile_shift = tile_shift;
    lh_encoder* enc = nullptr;
    lh_decoder* dec = nullptr;
    if (lh_encoder_create(&cfg, &enc) != LH_OK || lh_decoder_create(&dec) != LH_OK) {
        r.ok = false;
        return r;
    }
    std::vector<uint8_t> packet(lh_encoder_max_packet_size(enc));
    Sequence seq(w, h, pad);
    Rng rng(uint32_t(w * 31 + h));
    for (int t = 0; t < frames; ++t) {
        seq.make_frame(t, rng, noise);
        const lh_picture in = seq.picture();
        size_t size = 0;
        int key = 0;
        if (lh_encode(enc, &in, 0, packet.data(), packet.size(), &size, &key) != LH_OK) r.ok = false;
        if (size > packet.size()) r.ok = false;
        r.bytes += size;
        CHECK_MSG(key == (t % intra_period == 0) || key, "frame %d key flag", t);

        lh_picture out, recon;
        if (lh_decode(dec, packet.data(), size, &out) != LH_OK) {
            r.ok = false;
            break;
        }
        lh_encoder_reconstruction(enc, &recon);
        if (!same_picture(out, recon)) r.decoder_matches_encoder = false;
        const double p = psnr_y(in, out);
        r.min_psnr = std::min(r.min_psnr, p);
        r.avg_psnr += p / frames;
    }
    lh_encoder_destroy(enc);
    lh_decoder_destroy(dec);
    return r;
}

void test_lossless()
{
    const int sizes[][2] = {{1, 1}, {2, 3}, {3, 2}, {17, 9}, {16, 16}, {64, 48}, {176, 144}, {33, 70}};
    for (const auto& s : sizes) {
        for (int pad : {0, 5}) {
            const RunResult r = run(s[0], s[1], 0, 3, 7, 4, pad);
            CHECK_MSG(r.ok, "%dx%d", s[0], s[1]);
            CHECK_MSG(r.min_psnr == 99.0, "%dx%d not lossless: %.2f dB", s[0], s[1], r.min_psnr);
            CHECK_MSG(r.decoder_matches_encoder, "%dx%d", s[0], s[1]);
        }
    }
}

void test_lossy()
{
    double prev_psnr = 1e9;
    size_t prev_bytes = size_t(-1);
    for (int quant : {1, 2, 4, 8, 16, 32, 64}) {
        const RunResult r = run(176, 144, quant, 12, 24, 2);
        std::printf("  quant %2d: %7zu bytes, PSNR-Y avg %.2f dB, min %.2f dB\n", quant, r.bytes,
                    r.avg_psnr, r.min_psnr);
        CHECK(r.ok);
        CHECK_MSG(r.decoder_matches_encoder, "quant %d: decoder drifts from encoder", quant);
        CHECK_MSG(r.avg_psnr <= prev_psnr + 0.01, "quant %d: PSNR should not increase", quant);
        CHECK_MSG(r.bytes < prev_bytes, "quant %d: size should decrease", quant);
        prev_psnr = r.avg_psnr;
        prev_bytes = r.bytes;
        if (quant <= 4) CHECK_MSG(r.min_psnr > 38.0, "quant %d: %.2f dB", quant, r.min_psnr);
        if (quant <= 16) CHECK_MSG(r.min_psnr > 30.0, "quant %d: %.2f dB", quant, r.min_psnr);
    }
    // Odd sizes, inter frames, no drift.
    const RunResult r = run(99, 51, 12, 5, 11, 3);
    CHECK(r.ok && r.decoder_matches_encoder);
}

// Pure noise does not compress: the raw fallback must kick in, keep the
// packet within the announced bound and stay exact.
void test_raw_fallback()
{
    lh_encoder_config cfg;
    lh_encoder_config_default(&cfg);
    cfg.width = 40;
    cfg.height = 30;
    cfg.quant = 0;
    lh_encoder* enc = nullptr;
    lh_decoder* dec = nullptr;
    CHECK(lh_encoder_create(&cfg, &enc) == LH_OK);
    CHECK(lh_decoder_create(&dec) == LH_OK);
    Sequence seq(40, 30);
    Rng rng(5);
    for (auto& pl : seq.plane)
        for (auto& v : pl) v = uint8_t(rng.next());
    std::vector<uint8_t> packet(lh_encoder_max_packet_size(enc));
    const lh_picture in = seq.picture();
    size_t size = 0;
    int key = 0;
    CHECK(lh_encode(enc, &in, 0, packet.data(), packet.size(), &size, &key) == LH_OK);
    CHECK(size == packet.size() && key);
    lh_picture out;
    CHECK(lh_decode(dec, packet.data(), size, &out) == LH_OK);
    CHECK(same_picture(in, out));
    lh_encoder_destroy(enc);
    lh_decoder_destroy(dec);
}

void test_errors()
{
    lh_encoder_config cfg;
    lh_encoder_config_default(&cfg);
    lh_encoder* enc = nullptr;
    CHECK(lh_encoder_create(&cfg, &enc) == LH_ERR_INVALID_ARGUMENT); // no size
    cfg.width = 64;
    cfg.height = 48;
    cfg.quant = 300;
    CHECK(lh_encoder_create(&cfg, &enc) == LH_ERR_INVALID_ARGUMENT);
    cfg.quant = 8;
    cfg.intra_period = 4;
    CHECK(lh_encoder_create(&cfg, &enc) == LH_OK);

    Sequence seq(64, 48);
    Rng rng(3);
    seq.make_frame(0, rng, 2);
    lh_picture in = seq.picture();
    std::vector<uint8_t> packets[2];
    for (int t = 0; t < 2; ++t) {
        packets[t].resize(lh_encoder_max_packet_size(enc));
        size_t size = 0;
        // Too small a buffer fails without disturbing the encoder.
        CHECK(lh_encode(enc, &in, 0, packets[t].data(), 4, &size, nullptr) == LH_ERR_BUFFER_TOO_SMALL);
        CHECK(lh_encode(enc, &in, 0, packets[t].data(), packets[t].size(), &size, nullptr) == LH_OK);
        packets[t].resize(size);
        seq.make_frame(1, rng, 2);
        in = seq.picture();
    }
    lh_picture wrong = in;
    wrong.width = 63;
    size_t size = 0;
    std::vector<uint8_t> tmp(lh_encoder_max_packet_size(enc));
    CHECK(lh_encode(enc, &wrong, 0, tmp.data(), tmp.size(), &size, nullptr) == LH_ERR_INVALID_ARGUMENT);

    lh_decoder* dec = nullptr;
    CHECK(lh_decoder_create(&dec) == LH_OK);
    lh_picture out;
    int w = 0, h = 0, key = -1;
    CHECK(lh_packet_info(packets[1].data(), packets[1].size(), &w, &h, &key) == LH_OK);
    CHECK(w == 64 && h == 48 && key == 0);
    CHECK(lh_decode(dec, packets[1].data(), packets[1].size(), &out) == LH_ERR_NEED_KEYFRAME);
    std::vector<uint8_t> bad = packets[0];
    bad[0] = 'X';
    CHECK(lh_decode(dec, bad.data(), bad.size(), &out) == LH_ERR_CORRUPT_PACKET);
    bad = packets[0];
    bad[2] = 3; // newer version
    CHECK(lh_decode(dec, bad.data(), bad.size(), &out) == LH_ERR_UNSUPPORTED);
    bad = packets[0];
    bad[2] = 1; // older version
    CHECK(lh_decode(dec, bad.data(), bad.size(), &out) == LH_ERR_CORRUPT_PACKET);
    bad = packets[0];
    bad[9] = 3; // invalid tile shift
    CHECK(lh_decode(dec, bad.data(), bad.size(), &out) == LH_ERR_CORRUPT_PACKET);
    bad = packets[0];
    bad[10] = 0; // zero layers
    CHECK(lh_decode(dec, bad.data(), bad.size(), &out) == LH_ERR_CORRUPT_PACKET);
    bad = packets[0];
    bad[10] = 2; // reserved: more than one layer is not decoded yet
    CHECK(lh_decode(dec, bad.data(), bad.size(), &out) == LH_ERR_UNSUPPORTED);
    bad = packets[0];
    bad[11] = 1; // reserved byte must be 0
    CHECK(lh_decode(dec, bad.data(), bad.size(), &out) == LH_ERR_CORRUPT_PACKET);
    CHECK(lh_decode(dec, packets[0].data(), 9, &out) == LH_ERR_CORRUPT_PACKET);
    // A truncated packet is reported and leaves the reference untouched.
    CHECK(lh_decode(dec, packets[0].data(), packets[0].size(), &out) == LH_OK);
    CHECK(lh_decode(dec, packets[1].data(), packets[1].size() / 2, &out) == LH_ERR_CORRUPT_PACKET);
    CHECK(lh_decode(dec, packets[1].data(), packets[1].size(), &out) == LH_OK);
    lh_picture recon;
    lh_encoder_reconstruction(enc, &recon);
    CHECK(same_picture(out, recon));
    lh_encoder_destroy(enc);
    lh_decoder_destroy(dec);
}

// lh_decoder_set_max_size: a packet larger than the limit is refused with
// LH_ERR_TOO_LARGE, one of exactly the limit (or smaller) is accepted, the
// limit can be narrowed and widened again, invalid arguments leave it
// unchanged, and a refusal leaves the decoder's reference intact.
void test_decoder_max_size()
{
    lh_encoder_config cfg;
    lh_encoder_config_default(&cfg);
    cfg.width = 64;
    cfg.height = 48;
    cfg.intra_period = 2;
    lh_encoder* enc = nullptr;
    lh_encoder* small_enc = nullptr;
    lh_decoder* dec = nullptr;
    CHECK(lh_encoder_create(&cfg, &enc) == LH_OK);
    cfg.width = 32;
    cfg.height = 24;
    CHECK(lh_encoder_create(&cfg, &small_enc) == LH_OK);
    CHECK(lh_decoder_create(&dec) == LH_OK);

    Sequence seq(64, 48), small(32, 24);
    Rng rng(7);
    std::vector<uint8_t> buf(lh_encoder_max_packet_size(enc));
    std::vector<uint8_t> key, inter, smaller;
    for (int t = 0; t < 2; ++t) {
        seq.make_frame(t, rng, 2);
        const lh_picture in = seq.picture();
        size_t size = 0;
        CHECK(lh_encode(enc, &in, 0, buf.data(), buf.size(), &size, nullptr) == LH_OK);
        (t ? inter : key).assign(buf.begin(), buf.begin() + size);
    }
    small.make_frame(0, rng, 2);
    buf.resize(lh_encoder_max_packet_size(small_enc));
    size_t size = 0;
    const lh_picture small_in = small.picture();
    CHECK(lh_encode(small_enc, &small_in, 0, buf.data(), buf.size(), &size, nullptr) == LH_OK);
    smaller.assign(buf.begin(), buf.begin() + size);

    lh_picture out;
    // Default limit: LH_MAX_DIMENSION.
    CHECK(lh_decode(dec, key.data(), key.size(), &out) == LH_OK);
    CHECK(out.width == 64 && out.height == 48);
    CHECK(lh_decode(dec, inter.data(), inter.size(), &out) == LH_OK);
    CHECK(lh_decode(dec, smaller.data(), smaller.size(), &out) == LH_OK);
    CHECK(out.width == 32 && out.height == 24);

    CHECK(lh_decoder_set_max_size(dec, 64, 48) == LH_OK);
    CHECK(lh_decode(dec, key.data(), key.size(), &out) == LH_OK);
    CHECK(lh_decode(dec, inter.data(), inter.size(), &out) == LH_OK);
    CHECK(lh_decode(dec, smaller.data(), smaller.size(), &out) == LH_OK);

    // Narrower limit: the smaller picture still passes, the others do not.
    CHECK(lh_decoder_set_max_size(dec, 32, 24) == LH_OK);
    CHECK(lh_decode(dec, smaller.data(), smaller.size(), &out) == LH_OK);
    CHECK(lh_decode(dec, key.data(), key.size(), &out) == LH_ERR_TOO_LARGE);
    CHECK(lh_decode(dec, inter.data(), inter.size(), &out) == LH_ERR_TOO_LARGE);
    CHECK(lh_decoder_set_max_size(dec, 64, 24) == LH_OK);
    CHECK(lh_decode(dec, key.data(), key.size(), &out) == LH_ERR_TOO_LARGE);
    CHECK(lh_decoder_set_max_size(dec, 32, 48) == LH_OK);
    CHECK(lh_decode(dec, key.data(), key.size(), &out) == LH_ERR_TOO_LARGE);

    // Invalid arguments are refused and leave the limit (32x48) unchanged.
    CHECK(lh_decoder_set_max_size(nullptr, 64, 48) == LH_ERR_INVALID_ARGUMENT);
    const int bad[][2] = {{0, 48}, {64, 0}, {-1, 48}, {64, -1}, {LH_MAX_DIMENSION + 1, 48}, {64, LH_MAX_DIMENSION + 1}};
    for (const auto& d : bad)
        CHECK(lh_decoder_set_max_size(dec, d[0], d[1]) == LH_ERR_INVALID_ARGUMENT);
    CHECK(lh_decode(dec, key.data(), key.size(), &out) == LH_ERR_TOO_LARGE);
    CHECK(lh_decode(dec, smaller.data(), smaller.size(), &out) == LH_OK);
    CHECK(strcmp(lh_status_string(LH_ERR_TOO_LARGE), "unknown status") != 0);

    // Widened again: the sequence decodes and the reference survived the refusals.
    CHECK(lh_decoder_set_max_size(dec, LH_MAX_DIMENSION, LH_MAX_DIMENSION) == LH_OK);
    CHECK(lh_decode(dec, key.data(), key.size(), &out) == LH_OK);
    CHECK(lh_decode(dec, inter.data(), inter.size(), &out) == LH_OK);
    lh_picture recon;
    lh_encoder_reconstruction(enc, &recon);
    CHECK(same_picture(out, recon));

    lh_encoder_destroy(enc);
    lh_encoder_destroy(small_enc);
    lh_decoder_destroy(dec);
}

// Random damage: the decoder may return an error or a damaged picture, but
// must never crash or read out of bounds (run with -DLH_SANITIZE=ON).
void test_fuzz()
{
    lh_encoder_config cfg;
    lh_encoder_config_default(&cfg);
    cfg.width = 48;
    cfg.height = 36;
    cfg.intra_period = 3;
    lh_encoder* enc = nullptr;
    CHECK(lh_encoder_create(&cfg, &enc) == LH_OK);
    Sequence seq(48, 36);
    Rng rng(11);
    std::vector<std::vector<uint8_t>> packets;
    for (int t = 0; t < 6; ++t) {
        seq.make_frame(t, rng, 3);
        const lh_picture in = seq.picture();
        std::vector<uint8_t> p(lh_encoder_max_packet_size(enc));
        size_t size = 0;
        CHECK(lh_encode(enc, &in, 0, p.data(), p.size(), &size, nullptr) == LH_OK);
        p.resize(size);
        packets.push_back(p);
    }
    lh_encoder_destroy(enc);

    lh_decoder* dec = nullptr;
    CHECK(lh_decoder_create(&dec) == LH_OK);
    lh_picture out;
    for (int iter = 0; iter < 3000; ++iter) {
        std::vector<uint8_t> p = packets[size_t(rng.range(0, int(packets.size()) - 1))];
        const int mode = rng.range(0, 3);
        if (mode == 0) {
            p.resize(size_t(rng.range(0, int(p.size()))));
        } else if (mode == 1) {
            for (int k = rng.range(1, 8); k > 0; --k) p[size_t(rng.range(10, int(p.size()) - 1))] ^= uint8_t(1u << rng.range(0, 7));
        } else if (mode == 2) {
            for (size_t k = 10; k < p.size(); ++k) p[k] = uint8_t(rng.next());
        } else {
            p[size_t(rng.range(0, 11))] = uint8_t(rng.next()); // header damage (may ask for a huge size)
            if (p[4] | p[5] << 8) p[5] &= 0x01;                 // keep allocations reasonable
            p[7] &= 0x01;
            if (p[10] > 1) p[10] = 1;                           // only 1 layer is decoded: no big alloc
        }
        p.shrink_to_fit();
        const lh_status st = lh_decode(dec, p.data(), p.size(), &out);
        CHECK_MSG(st == LH_OK || st == LH_ERR_CORRUPT_PACKET || st == LH_ERR_NEED_KEYFRAME || st == LH_ERR_UNSUPPORTED,
                  "iter %d mode %d: %s", iter, mode, lh_status_string(st));
    }
    lh_decoder_destroy(dec);
}

// Tiles: every tile is an independent unit (transform, quantisation, range
// coder stream). Lossless must be exact at any tile size and any picture
// size, lossy must not drift between encoder and decoder, and the tile size
// is announced in the packet header.
void test_tiles()
{
    for (int ts : {0, 4, 5, 6, 7, 8}) {
        for (const auto& s : {std::pair{64, 48}, {100, 70}, {33, 17}, {1, 1}}) {
            const RunResult r = run(s.first, s.second, 0, 3, 5, 4, 0, ts);
            CHECK_MSG(r.ok, "tile_shift %d %dx%d", ts, s.first, s.second);
            CHECK_MSG(r.min_psnr == 99.0, "tile_shift %d %dx%d not lossless: %.2f dB", ts, s.first,
                      s.second, r.min_psnr);
            CHECK_MSG(r.decoder_matches_encoder, "tile_shift %d %dx%d", ts, s.first, s.second);
        }
        const RunResult r = run(176, 144, 8, 6, 12, 2, 0, ts);
        CHECK_MSG(r.ok && r.decoder_matches_encoder, "tile_shift %d lossy", ts);
        CHECK_MSG(r.min_psnr > 30.0, "tile_shift %d: %.2f dB", ts, r.min_psnr);
    }

    // The tile shift travels in the header byte 9 and is validated.
    lh_encoder_config cfg;
    lh_encoder_config_default(&cfg);
    cfg.width = 64;
    cfg.height = 64;
    cfg.tile_shift = 9;
    lh_encoder* enc = nullptr;
    CHECK(lh_encoder_create(&cfg, &enc) == LH_ERR_INVALID_ARGUMENT);
    cfg.tile_shift = 6;
    CHECK(lh_encoder_create(&cfg, &enc) == LH_OK);
    Sequence seq(64, 64);
    Rng rng(17);
    seq.make_frame(0, rng, 2);
    const lh_picture in = seq.picture();
    std::vector<uint8_t> packet(lh_encoder_max_packet_size(enc));
    size_t size = 0;
    CHECK(lh_encode(enc, &in, 0, packet.data(), packet.size(), &size, nullptr) == LH_OK);
    CHECK(packet[9] == 6);
    CHECK(packet[10] == 1); // layers
    CHECK(packet[11] == 0); // reserved
    cfg.tile_shift = 6;
    cfg.layers = 2; // reserved, not coded yet
    lh_encoder* enc2 = nullptr;
    CHECK(lh_encoder_create(&cfg, &enc2) == LH_OK);
    CHECK(lh_encode(enc2, &in, 0, packet.data(), packet.size(), &size, nullptr) == LH_ERR_UNSUPPORTED);
    lh_encoder_destroy(enc2);
    lh_decoder* dec = nullptr;
    CHECK(lh_decoder_create(&dec) == LH_OK);
    lh_picture out;
    CHECK(lh_decode(dec, packet.data(), size, &out) == LH_OK);
    lh_encoder_destroy(enc);
    lh_decoder_destroy(dec);
}

} // namespace

int main()
{
    test_lossless();
    test_lossy();
    test_raw_fallback();
    test_errors();
    test_decoder_max_size();
    test_tiles();
    test_fuzz();
    return test_result("test_codec");
}
