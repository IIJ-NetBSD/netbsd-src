/*	$NetBSD: radeon_latte_display.c,v 1.1 2027/01/01 19:19:01 jmcneill Exp $	*/

/*
 * Copyright 2026 Jared McNeill.
 *
 * Permission is hereby granted, free of charge, to any person obtaining a
 * copy of this software and associated documentation files (the "Software"),
 * to deal in the Software without restriction, including without limitation
 * the rights to use, copy, modify, merge, publish, distribute, sublicense,
 * and/or sell copies of the Software, and to permit persons to whom the
 * Software is furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in
 * all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.  IN NO EVENT SHALL
 * THE COPYRIGHT HOLDER(S) OR AUTHOR(S) BE LIABLE FOR ANY CLAIM, DAMAGES OR
 * OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE,
 * ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR
 * OTHER DEALINGS IN THE SOFTWARE.
 *
 * Authors: Jared McNeill
 */

#include <sys/cdefs.h>
__KERNEL_RCSID(0, "$NetBSD: radeon_latte_display.c,v 1.1 2027/01/01 19:19:01 jmcneill Exp $");

#include <drm/drm_crtc_helper.h>
#include <drm/drm_fb_helper.h>
#include <drm/drm_probe_helper.h>
#include <drm/drm_vblank.h>
#include <drm/radeon_drm.h>

#include "atom.h"
#include "radeon.h"
#include "radeon_asic.h"
#include "radeon_mode.h"

#define DEBUG_MODESET		0

#define	LATTE_MODE_W		1280
#define	LATTE_MODE_H		720

static const struct drm_display_mode latte_mode = {
	DRM_MODE("1280x720", DRM_MODE_TYPE_DRIVER | DRM_MODE_TYPE_PREFERRED,
	    74250, 1280, 1390,
	    1430, 1650, 0, 720, 725, 730, 750, 0,
	    DRM_MODE_FLAG_PHSYNC | DRM_MODE_FLAG_PVSYNC)
};

/*
 * Connector
 */

static int latte_connector_get_modes(struct drm_connector *connector)
{
	struct drm_display_mode *mode;

	mode = drm_mode_duplicate(connector->dev, &latte_mode);
	if (mode == NULL)
		return 0;

	drm_mode_probed_add(connector, mode);
	return 1;
}

static int latte_connector_mode_valid(struct drm_connector *connector,
    struct drm_display_mode *mode)
{
	if (mode->hdisplay == LATTE_MODE_W &&
	    mode->vdisplay == LATTE_MODE_H &&
	    drm_mode_vrefresh(mode) == 60)
		return MODE_OK;

	return MODE_BAD;
}

static const struct drm_connector_helper_funcs latte_connector_helper_funcs = {
	.get_modes = latte_connector_get_modes,
	.mode_valid = latte_connector_mode_valid,
};

static enum drm_connector_status latte_connector_detect(
    struct drm_connector *connector, bool force)
{
	return connector_status_connected;
}

static const struct drm_connector_funcs latte_connector_funcs = {
	.dpms = drm_helper_connector_dpms,
	.detect = latte_connector_detect,
	.fill_modes = drm_helper_probe_single_connector_modes,
	.destroy = drm_connector_cleanup,
};

/*
 * Encoder
 */

static void latte_encoder_dpms(struct drm_encoder *encoder, int mode)
{
}

static void latte_encoder_prepare(struct drm_encoder *encoder)
{
}

static void latte_encoder_commit(struct drm_encoder *encoder)
{
}

static void latte_encoder_mode_set(struct drm_encoder *encoder,
    struct drm_display_mode *mode, struct drm_display_mode *adjusted_mode)
{
}

static bool latte_encoder_mode_fixup(struct drm_encoder *encoder,
    const struct drm_display_mode *mode,
    struct drm_display_mode *adjusted_mode)
{
	return true;
}

static const struct drm_encoder_helper_funcs latte_encoder_helper_funcs = {
	.dpms = latte_encoder_dpms,
	.prepare = latte_encoder_prepare,
	.commit = latte_encoder_commit,
	.mode_set = latte_encoder_mode_set,
	.mode_fixup = latte_encoder_mode_fixup,
};

static const struct drm_encoder_funcs latte_encoder_funcs = {
	.destroy = radeon_enc_destroy,
};

/*
 * CRTC
 */

static void latte_crtc_dpms(struct drm_crtc *crtc, int mode)
{
	struct radeon_crtc *radeon_crtc = to_radeon_crtc(crtc);

	if (mode == DRM_MODE_DPMS_ON) {
		if (!radeon_crtc->enabled) {
			radeon_crtc->enabled = true;
			drm_crtc_vblank_on(crtc);
		}
	} else if (radeon_crtc->enabled) {
		drm_crtc_vblank_off(crtc);
		radeon_crtc->enabled = false;
	}
}

