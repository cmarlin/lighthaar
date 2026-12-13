/* LightHaar - a small wavelet video codec.
 * Copyright (c) 2012-2026 Cyril Marlin and Mathieu Legris. MIT licence, see LICENSE.
 *
 * lighthaardec: decodes video/x-lighthaar packets (one per buffer, as
 * lighthaarenc produces them) into video/x-raw I420.
 *
 * A packet of another size than the caps is a fatal error; a damaged packet
 * is dropped and counted against max-errors; inter packets without a
 * reference (start of stream, after a flush) are dropped silently.
 *
 * GStreamer notes, checked against GStreamer 1.20:
 * - GstVideoDecoderClass has NO default start, stop, set_format,
 *   handle_frame or flush: never chain up to them. It does have a default
 *   decide_allocation (chained up below).
 * - handle_frame owns `frame`: every path must end in exactly one of
 *   gst_video_decoder_finish_frame(), gst_video_decoder_drop_frame() or
 *   gst_video_decoder_release_frame() (they consume the reference), or in
 *   GST_VIDEO_DECODER_ERROR() followed by one of them.
 */
#include "gstlighthaardec.h"

#include <gst/video/gstvideometa.h>
#include <gst/video/gstvideopool.h>

#include <string.h>

GST_DEBUG_CATEGORY (gst_lighthaar_dec_debug);
#define GST_CAT_DEFAULT gst_lighthaar_dec_debug

static GstStaticPadTemplate gst_lighthaar_dec_sink_template =
    GST_STATIC_PAD_TEMPLATE ("sink",
        GST_PAD_SINK,
        GST_PAD_ALWAYS,
        GST_STATIC_CAPS ("video/x-lighthaar, "
                         "width=(int)[1,16384], height=(int)[1,16384]")
    );

static GstStaticPadTemplate gst_lighthaar_dec_src_template =
    GST_STATIC_PAD_TEMPLATE ("src",
        GST_PAD_SRC,
        GST_PAD_ALWAYS,
        GST_STATIC_CAPS ("video/x-raw, format=I420, "
                         "width=(int)[1,16384], height=(int)[1,16384], "
                         "framerate=(fraction)[0/1, 2147483647/1]")
    );

#define parent_class gst_lighthaar_dec_parent_class
G_DEFINE_TYPE (GstLighthaarDec, gst_lighthaar_dec, GST_TYPE_VIDEO_DECODER);

static gboolean
gst_lighthaar_dec_start (GstVideoDecoder * decoder)
{
    GstLighthaarDec *self = GST_LIGHTHAAR_DEC (decoder);
    lh_status status = lh_decoder_create (&self->decoder);

    if (status != LH_OK) {
        GST_ELEMENT_ERROR (self, CORE, FAILED, ("Failed to create the LightHaar decoder"),
            ("%s", lh_status_string (status)));
        return FALSE;
    }
    self->width = 0;
    self->height = 0;
    return TRUE;
}

static gboolean
gst_lighthaar_dec_stop (GstVideoDecoder * decoder)
{
    GstLighthaarDec *self = GST_LIGHTHAAR_DEC (decoder);

    if (self->decoder) {
        lh_decoder_destroy (self->decoder);
        self->decoder = NULL;
    }
    return TRUE;
}

/* New input caps. */
static gboolean
gst_lighthaar_dec_set_format (GstVideoDecoder * decoder, GstVideoCodecState * state)
{
    GstLighthaarDec *self = GST_LIGHTHAAR_DEC (decoder);
    GstVideoCodecState *output_state;
    GstStructure *structure;
    gint width = 0, height = 0;
    lh_status status;

    structure = gst_caps_get_structure (state->caps, 0);
    if (!gst_structure_get_int (structure, "width", &width) ||
        !gst_structure_get_int (structure, "height", &height) || width < 1 || height < 1) {
        GST_ELEMENT_ERROR (self, CORE, NEGOTIATION,
            ("video/x-lighthaar caps without a valid width or height"), (NULL));
        return FALSE;
    }

    /* A packet larger than the caps then fails before any allocation. */
    status = lh_decoder_set_max_size (self->decoder, width, height);
    if (status != LH_OK) {
        GST_ELEMENT_ERROR (self, CORE, FAILED,
            ("Failed to set the maximum picture size to %dx%d", width, height),
            ("%s", lh_status_string (status)));
        return FALSE;
    }
    self->width = width;
    self->height = height;

    /* The input state is the reference: it carries the frame rate. */
    output_state = gst_video_decoder_set_output_state (decoder, GST_VIDEO_FORMAT_I420,
                                                       (guint) width, (guint) height, state);
    if (output_state)
        gst_video_codec_state_unref (output_state);

    return gst_video_decoder_negotiate (decoder);
}

