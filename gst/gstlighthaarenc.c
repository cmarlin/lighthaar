/* LightHaar - a small wavelet video codec.
 * Copyright (c) 2012-2026 Cyril Marlin and Mathieu Legris. MIT licence, see LICENSE.
 *
 * lighthaarenc: encodes video/x-raw (I420) into video/x-lighthaar packets,
 * one packet per input buffer. Each packet carries its own header, so every
 * buffer can be decoded on its own once the decoder has a key frame.
 */
#include "gstlighthaarenc.h"

GST_DEBUG_CATEGORY (gst_lighthaar_enc_debug);

enum {
    PROP_0,
    PROP_QUANT,
    PROP_INTRA_PERIOD
};

#define DEFAULT_QUANT 8
#define DEFAULT_INTRA_PERIOD 12

static GstStaticPadTemplate gst_lighthaar_enc_sink_template =
    GST_STATIC_PAD_TEMPLATE ("sink",
        GST_PAD_SINK,
        GST_PAD_ALWAYS,
        GST_STATIC_CAPS ("video/x-raw, format=I420, "
                         "width=[1,16384], height=[1,16384], framerate=(fraction)[0/1, 2147483647/1]")
    );

static GstStaticPadTemplate gst_lighthaar_enc_src_template =
    GST_STATIC_PAD_TEMPLATE ("src",
        GST_PAD_SRC,
        GST_PAD_ALWAYS,
        GST_STATIC_CAPS ("video/x-lighthaar, "
                         "width=[1,16384], height=[1,16384], framerate=(fraction)[0/1, 2147483647/1]")
    );

#define parent_class gst_lighthaar_enc_parent_class
G_DEFINE_TYPE (GstLighthaarEnc, gst_lighthaar_enc, GST_TYPE_VIDEO_ENCODER);

static void
gst_lighthaar_enc_destroy_encoder (GstLighthaarEnc * self)
{
    if (self->encoder) {
        lh_encoder_destroy (self->encoder);
        self->encoder = NULL;
    }
}

/* Creates the encoder for a picture size, with the current properties.
 * Streaming thread only. FALSE, with an error posted, on failure. */
static gboolean
gst_lighthaar_enc_create_encoder (GstLighthaarEnc * self, int width, int height)
{
    lh_encoder_config config;
    lh_encoder *encoder = NULL;
    guint quant, intra_period;
    lh_status status;

    lh_encoder_config_default (&config);
    config.width = width;
    config.height = height;
    GST_OBJECT_LOCK (self);
    quant = self->quant;
    intra_period = self->intra_period;
    GST_OBJECT_UNLOCK (self);
    config.quant = (int) quant;
    config.intra_period = (int) intra_period;

    status = lh_encoder_create (&config, &encoder);
    if (status != LH_OK) {
        GST_ELEMENT_ERROR (self, CORE, FAILED,
            ("Failed to create the LightHaar encoder for %dx%d", width, height),
            ("%s", lh_status_string (status)));
        return FALSE;
    }
    self->encoder = encoder;
    self->encoder_quant = quant;
    self->encoder_intra_period = intra_period;
    return TRUE;
}

/* A forced key frame starts a new group of pictures: the encoder is then
 * recreated if the properties changed, which applies them from this frame on.
 * Streaming thread only. FALSE, with an error posted, on failure. */
static gboolean
gst_lighthaar_enc_apply_properties (GstLighthaarEnc * self)
{
    guint quant, intra_period;
    gboolean changed;

    GST_OBJECT_LOCK (self);
    quant = self->quant;
    intra_period = self->intra_period;
    changed = quant != self->encoder_quant || intra_period != self->encoder_intra_period;
    GST_OBJECT_UNLOCK (self);
    if (!changed)
        return TRUE;

    GST_INFO_OBJECT (self, "quant %u, intra-period %u take effect at this key frame",
        quant, intra_period);
    gst_lighthaar_enc_destroy_encoder (self);
    return gst_lighthaar_enc_create_encoder (self, GST_VIDEO_INFO_WIDTH (&self->input_info),
                                             GST_VIDEO_INFO_HEIGHT (&self->input_info));
}

static gboolean
gst_lighthaar_enc_stop (GstVideoEncoder * encoder)
{
    gst_lighthaar_enc_destroy_encoder (GST_LIGHTHAAR_ENC (encoder));

    /* GstVideoEncoder has no default stop(): nothing to chain up to. */
    return TRUE;
}

