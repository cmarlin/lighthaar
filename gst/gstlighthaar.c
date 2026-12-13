/* LightHaar - a small wavelet video codec.
 * Copyright (c) 2012-2026 Cyril Marlin and Mathieu Legris. MIT licence, see LICENSE.
 *
 * GStreamer plugin: lighthaarenc (video/x-raw I420 to video/x-lighthaar) and
 * lighthaardec (back).
 */
#include <gst/gst.h>

#include "gstlighthaardec.h"
#include "gstlighthaarenc.h"

#define LH_STR_(x) #x
#define LH_STR(x) LH_STR_(x)

/* GST_PLUGIN_DEFINE uses PACKAGE as the source package of the plugin. */
#define PACKAGE "lighthaar"

static gboolean
plugin_init (GstPlugin * plugin)
{
    if (!gst_element_register (plugin, "lighthaarenc", GST_RANK_PRIMARY, GST_TYPE_LIGHTHAAR_ENC))
        return FALSE;

    if (!gst_element_register (plugin, "lighthaardec", GST_RANK_PRIMARY, GST_TYPE_LIGHTHAAR_DEC))
        return FALSE;

    return TRUE;
}

GST_PLUGIN_DEFINE (GST_VERSION_MAJOR,
    GST_VERSION_MINOR,
    lighthaar,
    "LightHaar wavelet video codec",
    plugin_init,
    LH_STR (LH_VERSION_MAJOR) "." LH_STR (LH_VERSION_MINOR) "." LH_STR (LH_VERSION_PATCH),
    "MIT",
    "LightHaar",
    "lighthaar")
