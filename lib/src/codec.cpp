// LightHaar - MIT licence, see LICENSE.
//
// Packet layout (little endian):
//   0  'L' 'H'      magic
//   2  u8           format version (2)
//   3  u8           flags: bit 0 inter frame, bit 1 raw (uncompressed) frame
//   4  u16          width
//   6  u16          height
//   8  u8           quantiser (0 = lossless)
//   9  u8           tile_shift: log2 of the tile size (6 = 64x64), 0 = full frame
//   10 u8           layers: 1 = YUV 4:2:0 only; >1 reserved (e.g. a Z layer),
//                   the payload then holds one tile group per layer
//   11 u8           reserved, 0
//   12 payload      tiles, or raw I420
//
// Non-raw payload: for each layer, for each plane (Y, U, V), tiles in raster
// order. Each tile is one independent range coder stream (fresh adaptive
// contexts), stored as a u32 little-endian length followed by that many
// bytes. A tile is its own unit: wavelet transform, quantisation, entropy
// coding.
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

constexpr size_t kHeaderSize = 12;
constexpr uint8_t kVersion = 2;
constexpr uint8_t kFlagInter = 1;
constexpr uint8_t kFlagRaw = 2;

// A valid tile_shift is 0 (full frame) or log2 of a tile of 16..256 pixels.
bool valid_tile_shift(int ts)
{
    return ts == 0 || (ts >= 4 && ts <= 8);
}

struct Header {
    bool inter;
    bool raw;
    int width;
    int height;
    int quant;
    int tile_shift;
    int layers;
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
    p[9] = uint8_t(h.tile_shift);
    p[10] = uint8_t(h.layers);
    p[11] = 0;
}