static gboolean
gst_lighthaar_enc_set_format (GstVideoEncoder * encoder, GstVideoCodecState * state)
{
    GstLighthaarEnc *self = GST_LIGHTHAAR_ENC (encoder);
    GstVideoCodecState *output_state;
    GstStructure *structure;
    GstCaps *caps;
    gint num, denom;

    gst_lighthaar_enc_destroy_encoder (self);
    if (!gst_lighthaar_enc_create_encoder (self, GST_VIDEO_INFO_WIDTH (&state->info),
                                           GST_VIDEO_INFO_HEIGHT (&state->info)))
        return FALSE;
    self->input_info = state->info;

    /* The stream keeps the size, the frame rate and the aspect ratio of the
     * input; the picture size is written in every packet as well. */
    structure = gst_caps_get_structure (state->caps, 0);
    if (!gst_structure_get_fraction (structure, "framerate", &num, &denom)) {
        num = 0;
        denom = 1;
    }
    caps = gst_caps_new_simple ("video/x-lighthaar",
        "width", G_TYPE_INT, GST_VIDEO_INFO_WIDTH (&state->info),
        "height", G_TYPE_INT, GST_VIDEO_INFO_HEIGHT (&state->info),
        "framerate", GST_TYPE_FRACTION, num, denom,
        NULL);
    if (gst_structure_get_fraction (structure, "pixel-aspect-ratio", &num, &denom))
        gst_caps_set_simple (caps, "pixel-aspect-ratio", GST_TYPE_FRACTION, num, denom, NULL);

    /* The input state is the reference: without it the base class fills the
     * caps from an empty video info (width=0, height=0, framerate=0/1). */
    output_state = gst_video_encoder_set_output_state (encoder, caps, state);
    if (output_state)
        gst_video_codec_state_unref (output_state);

    /* Every input frame gives exactly one output buffer. */
    gst_video_encoder_set_latency (encoder, 0, 0);

    return TRUE;
}

static GstFlowReturn
gst_lighthaar_enc_handle_frame (GstVideoEncoder * encoder, GstVideoCodecFrame * frame)
{
    GstLighthaarEnc *self = GST_LIGHTHAAR_ENC (encoder);
    GstVideoFrame input;
    GstMapInfo output;
    lh_picture picture;
    size_t size = 0;
    int keyframe = 0;
    int force_keyframe;
    GstFlowReturn ret = GST_FLOW_OK;
    int i;

    if (!gst_video_frame_map (&input, &self->input_info, frame->input_buffer, GST_MAP_READ)) {
        GST_ELEMENT_ERROR (self, CORE, FAILED, ("Failed to map the input frame"), (NULL));
        gst_video_codec_frame_unref (frame);
        return GST_FLOW_ERROR;
    }

    force_keyframe = GST_VIDEO_CODEC_FRAME_IS_FORCE_KEYFRAME (frame) || self->force_keyframe ? 1 : 0;
    self->force_keyframe = FALSE;
    if (force_keyframe && !gst_lighthaar_enc_apply_properties (self)) {
        ret = GST_FLOW_ERROR;
        goto done;
    }

    picture.width = GST_VIDEO_FRAME_WIDTH (&input);
    picture.height = GST_VIDEO_FRAME_HEIGHT (&input);
    for (i = 0; i < 3; i++) {
        picture.plane[i] = GST_VIDEO_FRAME_PLANE_DATA (&input, i);
        picture.stride[i] = GST_VIDEO_FRAME_PLANE_STRIDE (&input, i);
    }

    ret = gst_video_encoder_allocate_output_frame (encoder, frame, lh_encoder_max_packet_size (self->encoder));
    if (ret != GST_FLOW_OK)
        goto done;

    if (!gst_buffer_map (frame->output_buffer, &output, GST_MAP_WRITE)) {
        GST_ELEMENT_ERROR (self, CORE, FAILED, ("Failed to map the output buffer"), (NULL));
        ret = GST_FLOW_ERROR;
        goto done;
    }
    {
        const lh_status status = lh_encode (self->encoder, &picture, force_keyframe,
                                            (uint8_t *) output.data, output.size, &size, &keyframe);
        gst_buffer_unmap (frame->output_buffer, &output);
        if (status != LH_OK) {
            GST_ELEMENT_ERROR (self, STREAM, ENCODE, ("Failed to encode the frame"),
                               ("%s", lh_status_string (status)));
            ret = GST_FLOW_ERROR;
            goto done;
        }
    }
    gst_buffer_set_size (frame->output_buffer, (gssize) size);

    if (keyframe)
        GST_VIDEO_CODEC_FRAME_SET_SYNC_POINT (frame);
    GST_DEBUG_OBJECT (self, "encoded %ux%u %s frame, %u byte(s)",
        GST_VIDEO_INFO_WIDTH (&self->input_info), GST_VIDEO_INFO_HEIGHT (&self->input_info),
        keyframe ? "key" : "delta", (guint) size);

done:
    gst_video_frame_unmap (&input);
    /* Not finished: the frame is ours to release. */
    if (ret != GST_FLOW_OK)
        gst_video_codec_frame_unref (frame);
    else
        ret = gst_video_encoder_finish_frame (encoder, frame);
    return ret;
}

