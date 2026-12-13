/* LightHaar - MIT licence, see LICENSE.
 *
 * Tests of the lighthaardec GStreamer element, through GstHarness: alone
 * (fed with packets made by the C API) and behind lighthaarenc.
 */
#include <gst/check/gstharness.h>
#include <gst/gst.h>
#include <gst/video/video.h>

#include "lighthaar/lighthaar.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

static int failures = 0;

#define CHECK(cond)                                                                    \
    do {                                                                               \
        if (!(cond)) {                                                                 \
            fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond);  \
            ++failures;                                                                \
        }                                                                              \
    } while (0)

#define FPS 25
#define MAX_W 128
#define MAX_H 96

/* A picture in packed I420 (no padding), used as the reference content. */
typedef struct {
    int width, height;
    guint8 data[MAX_W * MAX_H * 3 / 2 + 64];
} Picture;

static int plane_width(int p, int w) { return p ? (w + 1) / 2 : w; }
static int plane_height(int p, int h) { return p ? (h + 1) / 2 : h; }

/* Smooth content with some texture, different for every seed. */
static void picture_make(Picture *pic, int width, int height, unsigned seed)
{
    guint8 *d = pic->data;
    int p, x, y;
    pic->width = width;
    pic->height = height;
    for (p = 0; p < 3; p++)
        for (y = 0; y < plane_height(p, height); y++)
            for (x = 0; x < plane_width(p, width); x++)
                *d++ = (guint8) ((x * 3 + y * 2 + (int) seed * 7 + p * 50 + ((x ^ y) & 7)) & 0xFF);
}

static const guint8 *picture_plane(const Picture *pic, int p)
{
    const guint8 *d = pic->data;
    int i;
    for (i = 0; i < p; i++)
        d += plane_width(i, pic->width) * plane_height(i, pic->height);
    return d;
}

static lh_picture picture_view(Picture *pic)
{
    lh_picture view;
    int p;
    view.width = pic->width;
    view.height = pic->height;
    for (p = 0; p < 3; p++) {
        view.plane[p] = (guint8 *) picture_plane(pic, p);
        view.stride[p] = plane_width(p, pic->width);
    }
    return view;
}

/* A raw I420 input buffer (default GStreamer layout) holding `pic`. */
static GstBuffer *raw_buffer(const Picture *pic, int index)
{
    GstVideoInfo info;
    GstVideoFrame frame;
    GstBuffer *buffer;
    int p, y;

    gst_video_info_set_format(&info, GST_VIDEO_FORMAT_I420, (guint) pic->width, (guint) pic->height);
    buffer = gst_buffer_new_allocate(NULL, info.size, NULL);
    if (!gst_video_frame_map(&frame, &info, buffer, GST_MAP_WRITE)) {
        gst_buffer_unref(buffer);
        return NULL;
    }
    for (p = 0; p < 3; p++) {
        guint8 *dst = GST_VIDEO_FRAME_PLANE_DATA(&frame, p);
        const int stride = GST_VIDEO_FRAME_PLANE_STRIDE(&frame, p);
        const int w = plane_width(p, pic->width);
        for (y = 0; y < plane_height(p, pic->height); y++)
            memcpy(dst + (size_t) y * (size_t) stride, picture_plane(pic, p) + (size_t) y * (size_t) w, (size_t) w);
    }
    gst_video_frame_unmap(&frame);
    GST_BUFFER_PTS(buffer) = gst_util_uint64_scale_int((guint64) index, GST_SECOND, FPS);
    GST_BUFFER_DURATION(buffer) = GST_SECOND / FPS;
    return buffer;
}

/* A packet buffer as lighthaarenc makes it (DELTA_UNIT on inter frames),
 * encoded by `enc`. NULL on failure. */
static GstBuffer *packet_buffer(lh_encoder *enc, Picture *pic, int force_key, int index)
{
    const size_t capacity = lh_encoder_max_packet_size(enc);
    GstBuffer *buffer = gst_buffer_new_allocate(NULL, capacity, NULL);
    lh_picture view = picture_view(pic);
    GstMapInfo map;
    size_t size = 0;
    int key = 0;
    lh_status status;

    gst_buffer_map(buffer, &map, GST_MAP_WRITE);
    status = lh_encode(enc, &view, force_key, map.data, capacity, &size, &key);
    gst_buffer_unmap(buffer, &map);
    if (status != LH_OK) {
        gst_buffer_unref(buffer);
        return NULL;
    }
    gst_buffer_set_size(buffer, (gssize) size);
    if (!key)
        GST_BUFFER_FLAG_SET(buffer, GST_BUFFER_FLAG_DELTA_UNIT);
    GST_BUFFER_PTS(buffer) = gst_util_uint64_scale_int((guint64) index, GST_SECOND, FPS);
    GST_BUFFER_DURATION(buffer) = GST_SECOND / FPS;
    return buffer;
}

