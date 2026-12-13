/* LightHaar - a small wavelet video codec.
 * Copyright (c) 2012-2026 Cyril Marlin and Mathieu Legris. MIT licence, see LICENSE.
 *
 * lighthaarenc: GStreamer video encoder element (video/x-raw I420 to
 * video/x-lighthaar).
 */
#ifndef GST_LIGHTHAAR_ENC_H
#define GST_LIGHTHAAR_ENC_H

#include <gst/gst.h>
#include <gst/video/gstvideoencoder.h>

#include <lighthaar/lighthaar.h>

G_BEGIN_DECLS

#define GST_TYPE_LIGHTHAAR_ENC (gst_lighthaar_enc_get_type ())
#define GST_LIGHTHAAR_ENC(obj) (G_TYPE_CHECK_INSTANCE_CAST ((obj), GST_TYPE_LIGHTHAAR_ENC, GstLighthaarEnc))
#define GST_IS_LIGHTHAAR_ENC(obj) (G_TYPE_CHECK_INSTANCE_TYPE ((obj), GST_TYPE_LIGHTHAAR_ENC))
#define GST_LIGHTHAAR_ENC_CLASS(klass) \
    (G_TYPE_CHECK_CLASS_CAST ((klass), GST_TYPE_LIGHTHAAR_ENC, GstLighthaarEncClass))
#define GST_IS_LIGHTHAAR_ENC_CLASS(klass) (G_TYPE_CHECK_CLASS_TYPE ((klass), GST_TYPE_LIGHTHAAR_ENC))
#define GST_LIGHTHAAR_ENC_GET_CLASS(obj) \
    (G_TYPE_INSTANCE_GET_CLASS ((obj), GST_TYPE_LIGHTHAAR_ENC, GstLighthaarEncClass))

typedef struct _GstLighthaarEnc GstLighthaarEnc;
typedef struct _GstLighthaarEncClass GstLighthaarEncClass;

/* The properties are read under the object lock. Everything else is only
 * touched from the streaming thread. */struct _GstLighthaarEnc {
    GstVideoEncoder parent;

    /* properties */
    guint quant;          /* guarded by GST_OBJECT_LOCK */
    guint intra_period;   /* guarded by GST_OBJECT_LOCK */

    /* the values the encoder was created with */
    guint encoder_quant;
    guint encoder_intra_period;

    /* set by a flush: the next frame is a key frame, since a decoder
     * restarted by the flush has no reference picture left */
    gboolean force_keyframe;

    lh_encoder *encoder;  /* NULL outside the PLAYING state */
    GstVideoInfo input_info;
};

struct _GstLighthaarEncClass {
    GstVideoEncoderClass parent_class;
};

GType gst_lighthaar_enc_get_type (void);

GST_DEBUG_CATEGORY_EXTERN (gst_lighthaar_enc_debug);

G_END_DECLS

#endif /* GST_LIGHTHAAR_ENC_H */
