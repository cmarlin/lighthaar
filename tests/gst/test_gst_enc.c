/* LightHaar - MIT licence, see LICENSE.
 *
 * Tests of the lighthaarenc GStreamer element, through GstHarness. The
 * packets are checked with the C API of the library (lh_packet_info,
 * lh_decode).
 */
#include <gst/check/gstharness.h>
#include <gst/gst.h>
#include <gst/video/video.h>

#include "lighthaar/lighthaar.h"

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

/* An input buffer holding `pic`. With `padding` > 0 the rows are longer
 * than the picture and the layout is described by a GstVideoMeta. */
static GstBuffer *buffer_make(const Picture *pic, int padding, int index)
{
    GstVideoInfo info;
    GstVideoFrame frame;
    GstBuffer *buffer;
    int p, y;

    gst_video_info_set_format(&info, GST_VIDEO_FORMAT_I420, (guint) pic->width, (guint) pic->height);
    if (padding > 0) {
        gsize offset = 0;
        for (p = 0; p < 3; p++) {
            info.stride[p] = plane_width(p, pic->width) + padding;
            info.offset[p] = offset;
            offset += (gsize) info.stride[p] * (gsize) plane_height(p, pic->height);
        }
        info.size = offset;
    }
    buffer = gst_buffer_new_allocate(NULL, info.size, NULL);
    if (padding > 0)
        gst_buffer_add_video_meta_full(buffer, GST_VIDEO_FRAME_FLAG_NONE, GST_VIDEO_FORMAT_I420,
                                       (guint) pic->width, (guint) pic->height, 3, info.offset, info.stride);
    if (!gst_video_frame_map(&frame, &info, buffer, GST_MAP_WRITE)) {
        gst_buffer_unref(buffer);
        return NULL;
    }
    for (p = 0; p < 3; p++) {
        guint8 *dst = GST_VIDEO_FRAME_PLANE_DATA(&frame, p);
        const int stride = GST_VIDEO_FRAME_PLANE_STRIDE(&frame, p);
        const int w = plane_width(p, pic->width);
        memset(dst, 0xEE, (size_t) stride * (size_t) plane_height(p, pic->height));
        for (y = 0; y < plane_height(p, pic->height); y++)
            memcpy(dst + (size_t) y * (size_t) stride, picture_plane(pic, p) + (size_t) y * (size_t) w, (size_t) w);
    }
    gst_video_frame_unmap(&frame);
    GST_BUFFER_PTS(buffer) = gst_util_uint64_scale_int((guint64) index, GST_SECOND, FPS);
    GST_BUFFER_DURATION(buffer) = GST_SECOND / FPS;
    return buffer;
}

static GstHarness *harness_new(int width, int height, guint quant, guint intra_period)
{
    GstHarness *h = gst_harness_new("lighthaarenc");
    gchar *caps;
    /* Properties first: the encoder is created when the caps arrive. */
    g_object_set(h->element, "quant", quant, "intra-period", intra_period, NULL);
    caps = g_strdup_printf("video/x-raw,format=I420,width=%d,height=%d,framerate=%d/1", width, height, FPS);
    gst_harness_set_src_caps_str(h, caps); /* also sends stream-start and segment */
    g_free(caps);
    return h;
}

/* Pushes one picture, pulls the packet. NULL if nothing came out. */
static GstBuffer *encode_one(GstHarness *h, const Picture *pic, int padding, int index)
{
    GstBuffer *in = buffer_make(pic, padding, index);
    CHECK(in != NULL);
    if (!in)
        return NULL;
    CHECK(gst_harness_push(h, in) == GST_FLOW_OK);
    return gst_harness_try_pull(h);
}

static gboolean is_delta(GstBuffer *b)
{
    return GST_BUFFER_FLAG_IS_SET(b, GST_BUFFER_FLAG_DELTA_UNIT);
}

/* Checks the packet header against the expected size and frame type. */
static void check_packet(GstBuffer *b, int width, int height, gboolean key)
{
    GstMapInfo map;
    int w = 0, hh = 0, k = -1;
    CHECK(gst_buffer_map(b, &map, GST_MAP_READ));
    CHECK(lh_packet_info(map.data, map.size, &w, &hh, &k) == LH_OK);
    CHECK(w == width && hh == height);
    CHECK(k == (key ? 1 : 0));
    CHECK(is_delta(b) == !key);
    gst_buffer_unmap(b, &map);
}

static gboolean same_picture(const lh_picture *out, const Picture *pic)
{
    int p, y;
    for (p = 0; p < 3; p++)
        for (y = 0; y < plane_height(p, pic->height); y++)
            if (memcmp(out->plane[p] + (size_t) y * (size_t) out->stride[p],
                       picture_plane(pic, p) + (size_t) y * (size_t) plane_width(p, pic->width),
                       (size_t) plane_width(p, pic->width)) != 0)
                return FALSE;
    return TRUE;
}

static void test_properties(void)
{
    GstElement *e = gst_element_factory_make("lighthaarenc", NULL);
    GParamSpecUInt *q, *g;
    guint quant = 0, intra = 0;
    CHECK(e != NULL);
    if (!e)
        return;
    g_object_get(e, "quant", &quant, "intra-period", &intra, NULL);
    CHECK(quant == 8 && intra == 12);
    q = G_PARAM_SPEC_UINT(g_object_class_find_property(G_OBJECT_GET_CLASS(e), "quant"));
    g = G_PARAM_SPEC_UINT(g_object_class_find_property(G_OBJECT_GET_CLASS(e), "intra-period"));
    CHECK(q->minimum == 0 && q->maximum == 255);
    CHECK(g->minimum == 1);
    g_object_set(e, "quant", 0u, "intra-period", 1u, NULL);
    g_object_get(e, "quant", &quant, "intra-period", &intra, NULL);
    CHECK(quant == 0 && intra == 1);
    gst_object_unref(e);
}

