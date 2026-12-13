/* LightHaar - a small wavelet video codec.
 * Copyright (c) 2012-2026 Cyril Marlin and Mathieu Legris. MIT licence, see LICENSE.
 *
 * lighthaardec: GStreamer video decoder element (video/x-lighthaar to
 * video/x-raw I420).
 */
#ifndef GST_LIGHTHAAR_DEC_H
#define GST_LIGHTHAAR_DEC_H

#include <gst/gst.h>
#include <gst/video/gstvideodecoder.h>

#include <lighthaar/lighthaar.h>

G_BEGIN_DECLS

#define GST_TYPE_LIGHTHAAR_DEC (gst_lighthaar_dec_get_type ())
#define GST_LIGHTHAAR_DEC(obj) (G_TYPE_CHECK_INSTANCE_CAST ((obj), GST_TYPE_LIGHTHAAR_DEC, GstLighthaarDec))
#define GST_IS_LIGHTHAAR_DEC(obj) (G_TYPE_CHECK_INSTANCE_TYPE ((obj), GST_TYPE_LIGHTHAAR_DEC))

typedef struct _GstLighthaarDec GstLighthaarDec;
typedef struct _GstLighthaarDecClass GstLighthaarDecClass;

/* Only touched from the streaming thread (and start/stop). */
struct _GstLighthaarDec {
    GstVideoDecoder parent;

    lh_decoder *decoder;   /* created by start(), destroyed by stop() */
    int width, height;     /* picture size from the input caps, 0 before */
};

struct _GstLighthaarDecClass {
    GstVideoDecoderClass parent_class;
};

GType gst_lighthaar_dec_get_type (void);

GST_DEBUG_CATEGORY_EXTERN (gst_lighthaar_dec_debug);

G_END_DECLS

#endif /* GST_LIGHTHAAR_DEC_H */