/* PSNR (dB) of a decoded I420 buffer against `pic`, over the three planes;
 * 1000 when identical, -1 when the buffer cannot be read as `pic`'s size.
 * The buffer may carry a GstVideoMeta (any strides). */
static double decoded_psnr(GstBuffer *buffer, const Picture *pic)
{
    GstVideoInfo info;
    GstVideoFrame frame;
    double sse = 0.0;
    long count = 0;
    int p, x, y;

    gst_video_info_set_format(&info, GST_VIDEO_FORMAT_I420, (guint) pic->width, (guint) pic->height);
    if (!gst_video_frame_map(&frame, &info, buffer, GST_MAP_READ))
        return -1.0;
    for (p = 0; p < 3; p++) {
        const guint8 *src = GST_VIDEO_FRAME_PLANE_DATA(&frame, p);
        const int stride = GST_VIDEO_FRAME_PLANE_STRIDE(&frame, p);
        const int w = plane_width(p, pic->width);
        const guint8 *ref = picture_plane(pic, p);
        for (y = 0; y < plane_height(p, pic->height); y++)
            for (x = 0; x < w; x++) {
                const double e = (double) src[(size_t) y * (size_t) stride + (size_t) x] - (double) ref[y * w + x];
                sse += e * e;
                count++;
            }
    }
    gst_video_frame_unmap(&frame);
    if (sse == 0.0)
        return 1000.0;
    return 10.0 * log10(255.0 * 255.0 * (double) count / sse);
}

/* The reconstruction of `enc` (what the decoder must give back), copied
 * row by row into the packed layout of a Picture with `width` x `height`. */
static Picture reconstruction_copy(lh_encoder *enc, int width, int height)
{
    lh_picture recon;
    Picture out;
    int p, y;

    memset(&out, 0, sizeof(out));
    out.width = width;
    out.height = height;
    if (lh_encoder_reconstruction(enc, &recon) != LH_OK || recon.width != width || recon.height != height) {
        CHECK(!"no reconstruction of the expected size");
        return out;
    }
    for (p = 0; p < 3; p++)
        for (y = 0; y < plane_height(p, height); y++)
            memcpy((guint8 *) picture_plane(&out, p) + (size_t) y * (size_t) plane_width(p, width),
                   recon.plane[p] + (size_t) y * (size_t) recon.stride[p],
                   (size_t) plane_width(p, width));
    return out;
}

/* Each test creates and tears down its own harness and frees every buffer
 * it pulls. gst_harness_set_src_caps_str also sends stream-start and
 * segment. */

/* "lighthaarenc quant=0 intra-period=3 ! lighthaardec" (gst_harness_new_parse):
 * 8 pictures in, 8 out, each identical to its input (decoded_psnr == 1000).
 * Output caps: video/x-raw, I420, width, height, framerate 25/1. */
static void test_lossless_round_trip(int width, int height)
{
    GstHarness *h = gst_harness_new_parse("lighthaarenc quant=0 intra-period=3 ! lighthaardec");
    Picture pic;
    GstCaps *caps;
    gchar *caps_in;
    int n;

    CHECK(h != NULL);
    if (!h)
        return;
    caps_in = g_strdup_printf("video/x-raw,format=I420,width=%d,height=%d,framerate=%d/1", width, height, FPS);
    gst_harness_set_src_caps_str(h, caps_in);
    g_free(caps_in);
    for (n = 0; n < 8; n++) {
        GstBuffer *in, *out;
        picture_make(&pic, width, height, (unsigned) n);
        in = raw_buffer(&pic, n);
        CHECK(in != NULL);
        if (!in)
            break;
        CHECK(gst_harness_push(h, in) == GST_FLOW_OK);
        out = gst_harness_try_pull(h);
        CHECK(out != NULL);
        if (out) {
            CHECK(decoded_psnr(out, &pic) == 1000.0);
            gst_buffer_unref(out);
        }
    }
    CHECK(gst_harness_buffers_received(h) == 8);

    caps = gst_pad_get_current_caps(h->srcpad);
    CHECK(caps != NULL);
    if (caps) {
        const GstStructure *s = gst_caps_get_structure(caps, 0);
        int w = 0, hh = 0, num = 0, den = 0;
        CHECK(gst_structure_has_name(s, "video/x-raw"));
        CHECK(g_strcmp0(gst_structure_get_string(s, "format"), "I420") == 0);
        CHECK(gst_structure_get_int(s, "width", &w) && w == width);
        CHECK(gst_structure_get_int(s, "height", &hh) && hh == height);
        CHECK(gst_structure_get_fraction(s, "framerate", &num, &den) && num == FPS && den == 1);
        gst_caps_unref(caps);
    }
    gst_harness_teardown(h);
}

