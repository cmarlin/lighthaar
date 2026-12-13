// LightHaar - MIT licence, see LICENSE.
//
// Packet layout (little endian):
//   0  'L' 'H'      magic
//   2  u8           format version (1)
//   3  u8           flags: bit 0 inter frame, bit 1 raw (uncompressed) frame
//   4  u16          width
//   6  u16          height
//   8  u8           quantiser (0 = lossless)
//   9  u8           reserved, 0
//   10 payload      range coder stream (Y, U, V coefficients), or raw I420
//
// Intra frames code the picture, inter frames code the difference with the
// previous reconstructed picture. A frame whose coded size would exceed the
// raw size is stored raw, which bounds the packet size.
#include "lighthaar/lighthaar.h"

#include "coefcoder.h"
#include "rangecoder.h"
#include "wavelet.h"

#include <algorithm>
#include <cstring>
#include <new>
#include <vector>

namespace lh {
namespace {

constexpr size_t kHeaderSize = 10;
constexpr uint8_t kVersion = 1;
constexpr uint8_t kFlagInter = 1;
constexpr uint8_t kFlagRaw = 2;

struct Header {
    bool inter;
    bool raw;
    int width;
    int height;
    int quant;
};

void write_header(uint8_t* p, const Header& h)
{
    p[0] = 'L';
    p[1] = 'H';
    p[2] = kVersion;
    p[3] = uint8_t((h.inter ? kFlagInter : 0) | (h.raw ? kFlagRaw : 0));
    p[4] = uint8_t(h.width);
    p[5] = uint8_t(h.width >> 8);
    p[6] = uint8_t(h.height);
    p[7] = uint8_t(h.height >> 8);
    p[8] = uint8_t(h.quant);
    p[9] = 0;
}

lh_status read_header(const uint8_t* p, size_t size, Header* h)
{
    if (!p || size < kHeaderSize || p[0] != 'L' || p[1] != 'H') return LH_ERR_CORRUPT_PACKET;
    if (p[2] != kVersion) return p[2] > kVersion ? LH_ERR_UNSUPPORTED : LH_ERR_CORRUPT_PACKET;
    if (p[3] & ~(kFlagInter | kFlagRaw) || p[9] != 0) return LH_ERR_CORRUPT_PACKET;
    h->inter = (p[3] & kFlagInter) != 0;
    h->raw = (p[3] & kFlagRaw) != 0;
    h->width = p[4] | (p[5] << 8);
    h->height = p[6] | (p[7] << 8);
    h->quant = p[8];
    if (h->inter && h->raw) return LH_ERR_CORRUPT_PACKET;
    if (h->width < 1 || h->height < 1 || h->width > LH_MAX_DIMENSION || h->height > LH_MAX_DIMENSION)
        return LH_ERR_CORRUPT_PACKET;
    return LH_OK;
}

uint8_t clamp8(int v)
{
    return uint8_t(v < 0 ? 0 : v > 255 ? 255 : v);
}

// Reconstructed pictures and the transform machinery, shared by the encoder
// and the decoder so that both run exactly the same reconstruction.
class FrameState {
public:
    void resize(int width, int height, int quant)
    {
        if (width == width_ && height == height_ && quant == quant_) return;
        const bool same_size = width == width_ && height == height_;
        width_ = width;
        height_ = height;
        quant_ = quant;
        for (int p = 0; p < 3; ++p) {
            w_[p] = p ? (width + 1) / 2 : width;
            h_[p] = p ? (height + 1) / 2 : height;
            const int levels = wavelet_levels(w_[p], h_[p]);
            levels_[p] = levels;
            bands_[p] = make_bands(w_[p], h_[p], levels, quant);
            if (!same_size) {
                ref_[p].assign(size_t(w_[p]) * h_[p], 0);
                coef_[p].assign(size_t(w_[p]) * h_[p], 0);
            }
        }
        if (!same_size) has_ref_ = false;
        wavelet_.reserve(width, height);
    }

    int width(int p) const { return w_[p]; }
    int height(int p) const { return h_[p]; }
    size_t raw_size() const { return size_t(w_[0]) * h_[0] + 2 * size_t(w_[1]) * h_[1]; }
    bool has_ref() const { return has_ref_; }
    void set_has_ref(bool v) { has_ref_ = v; }
    bool same_size(int w, int h) const { return w == width_ && h == height_; }
    uint8_t* ref(int p) { return ref_[p].data(); }
    int16_t* coef(int p) { return coef_[p].data(); }
    const std::vector<Band>& bands(int p) const { return bands_[p]; }

    // coef <- quantised wavelet coefficients of (source - prediction).
    void analyse(int p, const uint8_t* src, int stride, bool inter)
    {
        const int w = w_[p], h = h_[p];
        const uint8_t* pred = ref_[p].data();
        int16_t* c = coef_[p].data();
        for (int y = 0; y < h; ++y) {
            const uint8_t* s = src + size_t(y) * stride;
            int16_t* d = c + size_t(y) * w;
            if (inter) {
                const uint8_t* r = pred + size_t(y) * w;
                for (int x = 0; x < w; ++x) d[x] = int16_t(s[x] - r[x]);
            } else {
                for (int x = 0; x < w; ++x) d[x] = int16_t(s[x] - 128);
            }
        }
        wavelet_.forward(c, w, w, h, levels_[p]);
        quantize(c, w, bands_[p]);
    }