/* One packet in, at most one picture out. */
static GstFlowReturn
gst_lighthaar_dec_handle_frame (GstVideoDecoder * decoder, GstVideoCodecFrame * frame)
{
    GstLighthaarDec *self = GST_LIGHTHAAR_DEC (decoder);
    GstVideoCodecState *output_state;
    GstVideoFrame output;
    GstMapInfo input;
    lh_picture picture;
    int width = 0, height = 0;
    int p, y;
    GstFlowReturn ret = GST_FLOW_OK;

    if (!gst_buffer_map (frame->input_buffer, &input, GST_MAP_READ)) {
        GST_ELEMENT_ERROR (self, CORE, FAILED, ("Failed to map the input buffer"), (NULL));
        gst_video_decoder_release_frame (decoder, frame);
        return GST_FLOW_ERROR;
    }

    /* An unreadable header is a damaged packet: tolerated like any other
     * decoding error (max-errors), the stream goes on. */
    if (lh_packet_info (input.data, input.size, &width, &height, NULL) != LH_OK) {
        gst_buffer_unmap (frame->input_buffer, &input);
        GST_VIDEO_DECODER_ERROR (decoder, 1, STREAM, DECODE,
            ("Damaged packet header"), ("%" G_GSIZE_FORMAT " bytes", gst_buffer_get_size (frame->input_buffer)), ret);
        gst_video_decoder_drop_frame (decoder, frame);
        return ret;
    }
    /* Every packet is self-describing: its size must match the caps. */
    if (width != self->width || height != self->height) {
        GST_ELEMENT_ERROR (self, STREAM, DECODE,
            ("Packet of %dx%d, expected %dx%d", width, height, self->width, self->height),
            ("The packet does not match the stream size"));
        gst_buffer_unmap (frame->input_buffer, &input);
        gst_video_decoder_release_frame (decoder, frame);
        return GST_FLOW_ERROR;
    }

    {
        const lh_status status = lh_decode (self->decoder, input.data, input.size, &picture);

        gst_buffer_unmap (frame->input_buffer, &input);
        if (status == LH_ERR_NEED_KEYFRAME) {
            /* Inter frame without a reference (start of the stream, seek or
             * flush): not an error, the picture is simply lost. */
            GST_DEBUG_OBJECT (self, "no reference picture: frame dropped");
            gst_video_decoder_drop_frame (decoder, frame);
            return GST_FLOW_OK;
        }
        if (status != LH_OK) {
            GST_VIDEO_DECODER_ERROR (decoder, 1, STREAM, DECODE,
                ("Failed to decode the frame"), ("%s", lh_status_string (status)), ret);
            gst_video_decoder_drop_frame (decoder, frame);
            return ret;
        }
    }

    /* The decoded picture is owned by the library until the next call:
     * copy it into the output frame, row by row (the strides differ). */
    ret = gst_video_decoder_allocate_output_frame (decoder, frame);
    if (ret != GST_FLOW_OK) {
        gst_video_decoder_release_frame (decoder, frame);
        return ret;
    }
    output_state = gst_video_decoder_get_output_state (decoder);
    if (!output_state ||
        !gst_video_frame_map (&output, &output_state->info, frame->output_buffer, GST_MAP_WRITE)) {
        GST_ELEMENT_ERROR (self, CORE, FAILED, ("Failed to map the output buffer"), (NULL));
        if (output_state)
            gst_video_codec_state_unref (output_state);
        gst_video_decoder_release_frame (decoder, frame);
        return GST_FLOW_ERROR;
    }
    /* Chroma planes are (w+1)/2 x (h+1)/2. */
    for (p = 0; p < 3; p++) {
        guint8 *dst = GST_VIDEO_FRAME_PLANE_DATA (&output, p);
        const int dstride = GST_VIDEO_FRAME_PLANE_STRIDE (&output, p);
        const int w = p ? (picture.width + 1) / 2 : picture.width;
        const int h = p ? (picture.height + 1) / 2 : picture.height;
        for (y = 0; y < h; y++)
            memcpy (dst + (size_t) y * (size_t) dstride,
                    picture.plane[p] + (size_t) y * (size_t) picture.stride[p],
                    (size_t) w);
    }
    gst_video_frame_unmap (&output);
    gst_video_codec_state_unref (output_state);
    GST_DEBUG_OBJECT (self, "decoded %dx%d frame", picture.width, picture.height);

    return gst_video_decoder_finish_frame (decoder, frame);
}