/* Same with quant=8: 8 out, every PSNR above 30 dB. */
static void test_lossy_round_trip(void)
{
    GstHarness *h = gst_harness_new_parse("lighthaarenc quant=8 intra-period=3 ! lighthaardec");
    Picture pic;
    int n;

    CHECK(h != NULL);
    if (!h)
        return;
    gst_harness_set_src_caps_str(h, "video/x-raw,format=I420,width=64,height=48,framerate=25/1");
    for (n = 0; n < 8; n++) {
        GstBuffer *in, *out;
        double psnr;
        picture_make(&pic, 64, 48, (unsigned) n);
        in = raw_buffer(&pic, n);
        CHECK(in != NULL);
        if (!in)
            break;
        CHECK(gst_harness_push(h, in) == GST_FLOW_OK);
        out = gst_harness_try_pull(h);
        CHECK(out != NULL);
        if (!out)
            continue;
        psnr = decoded_psnr(out, &pic);
        CHECK(psnr > 30.0);
        gst_buffer_unref(out);
    }
    CHECK(gst_harness_buffers_received(h) == 8);
    gst_harness_teardown(h);
}

/* Decoder alone, packets from lh_encode (intra_period 4): pushing the
 * inter packets 1, 2, 3 of a group first gives no output (push still
 * returns GST_FLOW_OK); from the next key frame on every packet gives a
 * picture, equal to lh_encoder_reconstruction() of the encoder (PSNR 1000
 * against a Picture copied from it). */
static void test_waits_for_key_frame(void)
{
    const int width = 64, height = 48;
    GstHarness *h = gst_harness_new("lighthaardec");
    lh_encoder *enc = NULL;
    lh_encoder_config config;
    Picture pic;
    GstBuffer *packet;
    int n;

    CHECK(h != NULL);
    if (!h)
        return;
    lh_encoder_config_default(&config);
    config.width = width;
    config.height = height;
    config.quant = 8;
    config.intra_period = 4;
    CHECK(lh_encoder_create(&config, &enc) == LH_OK);
    if (!enc) {
        gst_harness_teardown(h);
        return;
    }
    gst_harness_set_src_caps_str(h, "video/x-lighthaar,width=64,height=48,framerate=25/1");

    /* Skip the key frame 0: the inter frames 1..3 have no reference. */
    picture_make(&pic, width, height, 0);
    packet = packet_buffer(enc, &pic, 0, 0);
    CHECK(packet != NULL);
    if (packet)
        gst_buffer_unref(packet);   /* encoded, never pushed */
    for (n = 1; n <= 3; n++) {
        picture_make(&pic, width, height, (unsigned) n);
        packet = packet_buffer(enc, &pic, 0, n);
        CHECK(packet != NULL);
        if (!packet)
            break;
        CHECK(GST_BUFFER_FLAG_IS_SET(packet, GST_BUFFER_FLAG_DELTA_UNIT));
        CHECK(gst_harness_push(h, packet) == GST_FLOW_OK);
        CHECK(gst_harness_try_pull(h) == NULL);
    }

    /* From the key frame 4 on, every packet gives the encoder's
     * reconstruction. */
    for (n = 4; n < 9; n++) {
        GstBuffer *out;
        Picture expected;
        picture_make(&pic, width, height, (unsigned) n);
        packet = packet_buffer(enc, &pic, 0, n);
        CHECK(packet != NULL);
        if (!packet)
            break;
        expected = reconstruction_copy(enc, width, height);
        CHECK(gst_harness_push(h, packet) == GST_FLOW_OK);
        out = gst_harness_try_pull(h);
        CHECK(out != NULL);
        if (out) {
            CHECK(decoded_psnr(out, &expected) == 1000.0);
            gst_buffer_unref(out);
        }
    }
    CHECK(gst_harness_buffers_received(h) == 5);
    lh_encoder_destroy(enc);
    gst_harness_teardown(h);
}