static void latte_crtc_prepare(struct drm_crtc *crtc)
{
}

static void latte_crtc_commit(struct drm_crtc *crtc)
{
}

static bool latte_crtc_mode_fixup(struct drm_crtc *crtc,
    const struct drm_display_mode *mode,
    struct drm_display_mode *adjusted_mode)
{
	return mode->hdisplay == LATTE_MODE_W &&
	       mode->vdisplay == LATTE_MODE_H;
}

static int latte_crtc_mode_set(struct drm_crtc *crtc,
    struct drm_display_mode *mode, struct drm_display_mode *adjusted_mode,
    int x, int y, struct drm_framebuffer *old_fb)
{
	struct radeon_crtc *radeon_crtc = to_radeon_crtc(crtc);

	radeon_crtc->hw_mode = *adjusted_mode;

#if DEBUG_MODESET
	return 0;
#else
	return atombios_crtc_set_base(crtc, x, y, old_fb);
#endif
}

#if DEBUG_MODESET
static int latte_crtc_mode_set_base(struct drm_crtc *crtc, int x, int y,
    struct drm_framebuffer *old_fb)
{
	return 0;
}

static int latte_crtc_mode_set_base_atomic(struct drm_crtc *crtc,
    struct drm_framebuffer *fb, int x, int y, enum mode_set_atomic state)
{
	return 0;
}
#endif

static void latte_crtc_disable(struct drm_crtc *crtc)
{
}

static const struct drm_crtc_helper_funcs latte_crtc_helper_funcs = {
	.dpms = latte_crtc_dpms,
	.prepare = latte_crtc_prepare,
	.commit = latte_crtc_commit,
	.mode_fixup = latte_crtc_mode_fixup,
	.mode_set = latte_crtc_mode_set,
#if DEBUG_MODESET
	.mode_set_base = latte_crtc_mode_set_base,
	.mode_set_base_atomic = latte_crtc_mode_set_base_atomic,
#else
	.mode_set_base = atombios_crtc_set_base,
	.mode_set_base_atomic = atombios_crtc_set_base_atomic,
#endif
	.disable = latte_crtc_disable,
};

/*
 * Public interface
 */

void latte_init_crtc(struct drm_device *dev, struct radeon_crtc *radeon_crtc)
{
	radeon_crtc->crtc_offset = radeon_crtc->crtc_id == 0 ? 0 :
	    (AVIVO_D2CRTC_H_TOTAL - AVIVO_D1CRTC_H_TOTAL);
	drm_crtc_helper_add(&radeon_crtc->base, &latte_crtc_helper_funcs);
}

bool latte_setup_enc_conn(struct drm_device *dev)
{
	struct radeon_encoder *renc;
	struct radeon_connector *rc;

	renc = kzalloc(sizeof(*renc), GFP_KERNEL);
	if (renc == NULL)
		return false;
	renc->encoder_enum = ENCODER_OBJECT_ID_INTERNAL_KLDSCP_TMDS1;
	renc->encoder_id = ENCODER_OBJECT_ID_INTERNAL_KLDSCP_TMDS1;
	renc->devices = ATOM_DEVICE_DFP1_SUPPORT;
	renc->rmx_type = RMX_OFF;
	renc->underscan_type = UNDERSCAN_OFF;
	drm_encoder_init(dev, &renc->base, &latte_encoder_funcs,
	    DRM_MODE_ENCODER_TMDS, NULL);
	drm_encoder_helper_add(&renc->base, &latte_encoder_helper_funcs);
	renc->base.possible_crtcs = 0x1;

	rc = kzalloc(sizeof(*rc), GFP_KERNEL);
	if (rc == NULL)
		return false;
	rc->connector_id = 0;
	rc->devices = ATOM_DEVICE_DFP1_SUPPORT;
	rc->hpd.hpd = RADEON_HPD_NONE;
	rc->dac_load_detect = false;
	drm_connector_init(dev, &rc->base, &latte_connector_funcs,
	    DRM_MODE_CONNECTOR_HDMIA);
	drm_connector_helper_add(&rc->base, &latte_connector_helper_funcs);
	rc->base.polled = 0;
	rc->base.interlace_allowed = false;
	rc->base.doublescan_allowed = false;
	drm_connector_attach_encoder(&rc->base, &renc->base);

	return drm_connector_register(&rc->base) == 0;
}