/* Seek or flush: the reference picture is gone. Decoding resumes at the
 * next key frame (the encoder sends one after its own flush). */
static gboolean
gst_lighthaar_dec_flush (GstVideoDecoder * decoder)
{
    GstLighthaarDec *self = GST_LIGHTHAAR_DEC (decoder);
    lh_decoder *decoder_new = NULL;
    lh_status status;

    /* The library has no reset: a new decoder has no reference picture. */
    lh_decoder_destroy (self->decoder);
    self->decoder = NULL;
    status = lh_decoder_create (&decoder_new);
    if (status == LH_OK && self->width > 0)
        status = lh_decoder_set_max_size (decoder_new, self->width, self->height);
    if (status != LH_OK) {
        if (decoder_new)
            lh_decoder_destroy (decoder_new);
        GST_ELEMENT_ERROR (self, CORE, FAILED, ("Failed to reset the LightHaar decoder"),
            ("%s", lh_status_string (status)));
        return FALSE;
    }
    self->decoder = decoder_new;

    /* GstVideoDecoder has no default flush(): nothing to chain up to. */
    return TRUE;
}

/* Downstream may take pictures with any strides when it knows GstVideoMeta. */
static gboolean
gst_lighthaar_dec_decide_allocation (GstVideoDecoder * decoder, GstQuery * query)
{
    GstBufferPool *pool = NULL;
    GstStructure *config;

    if (!GST_VIDEO_DECODER_CLASS (parent_class)->decide_allocation (decoder, query))
        return FALSE;

    if (gst_query_get_n_allocation_pools (query) > 0)
        gst_query_parse_nth_allocation_pool (query, 0, &pool, NULL, NULL, NULL);
    if (!pool)
        return TRUE;
    config = gst_buffer_pool_get_config (pool);
    if (gst_query_find_allocation_meta (query, GST_VIDEO_META_API_TYPE, NULL))
        gst_buffer_pool_config_add_option (config, GST_BUFFER_POOL_OPTION_VIDEO_META);
    gst_buffer_pool_set_config (pool, config);
    gst_object_unref (pool);
    return TRUE;
}

static void
gst_lighthaar_dec_class_init (GstLighthaarDecClass * klass)
{
    GstVideoDecoderClass *decoder_class = GST_VIDEO_DECODER_CLASS (klass);
    GstElementClass *element_class = GST_ELEMENT_CLASS (klass);

    GST_DEBUG_CATEGORY_INIT (gst_lighthaar_dec_debug, "lighthaardec", 0, "LightHaar video decoder");

    decoder_class->start = gst_lighthaar_dec_start;
    decoder_class->stop = gst_lighthaar_dec_stop;
    decoder_class->set_format = gst_lighthaar_dec_set_format;
    decoder_class->handle_frame = gst_lighthaar_dec_handle_frame;
    decoder_class->flush = gst_lighthaar_dec_flush;
    decoder_class->decide_allocation = gst_lighthaar_dec_decide_allocation;

    gst_element_class_add_static_pad_template (element_class, &gst_lighthaar_dec_sink_template);
    gst_element_class_add_static_pad_template (element_class, &gst_lighthaar_dec_src_template);

    gst_element_class_set_static_metadata (element_class, "LightHaar video decoder",
        "Codec/Decoder/Video",
        "Decodes LightHaar packets into video/x-raw (I420)",
        "Cyril Marlin and Mathieu Legris");
}

static void
gst_lighthaar_dec_init (GstLighthaarDec * self)
{
    /* One complete packet per buffer: no parsing needed. */
    gst_video_decoder_set_packetized (GST_VIDEO_DECODER (self), TRUE);
    self->decoder = NULL;
    self->width = 0;
    self->height = 0;
}