/* After flush-start / flush-stop(TRUE) / a new segment, an inter packet
 * gives no output; the next key frame decodes. */
static void test_flush(void)
{
    const int width = 64, height = 48;
    GstHarness *h = gst_harness_new("lighthaardec");
    lh_encoder *enc = NULL;
    lh_encoder_config config;
    GstSegment segment;
    Picture pic;
    GstBuffer *packet, *out;

    CHECK(h != NULL);
    if (!h)
        return;
    lh_encoder_config_default(&config);
    config.width = width;
    config.height = height;
    config.quant = 8;
    config.intra_period = 100;   /* key frames on request only */
    CHECK(lh_encoder_create(&config, &enc) == LH_OK);
    if (!enc) {
        gst_harness_teardown(h);
        return;
    }
    gst_harness_set_src_caps_str(h, "video/x-lighthaar,width=64,height=48,framerate=25/1");

    /* A key frame, then an inter frame building on it: both decode. */
    picture_make(&pic, width, height, 1);
    packet = packet_buffer(enc, &pic, 1, 0);
    CHECK(packet != NULL);
    if (packet) {
        CHECK(gst_harness_push(h, packet) == GST_FLOW_OK);
        out = gst_harness_try_pull(h);
        CHECK(out != NULL);
        if (out)
            gst_buffer_unref(out);
    }
    picture_make(&pic, width, height, 2);
    packet = packet_buffer(enc, &pic, 0, 1);
    CHECK(packet != NULL);
    if (packet) {
        CHECK(gst_harness_push(h, packet) == GST_FLOW_OK);
        out = gst_harness_try_pull(h);
        CHECK(out != NULL);
        if (out)
            gst_buffer_unref(out);
    }

    CHECK(gst_harness_push_event(h, gst_event_new_flush_start()));
    CHECK(gst_harness_push_event(h, gst_event_new_flush_stop(TRUE)));
    gst_segment_init(&segment, GST_FORMAT_TIME);
    CHECK(gst_harness_push_event(h, gst_event_new_segment(&segment)));

    /* The reference is gone: this inter frame has nothing to build on. */
    picture_make(&pic, width, height, 3);
    packet = packet_buffer(enc, &pic, 0, 2);
    CHECK(packet != NULL);
    if (packet) {
        CHECK(gst_harness_push(h, packet) == GST_FLOW_OK);
        CHECK(gst_harness_try_pull(h) == NULL);
    }
    /* The next key frame decodes. */
    picture_make(&pic, width, height, 4);
    packet = packet_buffer(enc, &pic, 1, 3);
    CHECK(packet != NULL);
    if (packet) {
        CHECK(gst_harness_push(h, packet) == GST_FLOW_OK);
        out = gst_harness_try_pull(h);
        CHECK(out != NULL);
        if (out) {
            Picture expected = reconstruction_copy(enc, width, height);
            CHECK(decoded_psnr(out, &expected) == 1000.0);
            gst_buffer_unref(out);
        }
    }
    CHECK(gst_harness_buffers_received(h) == 3);
    lh_encoder_destroy(enc);
    gst_harness_teardown(h);
}

/* A corrupt packet (a valid packet with its payload overwritten by 0xFF,
 * header kept) does not stop the stream: push returns GST_FLOW_OK, nothing
 * comes out for it, and the next key frame decodes. */