/* Output caps, packet headers and key frame flags over two groups. */
static void test_packets_and_key_frames(int width, int height)
{
    GstHarness *h = harness_new(width, height, 8, 4);
    Picture pic;
    GstCaps *caps;
    int n;
    for (n = 0; n < 10; n++) {
        GstBuffer *out;
        picture_make(&pic, width, height, (unsigned) n);
        out = encode_one(h, &pic, 0, n);
        CHECK(out != NULL);
        if (!out)
            break;
        check_packet(out, width, height, n % 4 == 0);
        gst_buffer_unref(out);
    }
    caps = gst_pad_get_current_caps(h->sinkpad);
    CHECK(caps != NULL);
    if (caps) {
        const GstStructure *s = gst_caps_get_structure(caps, 0);
        int w = 0, hh = 0, num = 0, den = 0;
        CHECK(gst_structure_has_name(s, "video/x-lighthaar"));
        CHECK(gst_structure_get_int(s, "width", &w) && w == width);
        CHECK(gst_structure_get_int(s, "height", &hh) && hh == height);
        CHECK(gst_structure_get_fraction(s, "framerate", &num, &den) && num == FPS && den == 1);
        gst_caps_unref(caps);
    }
    gst_harness_teardown(h);
}

/* quant=0: decoding the packets gives back the pictures exactly, whatever
 * the row padding of the input. */
static void test_lossless(int width, int height, int padding)
{
    GstHarness *h = harness_new(width, height, 0, 3);
    lh_decoder *dec = NULL;
    Picture pic;
    int n;
    CHECK(lh_decoder_create(&dec) == LH_OK);
    for (n = 0; n < 7; n++) {
        GstBuffer *out;
        GstMapInfo map;
        lh_picture decoded;
        picture_make(&pic, width, height, (unsigned) n * 3);
        out = encode_one(h, &pic, padding, n);
        CHECK(out != NULL);
        if (!out)
            break;
        CHECK(gst_buffer_map(out, &map, GST_MAP_READ));
        CHECK(lh_decode(dec, map.data, map.size, &decoded) == LH_OK);
        CHECK(same_picture(&decoded, &pic));
        gst_buffer_unmap(out, &map);
        gst_buffer_unref(out);
    }
    lh_decoder_destroy(dec);
    gst_harness_teardown(h);
}

/* An upstream force-key-unit event makes the next packet a key frame. */
static void test_force_key_unit(void)
{
    GstHarness *h = harness_new(64, 48, 8, 100);
    Picture pic;
    GstBuffer *out;
    int n;
    for (n = 0; n < 3; n++) {
        picture_make(&pic, 64, 48, (unsigned) n);
        out = encode_one(h, &pic, 0, n);
        CHECK(out != NULL && is_delta(out) == (n > 0));
        if (out)
            gst_buffer_unref(out);
    }
    CHECK(gst_harness_push_upstream_event(h, gst_video_event_new_upstream_force_key_unit(GST_CLOCK_TIME_NONE, TRUE, 1)));
    picture_make(&pic, 64, 48, 3);
    out = encode_one(h, &pic, 0, 3);
    CHECK(out != NULL);
    if (out) {
        check_packet(out, 64, 48, TRUE);
        gst_buffer_unref(out);
    }
    gst_harness_teardown(h);
}

/* After a flush the reference is gone on both sides: key frame again. */
static void test_flush(void)
{
    GstHarness *h = harness_new(64, 48, 8, 100);
    GstSegment segment;
    Picture pic;
    GstBuffer *out;
    int n;
    for (n = 0; n < 3; n++) {
        picture_make(&pic, 64, 48, (unsigned) n);
        out = encode_one(h, &pic, 0, n);
        CHECK(out != NULL);
        if (out)
            gst_buffer_unref(out);
    }
    CHECK(gst_harness_push_event(h, gst_event_new_flush_start()));
    CHECK(gst_harness_push_event(h, gst_event_new_flush_stop(TRUE)));
    gst_segment_init(&segment, GST_FORMAT_TIME);
    CHECK(gst_harness_push_event(h, gst_event_new_segment(&segment)));
    picture_make(&pic, 64, 48, 3);
    out = encode_one(h, &pic, 0, 0);
    CHECK(out != NULL);
    if (out) {
        check_packet(out, 64, 48, TRUE);
        gst_buffer_unref(out);
    }
    gst_harness_teardown(h);
}

int main(int argc, char **argv)
{
    GstPluginFeature *factory;
    gst_init(&argc, &argv);
    factory = gst_registry_find_feature(gst_registry_get(), "lighthaarenc", GST_TYPE_ELEMENT_FACTORY);
    if (!factory) {
        fprintf(stderr, "lighthaarenc not found: check GST_PLUGIN_PATH\n");
        return 1;
    }
    gst_object_unref(factory);
    test_properties();
    test_packets_and_key_frames(64, 48);
    test_packets_and_key_frames(33, 17);
    test_lossless(64, 48, 0);
    test_lossless(33, 17, 0);
    test_lossless(33, 17, 13);   /* rows longer than the picture */
    test_lossless(1, 1, 3);
    test_force_key_unit();
    test_flush();
    gst_deinit();
    if (failures) {
        fprintf(stderr, "test_gst_enc: %d failure(s)\n", failures);
        return 1;
    }
    printf("test_gst_enc: ok\n");
    return 0;
}