static gboolean
gst_lighthaar_enc_flush (GstVideoEncoder * encoder)
{
    /* The reference picture is lost on both sides: the next frame must not
     * depend on it. */
    GST_LIGHTHAAR_ENC (encoder)->force_keyframe = TRUE;

    /* GstVideoEncoder has no default flush(): nothing to chain up to. */
    return TRUE;
}

static gboolean
gst_lighthaar_enc_propose_allocation (GstVideoEncoder * encoder, GstQuery * query)
{
    /* Any stride is accepted: the picture is built from the GstVideoMeta. */
    gst_query_add_allocation_meta (query, GST_VIDEO_META_API_TYPE, NULL);

    return GST_VIDEO_ENCODER_CLASS (parent_class)->propose_allocation (encoder, query);
}

static void
gst_lighthaar_enc_set_property (GObject * object, guint prop_id, const GValue * value, GParamSpec * pspec)
{
    GstLighthaarEnc *self = GST_LIGHTHAAR_ENC (object);

    switch (prop_id) {
    case PROP_QUANT:
        GST_OBJECT_LOCK (self);
        self->quant = g_value_get_uint (value);
        GST_OBJECT_UNLOCK (self);
        break;
    case PROP_INTRA_PERIOD:
        GST_OBJECT_LOCK (self);
        self->intra_period = g_value_get_uint (value);
        GST_OBJECT_UNLOCK (self);
        break;
    default:
        G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
        break;
    }
}

static void
gst_lighthaar_enc_get_property (GObject * object, guint prop_id, GValue * value, GParamSpec * pspec)
{
    GstLighthaarEnc *self = GST_LIGHTHAAR_ENC (object);

    switch (prop_id) {
    case PROP_QUANT:
        GST_OBJECT_LOCK (self);
        g_value_set_uint (value, self->quant);
        GST_OBJECT_UNLOCK (self);
        break;
    case PROP_INTRA_PERIOD:
        GST_OBJECT_LOCK (self);
        g_value_set_uint (value, self->intra_period);
        GST_OBJECT_UNLOCK (self);
        break;
    default:
        G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
        break;
    }
}

static void
gst_lighthaar_enc_dispose (GObject * object)
{
    gst_lighthaar_enc_destroy_encoder (GST_LIGHTHAAR_ENC (object));

    G_OBJECT_CLASS (parent_class)->dispose (object);
}

static void
gst_lighthaar_enc_init (GstLighthaarEnc * self)
{
    gst_video_info_init (&self->input_info);
}

static void
gst_lighthaar_enc_class_init (GstLighthaarEncClass * klass)
{
    GstVideoEncoderClass *encoder_class = GST_VIDEO_ENCODER_CLASS (klass);
    GstElementClass *element_class = GST_ELEMENT_CLASS (klass);
    GObjectClass *gobject_class = G_OBJECT_CLASS (klass);

    GST_DEBUG_CATEGORY_INIT (gst_lighthaar_enc_debug, "lighthaarenc", 0, "LightHaar video encoder");

    gobject_class->set_property = gst_lighthaar_enc_set_property;
    gobject_class->get_property = gst_lighthaar_enc_get_property;
    gobject_class->dispose = gst_lighthaar_enc_dispose;

    g_object_class_install_property (gobject_class, PROP_QUANT,
        g_param_spec_uint ("quant", "Quantiser",
            "Quantisation step, 0 is lossless. Takes effect at the next format change "
            "or at the next forced key frame",
            0, 255, DEFAULT_QUANT,
            G_PARAM_READWRITE | G_PARAM_CONSTRUCT | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property (gobject_class, PROP_INTRA_PERIOD,
        g_param_spec_uint ("intra-period", "Intra period",
            "One key frame every N frames (1: key frames only). Takes effect at the "
            "next format change or at the next forced key frame",
            1, G_MAXINT, DEFAULT_INTRA_PERIOD,
            G_PARAM_READWRITE | G_PARAM_CONSTRUCT | G_PARAM_STATIC_STRINGS));

    encoder_class->stop = gst_lighthaar_enc_stop;
    encoder_class->set_format = gst_lighthaar_enc_set_format;
    encoder_class->handle_frame = gst_lighthaar_enc_handle_frame;
    encoder_class->flush = gst_lighthaar_enc_flush;
    encoder_class->propose_allocation = gst_lighthaar_enc_propose_allocation;

    gst_element_class_add_static_pad_template (element_class, &gst_lighthaar_enc_sink_template);
    gst_element_class_add_static_pad_template (element_class, &gst_lighthaar_enc_src_template);

    gst_element_class_set_static_metadata (element_class, "LightHaar video encoder",
        "Codec/Encoder/Video",
        "Encodes video/x-raw (I420) into LightHaar packets",
        "Cyril Marlin and Mathieu Legris");
}