    // ref <- prediction + decoded residual, from the quantised coefficients.
    void synthesise(int p, bool inter)
    {
        const int w = w_[p], h = h_[p];
        int16_t* c = coef_[p].data();
        dequantize(c, w, bands_[p]);
        wavelet_.inverse(c, w, w, h, levels_[p]);
        uint8_t* r = ref_[p].data();
        const size_t n = size_t(w) * h;
        if (inter) {
            for (size_t i = 0; i < n; ++i) r[i] = clamp8(r[i] + c[i]);
        } else {
            for (size_t i = 0; i < n; ++i) r[i] = clamp8(128 + c[i]);
        }
    }

    void picture(lh_picture* out)
    {
        out->width = width_;
        out->height = height_;
        for (int p = 0; p < 3; ++p) {
            out->plane[p] = ref_[p].data();
            out->stride[p] = w_[p];
        }
    }

private:
    int width_ = 0, height_ = 0, quant_ = -1;
    int w_[3] = {}, h_[3] = {}, levels_[3] = {};
    std::vector<Band> bands_[3];
    std::vector<uint8_t> ref_[3];
    std::vector<int16_t> coef_[3]; // one per plane: no copy between coding and reconstruction
    Wavelet53 wavelet_;
    bool has_ref_ = false;
};

} // namespace
} // namespace lh

using namespace lh;

struct lh_encoder {
    lh_encoder_config config;
    FrameState state;
    CoefCoder coder;
    std::vector<uint8_t> payload;
    long frame_index = 0;
};

struct lh_decoder {
    FrameState state;
    CoefCoder coder;
    int max_width = LH_MAX_DIMENSION;
    int max_height = LH_MAX_DIMENSION;
};