static void test_corrupt_packet(void)
{
    const int width = 64, height = 48;
    GstHarness *h = gst_harness_new("lighthaardec");
    lh_encoder *enc = NULL;
    lh_encoder_config config;
    Picture pic;
    GstBuffer *packet, *out;
    int n;

    CHECK(h != NULL);
    if (!h)
        return;
    lh_encoder_config_default(&config);
    config.width = width;
    config.height = height;
    config.quant = 8;
    config.intra_period = 100;
    CHECK(lh_encoder_create(&config, &enc) == LH_OK);
    if (!enc) {
        gst_harness_teardown(h);
        return;
    }
    gst_harness_set_src_caps_str(h, "video/x-lighthaar,width=64,height=48,framerate=25/1");

    /* Key frame 0 and inter frame 1 decode. */
    for (n = 0; n < 2; n++) {
        picture_make(&pic, width, height, (unsigned) n);
        packet = packet_buffer(enc, &pic, n == 0, n);
        CHECK(packet != NULL);
        if (!packet)
            break;
        CHECK(gst_harness_push(h, packet) == GST_FLOW_OK);
        out = gst_harness_try_pull(h);
        CHECK(out != NULL);
        if (out)
            gst_buffer_unref(out);
    }

    /* Frame 2: valid header, payload lost. */
    picture_make(&pic, width, height, 2);
    packet = packet_buffer(enc, &pic, 0, 2);
    CHECK(packet != NULL);
    if (packet) {
        GstMapInfo map;
        /* The packet header is 10 bytes (magic, version, flags, size). */
        CHECK(gst_buffer_map(packet, &map, GST_MAP_READWRITE));
        if (map.size > 10)
            memset((guint8 *) map.data + 10, 0xFF, map.size - 10);
        gst_buffer_unmap(packet, &map);
        CHECK(gst_harness_push(h, packet) == GST_FLOW_OK);
        CHECK(gst_harness_try_pull(h) == NULL);
    }

    /* A packet too short for its header is dropped the same way. */
    {
        GstBuffer *stub = gst_buffer_new_allocate(NULL, 3, NULL);
        gst_buffer_memset(stub, 0, 'L', 3);
        CHECK(gst_harness_push(h, stub) == GST_FLOW_OK);
        CHECK(gst_harness_try_pull(h) == NULL);
    }

    /* The stream continues with the next key frame. */
    picture_make(&pic, width, height, 3);
    packet = packet_buffer(enc, &pic, 1, 3);
    CHECK(packet != NULL);
    if (packet) {
        Picture expected = reconstruction_copy(enc, width, height);
        CHECK(gst_harness_push(h, packet) == GST_FLOW_OK);
        out = gst_harness_try_pull(h);
        CHECK(out != NULL);
        if (out) {
            CHECK(decoded_psnr(out, &expected) == 1000.0);
            gst_buffer_unref(out);
        }
    }
    CHECK(gst_harness_buffers_received(h) == 3);
    lh_encoder_destroy(enc);
    gst_harness_teardown(h);
}

/* A packet larger than the caps (caps 32x24, packet 64x48): push returns
 * GST_FLOW_ERROR, nothing comes out. */
static void test_size_mismatch(void)
{
    const int width = 64, height = 48;
    GstHarness *h = gst_harness_new("lighthaardec");
    lh_encoder *enc = NULL;
    lh_encoder_config config;
    Picture pic;
    GstBuffer *packet;

    CHECK(h != NULL);
    if (!h)
        return;
    lh_encoder_config_default(&config);
    config.width = width;
    config.height = height;
    config.quant = 8;
    config.intra_period = 1;
    CHECK(lh_encoder_create(&config, &enc) == LH_OK);
    if (!enc) {
        gst_harness_teardown(h);
        return;
    }
    gst_harness_set_src_caps_str(h, "video/x-lighthaar,width=32,height=24,framerate=25/1");

    picture_make(&pic, width, height, 1);
    packet = packet_buffer(enc, &pic, 1, 0);
    CHECK(packet != NULL);
    if (packet) {
        CHECK(gst_harness_push(h, packet) == GST_FLOW_ERROR);
        CHECK(gst_harness_try_pull(h) == NULL);
    }
    lh_encoder_destroy(enc);
    gst_harness_teardown(h);
}

int main(int argc, char **argv)
{
    GstPluginFeature *factory;
    gst_init(&argc, &argv);
    factory = gst_registry_find_feature(gst_registry_get(), "lighthaardec", GST_TYPE_ELEMENT_FACTORY);
    if (!factory) {
        fprintf(stderr, "lighthaardec not found: check GST_PLUGIN_PATH\n");
        return 1;
    }
    gst_object_unref(factory);
    test_lossless_round_trip(64, 48);
    test_lossless_round_trip(33, 17);
    test_lossless_round_trip(1, 1);
    test_lossy_round_trip();
    test_waits_for_key_frame();
    test_flush();
    test_corrupt_packet();
    test_size_mismatch();
    gst_deinit();
    if (failures) {
        fprintf(stderr, "test_gst_dec: %d failure(s)\n", failures);
        return 1;
    }
    printf("test_gst_dec: ok\n");
    return 0;
}