lh_status read_header(const uint8_t* p, size_t size, Header* h)
{
    if (!p || size < kHeaderSize || p[0] != 'L' || p[1] != 'H') return LH_ERR_CORRUPT_PACKET;
    if (p[2] != kVersion) return p[2] > kVersion ? LH_ERR_UNSUPPORTED : LH_ERR_CORRUPT_PACKET;
    if (p[3] & ~(kFlagInter | kFlagRaw) || !valid_tile_shift(p[9]) || p[10] < 1 || p[11] != 0)
        return LH_ERR_CORRUPT_PACKET;
    h->inter = (p[3] & kFlagInter) != 0;
    h->raw = (p[3] & kFlagRaw) != 0;
    h->width = p[4] | (p[5] << 8);
    h->height = p[6] | (p[7] << 8);
    h->quant = p[8];
    h->tile_shift = p[9];
    h->layers = p[10];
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
    void resize(int width, int height, int quant, int tile_shift)
    {
        if (width == width_ && height == height_ && quant == quant_ && tile_shift == tile_shift_) return;
        const bool same_size = width == width_ && height == height_;
        width_ = width;
        height_ = height;
        quant_ = quant;
        tile_shift_ = tile_shift;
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
        const int tile = tile_size();
        wavelet_.reserve(tile > 0 ? tile : width, tile > 0 ? tile : height);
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

    // Tile size in pixels, 0 for a single full-frame tile.
    int tile_size() const { return tile_shift_ ? 1 << tile_shift_ : 0; }
    // Origin of tile (tx, ty) inside the coefficient plane of plane p; the
    // plane stride stays w_[p], so wavelet/quantise/coder work on the tile
    // in place with tile-local bands.
    int16_t* tile(int p, int tx, int ty) { return coef_[p].data() + size_t(ty) * w_[p] + tx; }
    std::vector<Band> tile_bands(int tw, int th) const
    {
        const int levels = wavelet_levels(tw, th);
        return make_bands(tw, th, levels, quant_);
    }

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
        const int ts = tile_size();
        if (!ts) {
            wavelet_.forward(c, w, w, h, levels_[p]);
            quantize(c, w, bands_[p]);
            return;
        }
        for (int ty = 0; ty < h; ty += ts)
            for (int tx = 0; tx < w; tx += ts) {
                const int tw = std::min(ts, w - tx), th = std::min(ts, h - ty);
                int16_t* t = tile(p, tx, ty);
                const std::vector<Band> bands = tile_bands(tw, th);
                wavelet_.forward(t, w, tw, th, wavelet_levels(tw, th));
                quantize(t, w, bands);
            }
    }

    // ref <- prediction + decoded residual, from the quantised coefficients.
    void synthesise(int p, bool inter)
    {
        const int w = w_[p], h = h_[p];
        int16_t* c = coef_[p].data();
        const int ts = tile_size();
        if (!ts) {
            dequantize(c, w, bands_[p]);
            wavelet_.inverse(c, w, w, h, levels_[p]);
        } else {
            for (int ty = 0; ty < h; ty += ts)
                for (int tx = 0; tx < w; tx += ts) {
                    const int tw = std::min(ts, w - tx), th = std::min(ts, h - ty);
                    int16_t* t = tile(p, tx, ty);
                    const std::vector<Band> bands = tile_bands(tw, th);
                    dequantize(t, w, bands);
                    wavelet_.inverse(t, w, tw, th, wavelet_levels(tw, th));
                }
        }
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
    int width_ = 0, height_ = 0, quant_ = -1, tile_shift_ = 0;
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
    std::vector<uint8_t> tile_buf; // one tile's range coder stream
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
    config->tile_shift = 6; // 64x64 tiles
    config->layers = 1;     // YUV 4:2:0 only
}

lh_status lh_encoder_create(const lh_encoder_config* config, lh_encoder** encoder)
{
    if (!config || !encoder) return LH_ERR_INVALID_ARGUMENT;
    *encoder = nullptr;
    if (config->width < 1 || config->height < 1 || config->width > LH_MAX_DIMENSION ||
        config->height > LH_MAX_DIMENSION || config->quant < 0 || config->quant > 255 ||
        config->intra_period < 1 || !valid_tile_shift(config->tile_shift) || config->layers < 1)
        return LH_ERR_INVALID_ARGUMENT;
    try {
        auto* e = new lh_encoder();
        e->config = *config;
        e->state.resize(config->width, config->height, config->quant, config->tile_shift);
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
    if (e->config.layers != 1) return LH_ERR_UNSUPPORTED; // only YUV 4:2:0 is coded yet
    FrameState& s = e->state;
    for (int p = 0; p < 3; ++p)
        if (!pic->plane[p] || pic->stride[p] < s.width(p)) return LH_ERR_INVALID_ARGUMENT;

    const bool key = force_keyframe || !s.has_ref() || e->frame_index % e->config.intra_period == 0;
    try {
        // Transform and code the three planes, one independent range coder
        // stream per tile; keep the quantised coefficients, the reference is
        // only updated once the packet is out.
        e->payload.clear();
        for (int p = 0; p < 3; ++p) {
            s.analyse(p, pic->plane[p], pic->stride[p], !key);
            const int w = s.width(p), h = s.height(p);
            const int tile = s.tile_size();
            // Full frame: a single tile spanning the whole plane.
            const int step = tile > 0 ? tile : std::max(w, h);
            for (int ty = 0; ty < h; ty += step)
                for (int tx = 0; tx < w; tx += step) {
                    const int tw = std::min(step, w - tx), th = std::min(step, h - ty);
                    e->coder.reset(); // fresh contexts: each tile decodes alone
                    e->tile_buf.clear();
                    RangeEncoder rc(e->tile_buf);
                    e->coder.encode(rc, p > 0, s.tile(p, tx, ty), w, s.tile_bands(tw, th));
                    rc.flush();
                    const uint32_t len = uint32_t(e->tile_buf.size());
                    for (int i = 0; i < 4; ++i) e->payload.push_back(uint8_t(len >> (8 * i)));
                    e->payload.insert(e->payload.end(), e->tile_buf.begin(), e->tile_buf.end());
                }
        }
    } catch (const std::bad_alloc&) {
        return LH_ERR_OUT_OF_MEMORY;
    }

    const bool raw = e->payload.size() > s.raw_size();
    const size_t size = kHeaderSize + (raw ? s.raw_size() : e->payload.size());
    if (capacity < size) return LH_ERR_BUFFER_TOO_SMALL;

    write_header(packet, {!key && !raw, raw, e->config.width, e->config.height, e->config.quant,
                          e->config.tile_shift, e->config.layers});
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
    if (h.layers != 1) return LH_ERR_UNSUPPORTED; // reserved: only YUV 4:2:0 is decoded yet
    FrameState& s = d->state;
    if (h.inter && !(s.has_ref() && s.same_size(h.width, h.height))) return LH_ERR_NEED_KEYFRAME;

    try {
        s.resize(h.width, h.height, h.quant, h.tile_shift);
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
        // the packet turns out to be truncated. Each tile is one independent
        // stream, stored as a u32 length followed by that many bytes.
        const uint8_t* cur = payload;
        const uint8_t* end = payload + payload_size;
        for (int p = 0; p < 3; ++p) {
            const int w = s.width(p), ph = s.height(p);
            const int ts = s.tile_size();
            const int step = ts > 0 ? ts : std::max(w, ph);
            for (int ty = 0; ty < ph; ty += step)
                for (int tx = 0; tx < w; tx += step) {
                    const int tw = std::min(step, w - tx), th = std::min(step, ph - ty);
                    if (size_t(end - cur) < 4) return LH_ERR_CORRUPT_PACKET;
                    const uint32_t len = uint32_t(cur[0]) | (uint32_t(cur[1]) << 8) |
                                         (uint32_t(cur[2]) << 16) | (uint32_t(cur[3]) << 24);
                    cur += 4;
                    if (len > size_t(end - cur)) return LH_ERR_CORRUPT_PACKET;
                    RangeDecoder rc(cur, len);
                    d->coder.reset(); // fresh contexts: each tile decodes alone
                    d->coder.decode(rc, p > 0, s.tile(p, tx, ty), w, s.tile_bands(tw, th));
                    if (rc.overrun()) return LH_ERR_CORRUPT_PACKET;
                    cur += len;
                }
        }
        if (cur != end) return LH_ERR_CORRUPT_PACKET;
        for (int p = 0; p < 3; ++p) s.synthesise(p, h.inter);
    }
    s.set_has_ref(true);
    s.picture(picture);
    return LH_OK;
}

} // extern "C"