extern "C" {

const char* lh_status_string(lh_status status)
{
    switch (status) {
    case LH_OK: return "ok";
    case LH_ERR_INVALID_ARGUMENT: return "invalid argument";
    case LH_ERR_OUT_OF_MEMORY: return "out of memory";
    case LH_ERR_BUFFER_TOO_SMALL: return "buffer too small";
    case LH_ERR_CORRUPT_PACKET: return "corrupt packet";
    case LH_ERR_UNSUPPORTED: return "unsupported packet version";
    case LH_ERR_NEED_KEYFRAME: return "inter frame without reference";
    case LH_ERR_TOO_LARGE: return "picture larger than the decoder's limit";
    }
    return "unknown status";
}

void lh_encoder_config_default(lh_encoder_config* config)
{
    if (!config) return;
    config->width = 0;
    config->height = 0;
    config->quant = 8;
    config->intra_period = 12;
}

lh_status lh_encoder_create(const lh_encoder_config* config, lh_encoder** encoder)
{
    if (!config || !encoder) return LH_ERR_INVALID_ARGUMENT;
    *encoder = nullptr;
    if (config->width < 1 || config->height < 1 || config->width > LH_MAX_DIMENSION ||
        config->height > LH_MAX_DIMENSION || config->quant < 0 || config->quant > 255 ||
        config->intra_period < 1)
        return LH_ERR_INVALID_ARGUMENT;
    try {
        auto* e = new lh_encoder();
        e->config = *config;
        e->state.resize(config->width, config->height, config->quant);
        *encoder = e;
    } catch (const std::bad_alloc&) {
        return LH_ERR_OUT_OF_MEMORY;
    }
    return LH_OK;
}

void lh_encoder_destroy(lh_encoder* encoder)
{
    delete encoder;
}

size_t lh_max_packet_size(int width, int height)
{
    if (width < 1 || height < 1 || width > LH_MAX_DIMENSION || height > LH_MAX_DIMENSION) return 0;
    const size_t luma = size_t(width) * size_t(height);
    const size_t chroma = size_t((width + 1) / 2) * size_t((height + 1) / 2);
    return kHeaderSize + luma + 2 * chroma;
}

size_t lh_encoder_max_packet_size(const lh_encoder* encoder)
{
    return encoder ? lh_max_packet_size(encoder->config.width, encoder->config.height) : 0;
}

lh_status lh_encode(lh_encoder* e, const lh_picture* pic, int force_keyframe, uint8_t* packet,
                    size_t capacity, size_t* packet_size, int* is_keyframe)
{
    if (!e || !pic || !packet || !packet_size) return LH_ERR_INVALID_ARGUMENT;
    if (pic->width != e->config.width || pic->height != e->config.height) return LH_ERR_INVALID_ARGUMENT;
    FrameState& s = e->state;
    for (int p = 0; p < 3; ++p)
        if (!pic->plane[p] || pic->stride[p] < s.width(p)) return LH_ERR_INVALID_ARGUMENT;

    const bool key = force_keyframe || !s.has_ref() || e->frame_index % e->config.intra_period == 0;
    try {
        // Transform and code the three planes; keep the quantised
        // coefficients, the reference is only updated once the packet is out.
        e->payload.clear();
        e->coder.reset();
        RangeEncoder rc(e->payload);
        for (int p = 0; p < 3; ++p) {
            s.analyse(p, pic->plane[p], pic->stride[p], !key);
            e->coder.encode(rc, p > 0, s.coef(p), s.width(p), s.bands(p));
        }
        rc.flush();
    } catch (const std::bad_alloc&) {
        return LH_ERR_OUT_OF_MEMORY;
    }

    const bool raw = e->payload.size() > s.raw_size();
    const size_t size = kHeaderSize + (raw ? s.raw_size() : e->payload.size());
    if (capacity < size) return LH_ERR_BUFFER_TOO_SMALL;

    write_header(packet, {!key && !raw, raw, e->config.width, e->config.height, e->config.quant});
    uint8_t* out = packet + kHeaderSize;
    if (raw) {
        for (int p = 0; p < 3; ++p) {
            uint8_t* r = s.ref(p);
            for (int y = 0; y < s.height(p); ++y) {
                std::memcpy(out, pic->plane[p] + size_t(y) * pic->stride[p], size_t(s.width(p)));
                std::memcpy(r + size_t(y) * s.width(p), out, size_t(s.width(p)));
                out += s.width(p);
            }
        }
    } else {
        std::memcpy(out, e->payload.data(), e->payload.size());
        for (int p = 0; p < 3; ++p) s.synthesise(p, !key);
    }
    s.set_has_ref(true);
    ++e->frame_index;
    *packet_size = size;
    if (is_keyframe) *is_keyframe = key || raw;
    return LH_OK;
}

lh_status lh_encoder_reconstruction(const lh_encoder* encoder, lh_picture* picture)
{
    if (!encoder || !picture) return LH_ERR_INVALID_ARGUMENT;
    const_cast<lh_encoder*>(encoder)->state.picture(picture);
    return LH_OK;
}

lh_status lh_decoder_create(lh_decoder** decoder)
{
    if (!decoder) return LH_ERR_INVALID_ARGUMENT;
    *decoder = new (std::nothrow) lh_decoder();
    return *decoder ? LH_OK : LH_ERR_OUT_OF_MEMORY;
}

void lh_decoder_destroy(lh_decoder* decoder)
{
    delete decoder;
}

lh_status lh_decoder_set_max_size(lh_decoder* decoder, int max_width, int max_height)
{
    if (!decoder) return LH_ERR_INVALID_ARGUMENT;
    if (max_width < 1 || max_height < 1 || max_width > LH_MAX_DIMENSION || max_height > LH_MAX_DIMENSION)
        return LH_ERR_INVALID_ARGUMENT;
    decoder->max_width = max_width;
    decoder->max_height = max_height;
    return LH_OK;
}

lh_status lh_packet_info(const uint8_t* packet, size_t size, int* width, int* height, int* is_keyframe)
{
    Header h;
    const lh_status st = read_header(packet, size, &h);
    if (st != LH_OK) return st;
    if (width) *width = h.width;
    if (height) *height = h.height;
    if (is_keyframe) *is_keyframe = !h.inter;
    return LH_OK;
}

lh_status lh_decode(lh_decoder* d, const uint8_t* packet, size_t size, lh_picture* picture)
{
    if (!d || !picture || (!packet && size)) return LH_ERR_INVALID_ARGUMENT;
    Header h; // an empty packet is reported as corrupt by read_header
    lh_status st = read_header(packet, size, &h);
    if (st != LH_OK) return st;
    if (h.width > d->max_width || h.height > d->max_height) return LH_ERR_TOO_LARGE;
    FrameState& s = d->state;
    if (h.inter && !(s.has_ref() && s.same_size(h.width, h.height))) return LH_ERR_NEED_KEYFRAME;

    try {
        s.resize(h.width, h.height, h.quant);
    } catch (const std::bad_alloc&) {
        return LH_ERR_OUT_OF_MEMORY;
    }
    const uint8_t* payload = packet + kHeaderSize;
    const size_t payload_size = size - kHeaderSize;

    if (h.raw) {
        if (payload_size != s.raw_size()) return LH_ERR_CORRUPT_PACKET;
        for (int p = 0; p < 3; ++p) {
            const size_t n = size_t(s.width(p)) * s.height(p);
            std::memcpy(s.ref(p), payload, n);
            payload += n;
        }
    } else {
        // Decode all coefficients first: the reference must stay intact if
        // the packet turns out to be truncated.
        RangeDecoder rc(payload, payload_size);
        d->coder.reset();
        for (int p = 0; p < 3; ++p) d->coder.decode(rc, p > 0, s.coef(p), s.width(p), s.bands(p));
        if (rc.overrun()) return LH_ERR_CORRUPT_PACKET;
        for (int p = 0; p < 3; ++p) s.synthesise(p, h.inter);
    }
    s.set_has_ref(true);
    s.picture(picture);
    return LH_OK;
}

} // extern "C"
