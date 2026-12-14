/*
 * LightHaar - a small wavelet video codec.
 * Copyright (c) 2012-2026 Cyril Marlin and Mathieu Legris. MIT licence, see LICENSE.
 *
 * Public C API. Pictures are 8-bit planar YUV 4:2:0 (I420): the chroma planes
 * are ((width+1)/2) x ((height+1)/2).
 *
 * Every packet is self-describing (dimensions, frame type, quantiser) and is
 * validated by the decoder: a corrupt or truncated packet yields an error or
 * a damaged picture, never an out-of-bounds access.
 */
#ifndef LIGHTHAAR_H
#define LIGHTHAAR_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define LH_VERSION_MAJOR 0
#define LH_VERSION_MINOR 2
#define LH_VERSION_PATCH 0

#define LH_MAX_DIMENSION 16384

typedef enum lh_status {
    LH_OK = 0,
    LH_ERR_INVALID_ARGUMENT = -1,
    LH_ERR_OUT_OF_MEMORY = -2,
    LH_ERR_BUFFER_TOO_SMALL = -3,
    LH_ERR_CORRUPT_PACKET = -4,
    LH_ERR_UNSUPPORTED = -5,     /* packet from a newer, incompatible version */
    LH_ERR_NEED_KEYFRAME = -6,   /* inter frame without a matching reference */
    LH_ERR_TOO_LARGE = -7        /* picture larger than the decoder's limit */
} lh_status;

const char* lh_status_string(lh_status status);

typedef struct lh_picture {
    int width;
    int height;
    const uint8_t* plane[3];     /* Y, U (Cb), V (Cr) */
    int stride[3];               /* bytes between rows */
} lh_picture;

/* ---- Encoder ---------------------------------------------------------- */

typedef struct lh_encoder_config {
    int width;
    int height;
    int quant;          /* base quantisation step, 0 = lossless, 1..255 */
    int intra_period;   /* a key frame every N frames, 1 = intra only */
    int tile_shift;     /* log2 of the tile size (6 = 64x64 tiles), 0 = full frame */
    int layers;         /* number of layers in the packet (1 = YUV 4:2:0 only;
                           >1 reserved, e.g. a Z layer; only 1 is coded yet) */
} lh_encoder_config;

typedef struct lh_encoder lh_encoder;

void lh_encoder_config_default(lh_encoder_config* config);

lh_status lh_encoder_create(const lh_encoder_config* config, lh_encoder** encoder);
void lh_encoder_destroy(lh_encoder* encoder);

/* Upper bound of the size of a packet for a picture of this size: the packet
 * header plus the raw I420 picture, which the encoder falls back to when
 * coding would be larger. 0 if the dimensions are invalid. */
size_t lh_max_packet_size(int width, int height);

/* Upper bound of the size of one packet: an output buffer of this size never
 * fails with LH_ERR_BUFFER_TOO_SMALL. */
size_t lh_encoder_max_packet_size(const lh_encoder* encoder);

/* Encodes one picture. `force_keyframe` starts a new group of pictures.
 * `is_keyframe` (optional) tells whether the packet can be decoded alone. */
lh_status lh_encode(lh_encoder* encoder, const lh_picture* picture, int force_keyframe,
                    uint8_t* packet, size_t capacity, size_t* packet_size, int* is_keyframe);

/* The picture as the decoder will see it after the last lh_encode() call.
 * Valid until the next call on this encoder. */
lh_status lh_encoder_reconstruction(const lh_encoder* encoder, lh_picture* picture);

/* ---- Decoder ---------------------------------------------------------- */

typedef struct lh_decoder lh_decoder;

lh_status lh_decoder_create(lh_decoder** decoder);
void lh_decoder_destroy(lh_decoder* decoder);

/* Largest picture the decoder accepts; larger packets fail with
 * LH_ERR_TOO_LARGE before any allocation. Default: LH_MAX_DIMENSION. */
lh_status lh_decoder_set_max_size(lh_decoder* decoder, int max_width, int max_height);

/* Decodes one packet. On success `picture` points to planes owned by the
 * decoder, valid until the next call on this decoder. */
lh_status lh_decode(lh_decoder* decoder, const uint8_t* packet, size_t size, lh_picture* picture);

/* Reads the header of a packet without decoding it. Any argument after
 * `size` may be NULL. */
lh_status lh_packet_info(const uint8_t* packet, size_t size, int* width, int* height,
                         int* is_keyframe);

#ifdef __cplusplus
}
#endif

#endif /* LIGHTHAAR_H */
