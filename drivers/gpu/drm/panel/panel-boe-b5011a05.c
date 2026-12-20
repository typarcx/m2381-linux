// SPDX-License-Identifier: GPL-2.0-only
/*
 * DRM panel driver for the Meizu 20 (m2381) BOE AMOLED panel (PanelID
 * B5011A05, FHD+ 1080x2400, DSC command mode).
 *
 * Skeleton: panel-nt37290-boe.c (Chalkin, Meizu 20 Inf sister device).
 * Init sequence: vendor DTB panel-boe-cmd.dts on-command stream
 * (meizu20-m1/tools/panel-boe-meizu20-seq.h), decoded verbatim.
 *
 * Production paths only.  The r22 experiment code (debugfs knobs, register
 * snapshots, wake-mask/cycle probes, bloff/d28 screen-off workarounds) was
 * used to establish the facts below and has been removed after the fixes
 * landed:
 *
 *  - DDIC fixed mosaic on white content: the DDIC loses its demura/OTP-class
 *    block compensation across a non-cold re-enable.  The cure is a true
 *    cold start on every enable: cut the rails (they are regulator-boot-on,
 *    so a warm reset leaves them powered), discharge 30 ms, then run the
 *    stock VDDIO 5 ms -> VDD 5 ms -> VCI 10 ms ramp and the stock reset
 *    sequence (high 10 / low 10 / high 10 ms).
 *  - Real sleep is cold-boot equivalent: unprepare parks reset and cuts all
 *    rails, so prepare() always replays the full cold sequence.
 *  - DSC must be configured (compression mode + PPS) around the ON table as
 *    below; the stock session sends the PPS after the full ON table.
 *  - The first DCS read after a cold enable returns -ENODATA; the sanity
 *    check schedules a display restart and its second pass establishes the
 *    working session.
 *  - Backlight is a DCS 0x51 write in LP; the first write after enable can
 *    race the DPU's first command-mode transfer, so failures are deferred
 *    to a workqueue instead of failing the sysfs write.
 */

#include <linux/backlight.h>
#include <linux/delay.h>
#include <linux/gpio/consumer.h>
#include <linux/regulator/consumer.h>
#include <linux/of.h>
#include <linux/mod_devicetable.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/notifier.h>
#include <linux/sysfs.h>
#include <linux/workqueue.h>
#include <linux/boe_b5011a05_panel.h>

#include <drm/display/drm_dsc.h>
#include <drm/display/drm_dsc_helper.h>
#include <drm/drm_atomic.h>
#include <drm/drm_atomic_helper.h>
#include <drm/drm_connector.h>
#include <drm/drm_crtc.h>
#include <drm/drm_drv.h>
#include <drm/drm_mipi_dsi.h>
#include <drm/drm_modes.h>
#include <drm/drm_modeset_lock.h>
#include <drm/drm_panel.h>
#include <drm/drm_probe_helper.h>

/* Minimum DCS backlight value; factory-first aligned (2026-10-04 user call):
 * stock flyme anchors 15/4095 DCS at its lowest slider step (S2), so the
 * floor follows the factory value instead of the older 50. */
#define BOE_B5011A05_BL_MIN_BRIGHTNESS 15

static BLOCKING_NOTIFIER_HEAD(boe_b5011a05_panel_notifier);
static DEFINE_MUTEX(boe_b5011a05_panel_event_lock);

int boe_b5011a05_panel_register_notifier(struct notifier_block *nb)
{
	int ret;

	mutex_lock(&boe_b5011a05_panel_event_lock);
	ret = blocking_notifier_chain_register(&boe_b5011a05_panel_notifier, nb);
	mutex_unlock(&boe_b5011a05_panel_event_lock);

	return ret;
}
EXPORT_SYMBOL_GPL(boe_b5011a05_panel_register_notifier);

int boe_b5011a05_panel_unregister_notifier(struct notifier_block *nb)
{
	int ret;

	mutex_lock(&boe_b5011a05_panel_event_lock);
	ret = blocking_notifier_chain_unregister(&boe_b5011a05_panel_notifier,
						 nb);
	mutex_unlock(&boe_b5011a05_panel_event_lock);

	return ret;
}
EXPORT_SYMBOL_GPL(boe_b5011a05_panel_unregister_notifier);

static void boe_b5011a05_panel_notify(unsigned long event)
{
	mutex_lock(&boe_b5011a05_panel_event_lock);
	blocking_notifier_call_chain(&boe_b5011a05_panel_notifier, event, NULL);
	mutex_unlock(&boe_b5011a05_panel_event_lock);
}

struct boe_b5011a05 {
	struct drm_panel panel;
	struct mipi_dsi_device *dsi;
	struct drm_dsc_config dsc;
	struct drm_connector *connector;
	struct gpio_desc *reset_gpio;
	struct regulator_bulk_data *supplies;
	struct delayed_work recovery_work;
	bool recovery_in_progress;
	bool recovery_scheduled;
	bool panel_enabled;
	struct delayed_work bl_work;
	unsigned int bl_retries;
	struct delayed_work esd_work;
	unsigned int esd_failures;
	int cur_profile;	/* last replayed refresh-rate profile */
	int aod_mode;		/* 0 = normal, 1 = AOD low, 2 = AOD high */
};

static const struct regulator_bulk_data boe_b5011a05_supplies[] = {
	{ .supply = "vddio" },
	{ .supply = "vdd" },
	{ .supply = "vci" },
};

enum boe_b5011a05_supply_index {
	BOE_B5011A05_VDDIO,
	BOE_B5011A05_VDD,
	BOE_B5011A05_VCI,
};

static const int boe_b5011a05_supply_loads[] = {
	[BOE_B5011A05_VDDIO] = 200000,
	[BOE_B5011A05_VDD] = 299000,
	[BOE_B5011A05_VCI] = 10000,
};

struct boe_b5011a05_cmd {
	u8 dt;
	u16 delay;
	u8 len;
	u8 data[24];
};

/* auto-generated from tools/panel-boe-meizu20-seq.h (32 records, vendor panel-boe-cmd.dts) */
static const struct boe_b5011a05_cmd boe_b5011a05_init_cmds[] = {
	{ .dt = 0x39, .delay = 0, .len = 5, .data = { 0xff, 0xaa, 0x55, 0xa5, 0x80 } },
	{ .dt = 0x15, .delay = 0, .len = 2, .data = { 0x6f, 0x1d } },
	{ .dt = 0x15, .delay = 0, .len = 2, .data = { 0xf2, 0x05 } },
	{ .dt = 0x39, .delay = 0, .len = 5, .data = { 0xff, 0xaa, 0x55, 0xa5, 0x00 } },
	{ .dt = 0x05, .delay = 0, .len = 1, .data = { 0x35 } },
	{ .dt = 0x15, .delay = 0, .len = 2, .data = { 0x53, 0x20 } },
	{ .dt = 0x39, .delay = 0, .len = 5, .data = { 0x51, 0x00, 0x00, 0x00, 0x00 } },
	{ .dt = 0x39, .delay = 0, .len = 5, .data = { 0x2a, 0x00, 0x00, 0x04, 0x37 } },
	{ .dt = 0x39, .delay = 0, .len = 5, .data = { 0x2b, 0x00, 0x00, 0x09, 0x5f } },
	{ .dt = 0x15, .delay = 0, .len = 2, .data = { 0x82, 0xb0 } },
	{ .dt = 0x15, .delay = 0, .len = 2, .data = { 0x8b, 0x80 } },
	{ .dt = 0x15, .delay = 0, .len = 2, .data = { 0x03, 0x01 } },
	{ .dt = 0x15, .delay = 0, .len = 2, .data = { 0x90, 0x11 } },
	{ .dt = 0x39, .delay = 0, .len = 19, .data = { 0x91, 0xab, 0x28, 0x00, 0x14, 0xc2, 0x00, 0x03, 0x1c, 0x02, 0x8c, 0x00, 0x0f, 0x05, 0x0e, 0x02, 0x8b, 0x10, 0xf0 } },
	{ .dt = 0x05, .delay = 0, .len = 1, .data = { 0x2c } },
	{ .dt = 0x39, .delay = 0, .len = 6, .data = { 0xf0, 0x55, 0xaa, 0x52, 0x08, 0x01 } },
	{ .dt = 0x39, .delay = 0, .len = 3, .data = { 0xcd, 0x05, 0x51 } },
	{ .dt = 0x39, .delay = 0, .len = 6, .data = { 0xf0, 0x55, 0xaa, 0x52, 0x08, 0x07 } },
	{ .dt = 0x39, .delay = 0, .len = 2, .data = { 0xc0, 0x00 } },
	{ .dt = 0x39, .delay = 0, .len = 6, .data = { 0xf0, 0x55, 0xaa, 0x52, 0x08, 0x04 } },
	{ .dt = 0x39, .delay = 0, .len = 2, .data = { 0xd0, 0xa3 } },
	{ .dt = 0x15, .delay = 0, .len = 2, .data = { 0x2f, 0x02 } },
	{ .dt = 0x15, .delay = 120, .len = 2, .data = { 0x11, 0x00 } },
	{ .dt = 0x15, .delay = 0, .len = 2, .data = { 0x29, 0x00 } },
	{ .dt = 0x39, .delay = 0, .len = 6, .data = { 0xf0, 0x55, 0xaa, 0x52, 0x08, 0x08 } },
	{ .dt = 0x39, .delay = 0, .len = 6, .data = { 0xe1, 0xe1, 0x73, 0x73, 0x73, 0x00 } },
	{ .dt = 0x39, .delay = 0, .len = 21, .data = { 0xe2, 0x45, 0x31, 0x34, 0xa4, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x80, 0x00 } },
	{ .dt = 0x39, .delay = 0, .len = 21, .data = { 0xe3, 0x45, 0x32, 0x33, 0xa6, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x80, 0x00 } },
	{ .dt = 0x39, .delay = 0, .len = 21, .data = { 0xe4, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 } },
	{ .dt = 0x39, .delay = 0, .len = 19, .data = { 0xe5, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 } },
	{ .dt = 0x39, .delay = 0, .len = 19, .data = { 0xe6, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 } },
	{ .dt = 0x39, .delay = 0, .len = 19, .data = { 0xe7, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 } },
};

static inline struct boe_b5011a05 *to_boe_b5011a05(struct drm_panel *panel)
{
	return container_of(panel, struct boe_b5011a05, panel);
}

static int boe_b5011a05_power_on(struct boe_b5011a05 *ctx)
{
	bool was_on = false;
	int i;
	int ret;

	/*
	 * Always start from a truly cold panel.  The rails are marked
	 * regulator-boot-on, so after a warm reset (or a bootloader splash)
	 * they may still be powered and the DDIC keeps its demura/OTP
	 * compensation state, which shows up as the fixed-position mosaic
	 * on white content.  Take a consumer reference and drop it to cut
	 * the rails, let them discharge, then run the stock VDDIO->VDD->VCI
	 * ramp below.  A normal prepare (rails already off) skips this.
	 */
	for (i = 0; i < ARRAY_SIZE(boe_b5011a05_supplies); i++) {
		if (regulator_is_enabled(ctx->supplies[i].consumer) > 0) {
			if (!regulator_enable(ctx->supplies[i].consumer)) {
				regulator_disable(ctx->supplies[i].consumer);
				was_on = true;
			}
		}
	}
	if (was_on)
		msleep(30);

	for (i = 0; i < ARRAY_SIZE(boe_b5011a05_supplies); i++) {
		ret = regulator_set_load(ctx->supplies[i].consumer,
					 boe_b5011a05_supply_loads[i]);
		if (ret < 0)
			goto clear_loads;
	}

	ret = regulator_enable(ctx->supplies[BOE_B5011A05_VDDIO].consumer);
	if (ret)
		goto clear_loads;
	/* Stock DisplayDxe case-0 power-on rhythm (VDDI 5ms -> VDDR 5ms -> VCI 10ms). */
	mdelay(5);

	ret = regulator_enable(ctx->supplies[BOE_B5011A05_VDD].consumer);
	if (ret)
		goto disable_vddio;
	mdelay(5);

	ret = regulator_enable(ctx->supplies[BOE_B5011A05_VCI].consumer);
	if (ret)
		goto disable_vdd;
	mdelay(10);

	return 0;

disable_vdd:
	regulator_disable(ctx->supplies[BOE_B5011A05_VDD].consumer);
disable_vddio:
	regulator_disable(ctx->supplies[BOE_B5011A05_VDDIO].consumer);
clear_loads:
	while (--i >= 0)
		regulator_set_load(ctx->supplies[i].consumer, 0);
	return ret;
}

static void boe_b5011a05_power_off(struct boe_b5011a05 *ctx)
{
	regulator_disable(ctx->supplies[BOE_B5011A05_VCI].consumer);
	regulator_disable(ctx->supplies[BOE_B5011A05_VDD].consumer);
	regulator_disable(ctx->supplies[BOE_B5011A05_VDDIO].consumer);
	regulator_set_load(ctx->supplies[BOE_B5011A05_VCI].consumer, 0);
	regulator_set_load(ctx->supplies[BOE_B5011A05_VDD].consumer, 0);
	regulator_set_load(ctx->supplies[BOE_B5011A05_VDDIO].consumer, 0);
}

static void boe_b5011a05_reset(struct boe_b5011a05 *ctx)
{
	/* Stock reset-sequence = high 10 / low 10 / high 10 ms (runtime FDT). */
	gpiod_set_value_cansleep(ctx->reset_gpio, 0);
	mdelay(10);
	gpiod_set_value_cansleep(ctx->reset_gpio, 1);
	mdelay(10);
	gpiod_set_value_cansleep(ctx->reset_gpio, 0);
	mdelay(10);
}

static void boe_b5011a05_recovery_work(struct work_struct *work)
{
	struct boe_b5011a05 *ctx =
		container_of(to_delayed_work(work), struct boe_b5011a05,
			     recovery_work);
	struct drm_connector *connector = ctx->connector;
	struct drm_modeset_acquire_ctx acquire_ctx;
	struct drm_atomic_commit *state;
	struct drm_device *drm;
	int ret;

	if (!connector) {
		WRITE_ONCE(ctx->recovery_scheduled, false);
		return;
	}

	drm = connector->dev;
	DRM_MODESET_LOCK_ALL_BEGIN(drm, acquire_ctx, 0, ret);

	state = drm_atomic_helper_duplicate_state(drm, &acquire_ctx);
	if (IS_ERR(state)) {
		ret = PTR_ERR(state);
	} else {
		WRITE_ONCE(ctx->recovery_in_progress, true);
		ret = drm_atomic_helper_disable_all(drm, &acquire_ctx);
		if (ret)
			goto stop_recovery;

		msleep(20);
		ret = drm_atomic_helper_commit_duplicated_state(state,
							 &acquire_ctx);
stop_recovery:
		WRITE_ONCE(ctx->recovery_in_progress, false);
		drm_atomic_commit_put(state);
	}

	DRM_MODESET_LOCK_ALL_END(drm, acquire_ctx, ret);
	WRITE_ONCE(ctx->recovery_scheduled, false);

	if (ret)
		dev_err(&ctx->dsi->dev, "failed to restart display after cold enable: %d\n",
			ret);
	else
		dev_info(&ctx->dsi->dev, "restarted display after failed cold enable\n");

	/* Re-apply the cached brightness once the replay has settled. */
	if (READ_ONCE(ctx->panel_enabled) && ctx->panel.backlight) {
		ctx->bl_retries = 0;
		schedule_delayed_work(&ctx->bl_work, msecs_to_jiffies(50));
	}
}

/*
 * Index of the sleep-out entry (0x11, 120 ms) in the vendor table; the entry
 * right after it is display-on (0x29).  Compression mode and PPS are
 * programmed around this split: the DDIC must know about DSC before it
 * starts scanning out (stock shape: PPS after the full ON table).
 */
#define BOE_B5011A05_SEQ_DSC_SPLIT	22

/*
 * Per-refresh-rate profile data, verbatim from the stock runtime FDT
 * (vendor-dtb-analysis/runtime-boe-cmd-node.dts).  The four on-command
 * streams are byte-identical except the 0x91 vendor block (entry 13) and
 * the 0x2F profile selector (entry 21); stock switches rate by sending
 * `0x2F <sel>` alone.  The DDIC reloads Gamma/Demura per profile at
 * sleep-out (EP4089666A1).
 */
#define BOE_B5011A05_NPROFILES	4
#define BOE_B5011A05_IDX_60	0
#define BOE_B5011A05_IDX_120	1
#define BOE_B5011A05_IDX_90	2
#define BOE_B5011A05_IDX_144	3

static const u8 boe_b5011a05_prof_0x91[BOE_B5011A05_NPROFILES][18] = {
	[BOE_B5011A05_IDX_60] = {
		0xab, 0x28, 0x00, 0x14, 0xc2, 0x00, 0x02, 0x0e,
		0x01, 0xe8, 0x00, 0x07, 0x05, 0x0e, 0x05, 0x16,
		0x10, 0xf0,
	},
	[BOE_B5011A05_IDX_120] = {
		0xab, 0x28, 0x00, 0x14, 0xc2, 0x00, 0x03, 0x1c,
		0x02, 0x8c, 0x00, 0x0f, 0x05, 0x0e, 0x02, 0x8b,
		0x10, 0xf0,
	},
	[BOE_B5011A05_IDX_90] = {
		0xab, 0xa8, 0x00, 0x14, 0xd2, 0x00, 0x02, 0x25,
		0x01, 0xd5, 0x00, 0x07, 0x05, 0x7a, 0x05, 0x16,
		0x10, 0xf0,
	},
	[BOE_B5011A05_IDX_144] = {
		0xab, 0xa8, 0x00, 0x14, 0xd2, 0x00, 0x02, 0x25,
		0x01, 0xd5, 0x00, 0x07, 0x05, 0x7a, 0x05, 0x16,
		0x10, 0xf0,
	},
};

static const u8 boe_b5011a05_prof_0x2f[BOE_B5011A05_NPROFILES] = {
	0x01, 0x02, 0x03, 0x04,
};

/* profile index for a refresh rate */
static int boe_b5011a05_profile_for_vrefresh(int vrefresh)
{
	switch (vrefresh) {
	case 60:
		return BOE_B5011A05_IDX_60;
	case 90:
		return BOE_B5011A05_IDX_90;
	case 144:
		return BOE_B5011A05_IDX_144;
	default:
		return BOE_B5011A05_IDX_120;
	}
}

/* Send vendor table entries [first, last), with entries 13 (0x91) and
 * 21 (0x2F) taken from @profile. */
static int boe_b5011a05_send_seq(struct boe_b5011a05 *ctx, unsigned int first,
				unsigned int last, int profile)
{
	struct mipi_dsi_device *dsi = ctx->dsi;
	unsigned int i;

	for (i = first; i < last && i < ARRAY_SIZE(boe_b5011a05_init_cmds); i++) {
		const struct boe_b5011a05_cmd *c = &boe_b5011a05_init_cmds[i];
		int ret;

		if (i == 13 && c->data[0] == 0x91) {
			ret = mipi_dsi_dcs_write(dsi, 0x91,
						 boe_b5011a05_prof_0x91[profile],
						 sizeof(boe_b5011a05_prof_0x91[0]));
		} else if (i == 21 && c->data[0] == 0x2f) {
			ret = mipi_dsi_dcs_write(dsi, 0x2f,
						 &boe_b5011a05_prof_0x2f[profile], 1);
		} else {
			ret = mipi_dsi_dcs_write(dsi, c->data[0],
						 c->len > 1 ? &c->data[1] : NULL,
						 c->len - 1);
		}
		if (ret < 0) {
			dev_err(&dsi->dev, "init cmd %u (0x%02x) failed: %d\n",
				i, c->data[0], ret);
			return ret;
		}
		if (c->delay)
			msleep(c->delay);
	}

	return 0;
}

static int boe_b5011a05_prepare(struct drm_panel *panel)
{
	struct boe_b5011a05 *ctx = to_boe_b5011a05(panel);
	int ret;

	if (READ_ONCE(ctx->recovery_in_progress))
		return 0;

	/* Match unprepare(): hold reset asserted while bringing up the rails. */
	ret = gpiod_direction_output(ctx->reset_gpio, 1);
	if (ret)
		return ret;
	usleep_range(2000, 3000);

	ret = boe_b5011a05_power_on(ctx);
	if (ret < 0)
		return ret;

	boe_b5011a05_reset(ctx);

	return 0;
}

/* refresh rate of the mode currently being committed (0 = unknown) */
static int boe_b5011a05_current_vrefresh(struct boe_b5011a05 *ctx)
{
	struct drm_crtc *crtc;

	if (!ctx->connector || !ctx->connector->state)
		return 0;
	crtc = ctx->connector->state->crtc;
	if (!crtc || !crtc->state)
		return 0;
	if (!crtc->state->mode.clock)
		return 0;
	return drm_mode_vrefresh(&crtc->state->mode);
}

static int boe_b5011a05_enable_once(struct boe_b5011a05 *ctx)
{
	struct device *dev = &ctx->dsi->dev;
	struct drm_dsc_picture_parameter_set pps;
	int profile = boe_b5011a05_profile_for_vrefresh(
				boe_b5011a05_current_vrefresh(ctx));
	int ret;

	ret = boe_b5011a05_send_seq(ctx, 0, BOE_B5011A05_SEQ_DSC_SPLIT, profile);
	if (ret < 0) {
		dev_err(dev, "Failed to initialize panel (pre-DSC part): %d\n", ret);
		return ret;
	}

	ret = mipi_dsi_compression_mode(ctx->dsi, true);
	if (ret < 0) {
		dev_err(dev, "failed to enable compression mode: %d\n", ret);
		return ret;
	}

	ret = boe_b5011a05_send_seq(ctx, BOE_B5011A05_SEQ_DSC_SPLIT,
				   ARRAY_SIZE(boe_b5011a05_init_cmds), profile);
	if (ret < 0) {
		dev_err(dev, "Failed to initialize panel (post-DSC part): %d\n", ret);
		return ret;
	}

	/* Stock session transmits the PPS after the full ON table. */
	drm_dsc_pps_payload_pack(&pps, &ctx->dsc);
	ret = mipi_dsi_picture_parameter_set(ctx->dsi, &pps);
	if (ret < 0) {
		dev_err(dev, "failed to transmit PPS: %d\n", ret);
		return ret;
	}

	WRITE_ONCE(ctx->panel_enabled, true);
	ctx->cur_profile = profile;

	/* The stock stream ends with 0x29 (display on); give the DDIC its settle. */
	mdelay(20);

	return 0;
}

/*
 * OEM panel status / ESD check (dtbo panel node):
 *   qcom,mdss-dsi-panel-status-command = <0x6010001 0x10a>  (read 0x0A, 1 byte)
 *   qcom,mdss-dsi-panel-status-value   = <0x9c>
 *   qcom,mdss-dsi-panel-status-command-state = "dsi_lp_mode"
 *   qcom,esd-check-enabled
 * 0x9c has the DCS power-mode DISPLAY|NORMAL|SLEEP bits (0x1c) set plus the
 * panel's vendor bit 0x80; check the standard bits so a vendor revision that
 * toggles bit 7 still passes.
 */
#define BOE_B5011A05_STATUS_CMD		0x0a
#define BOE_B5011A05_STATUS_MASK		0x1c
#define BOE_B5011A05_STATUS_EXPECTED	0x9c
#define BOE_B5011A05_ESD_INTERVAL_MS	5000

static int boe_b5011a05_read_status(struct boe_b5011a05 *ctx, u8 *val)
{
	unsigned long mode_flags = ctx->dsi->mode_flags;
	int ret;

	ctx->dsi->mode_flags |= MIPI_DSI_MODE_LPM;
	ret = mipi_dsi_dcs_read(ctx->dsi, BOE_B5011A05_STATUS_CMD, val, 1);
	ctx->dsi->mode_flags = mode_flags;

	if (ret < 0)
		return ret;
	return 0;
}

static bool boe_b5011a05_status_valid(int ret, u8 val)
{
	return ret == 0 && (val & BOE_B5011A05_STATUS_MASK) ==
				    (BOE_B5011A05_STATUS_EXPECTED & BOE_B5011A05_STATUS_MASK);
}

/*
 * AOD commands from the OEM panel node (timing@0..3, LP mode):
 *   nor2aod  = 65 00, 39, 2c            (enter idle / AOD)
 *   aod2nor  = 65 00, 38, 2c (15 ms)    (leave AOD, back to normal)
 *   aod-high-brightness = 51 0f fe
 *   aod-low-brightness  = 51 00 03
 */
static int boe_b5011a05_aod_enter(struct boe_b5011a05 *ctx, int mode)
{
	struct mipi_dsi_device *dsi = ctx->dsi;
	unsigned long mode_flags = dsi->mode_flags;
	u8 zero = 0x00;
	int ret;

	dsi->mode_flags |= MIPI_DSI_MODE_LPM;
	ret = mipi_dsi_dcs_write(dsi, 0x65, &zero, 1);
	if (!ret)
		ret = mipi_dsi_dcs_write(dsi, 0x39, NULL, 0);
	if (!ret)
		ret = mipi_dsi_dcs_write(dsi, 0x2c, NULL, 0);
	if (!ret)
		ret = mipi_dsi_dcs_set_display_brightness_large(dsi,
				mode == 2 ? 0x0ffe : 0x0003);
	dsi->mode_flags = mode_flags;
	return ret;
}

static int boe_b5011a05_aod_exit(struct boe_b5011a05 *ctx)
{
	struct mipi_dsi_device *dsi = ctx->dsi;
	unsigned long mode_flags = dsi->mode_flags;
	u8 zero = 0x00;
	int ret;

	dsi->mode_flags |= MIPI_DSI_MODE_LPM;
	ret = mipi_dsi_dcs_write(dsi, 0x65, &zero, 1);
	if (!ret)
		ret = mipi_dsi_dcs_write(dsi, 0x38, NULL, 0);
	if (!ret)
		ret = mipi_dsi_dcs_write(dsi, 0x2c, NULL, 0);
	dsi->mode_flags = mode_flags;
	if (ret < 0)
		return ret;
	usleep_range(15000, 16000);
	return 0;
}

static void boe_b5011a05_esd_work(struct work_struct *work)
{
	struct boe_b5011a05 *ctx = container_of(to_delayed_work(work),
					       struct boe_b5011a05, esd_work);
	struct device *dev = &ctx->dsi->dev;
	u8 val = 0;
	int ret;

	if (!READ_ONCE(ctx->panel_enabled))
		return;
	if (READ_ONCE(ctx->recovery_in_progress)) {
		schedule_delayed_work(&ctx->esd_work,
				      msecs_to_jiffies(BOE_B5011A05_ESD_INTERVAL_MS));
		return;
	}

	ret = boe_b5011a05_read_status(ctx, &val);
	if (boe_b5011a05_status_valid(ret, val)) {
		ctx->esd_failures = 0;
	} else if (++ctx->esd_failures >= 2) {
		ctx->esd_failures = 0;
		if (!ctx->recovery_scheduled) {
			ctx->recovery_scheduled = true;
			dev_warn(dev,
				 "ESD status invalid (ret=%d, val=0x%02x), restarting display\n",
				 ret, val);
			schedule_delayed_work(&ctx->recovery_work,
					      msecs_to_jiffies(100));
		}
	}

	if (READ_ONCE(ctx->panel_enabled))
		schedule_delayed_work(&ctx->esd_work,
				      msecs_to_jiffies(BOE_B5011A05_ESD_INTERVAL_MS));
}

static ssize_t aod_mode_show(struct device *dev,
			     struct device_attribute *attr, char *buf)
{
	struct mipi_dsi_device *dsi = to_mipi_dsi_device(dev);
	struct boe_b5011a05 *ctx = mipi_dsi_get_drvdata(dsi);

	return sysfs_emit(buf, "%d\n", ctx->aod_mode);
}

static ssize_t aod_mode_store(struct device *dev,
			      struct device_attribute *attr, const char *buf,
			      size_t count)
{
	struct mipi_dsi_device *dsi = to_mipi_dsi_device(dev);
	struct boe_b5011a05 *ctx = mipi_dsi_get_drvdata(dsi);
	int mode, ret;

	ret = kstrtoint(buf, 10, &mode);
	if (ret)
		return ret;
	if (mode < 0 || mode > 2)
		return -EINVAL;
	if (!READ_ONCE(ctx->panel_enabled) ||
	    READ_ONCE(ctx->recovery_in_progress))
		return -EAGAIN;

	if (mode == 0) {
		if (ctx->aod_mode != 0) {
			ret = boe_b5011a05_aod_exit(ctx);
			if (ret < 0)
				return ret;
			ctx->aod_mode = 0;
			ctx->bl_retries = 0;
			backlight_update_status(ctx->panel.backlight);
		}
	} else {
		if (ctx->aod_mode == 0) {
			ret = boe_b5011a05_aod_enter(ctx, mode);
			if (ret < 0)
				return ret;
		} else if (ctx->aod_mode != mode) {
			unsigned long mode_flags = dsi->mode_flags;
			dsi->mode_flags |= MIPI_DSI_MODE_LPM;
			ret = mipi_dsi_dcs_set_display_brightness_large(dsi,
					mode == 2 ? 0x0ffe : 0x0003);
			dsi->mode_flags = mode_flags;
			if (ret < 0)
				return ret;
		}
		ctx->aod_mode = mode;
	}

	return count;
}
static DEVICE_ATTR_RW(aod_mode);

static struct attribute *boe_b5011a05_attrs[] = {
	&dev_attr_aod_mode.attr,
	NULL,
};
static const struct attribute_group boe_b5011a05_attr_group = {
	.attrs = boe_b5011a05_attrs,
};

/* LP backlight write with the usual first-write retry. */
static int boe_b5011a05_bl_write(struct mipi_dsi_device *dsi, u16 brightness)
{
	unsigned long mode_flags = dsi->mode_flags;
	unsigned int i;
	int ret;

	dsi->mode_flags |= MIPI_DSI_MODE_LPM;
	for (i = 0; i < 3; i++) {
		ret = mipi_dsi_dcs_set_display_brightness_large(dsi, brightness);
		if (ret != -ETIMEDOUT)
			break;
		msleep(20);
	}
	dsi->mode_flags = mode_flags;
	return ret;
}

static int boe_b5011a05_enable(struct drm_panel *panel)
{
	struct boe_b5011a05 *ctx = to_boe_b5011a05(panel);
	struct device *dev = &ctx->dsi->dev;
	u8 power_mode = 0;
	int ret;

	boe_b5011a05_panel_notify(BOE_B5011A05_PANEL_UNBLANK);

	ret = boe_b5011a05_enable_once(ctx);
	if (ret)
		return ret;

	/* The cold power-cycle resets the DDIC brightness latch to dark while
	 * the backlight core's cached state is unchanged; restore it. */
	if (ctx->panel.backlight) {
		ctx->bl_retries = 0;
		backlight_update_status(ctx->panel.backlight);
	}

	/* Cold-enable sanity check (OEM status read 0x0A == 0x9c in LP).  The
	 * first pass after a panel reset is never answered by the DDIC
	 * (-ENODATA); the recovery cycle and its second full pass are what
	 * actually establishes the working session (old-chain r6/r7 evidence). */
	ret = boe_b5011a05_read_status(ctx, &power_mode);
	if (!ctx->recovery_scheduled &&
	    !boe_b5011a05_status_valid(ret, power_mode)) {
		ctx->recovery_scheduled = true;
		dev_warn(dev,
			 "cold enable power mode invalid (ret=%d, mode=0x%02x), scheduling display restart\n",
			 ret, power_mode);
		schedule_delayed_work(&ctx->recovery_work, msecs_to_jiffies(100));
	}

	/* OEM qcom,esd-check-enabled: poll the same status register while the
	 * panel is active and restart the display after two bad reads. */
	ctx->esd_failures = 0;
	schedule_delayed_work(&ctx->esd_work,
			      msecs_to_jiffies(BOE_B5011A05_ESD_INTERVAL_MS));

	return 0;
}

static int boe_b5011a05_unprepare(struct drm_panel *panel)
{
	struct boe_b5011a05 *ctx = to_boe_b5011a05(panel);
	struct device *dev = &ctx->dsi->dev;
	unsigned long mode_flags;
	int ret;

	if (READ_ONCE(ctx->recovery_in_progress))
		return 0;

	boe_b5011a05_panel_notify(BOE_B5011A05_PANEL_BLANK);

	WRITE_ONCE(ctx->panel_enabled, false);
	cancel_delayed_work_sync(&ctx->bl_work);
	cancel_delayed_work_sync(&ctx->esd_work);
	ctx->aod_mode = 0;
	ctx->esd_failures = 0;

	/* OEM off-command (LP mode): 0x28 display off, then 0x10 sleep in with
	 * a 120 ms wait. */
	mode_flags = ctx->dsi->mode_flags;
	ctx->dsi->mode_flags |= MIPI_DSI_MODE_LPM;
	ret = mipi_dsi_dcs_set_display_off(ctx->dsi);
	if (!ret)
		ret = mipi_dsi_dcs_enter_sleep_mode(ctx->dsi);
	ctx->dsi->mode_flags = mode_flags;
	if (ret < 0)
		dev_err(dev, "Failed to disable panel: %d\n", ret);
	else
		msleep(120);

	/*
	 * Stock's suspend tail is cold-boot equivalent: park reset and cut
	 * every rail; the next prepare() then runs the full cold sequence
	 * (rails 5/5/10 + reset 10ms x3 + full ON table + PPS).
	 */
	gpiod_direction_output(ctx->reset_gpio, 1);
	boe_b5011a05_power_off(ctx);

	return 0;
}

static const struct drm_display_mode boe_b5011a05_modes[] = {
	{
		/* stock timing@2 (60Hz): h/v porches 50/16/50, 20/4/12. */
		.clock = (1080 + 50 + 16 + 50) * (2400 + 20 + 4 + 12) * 60 / 1000,
		.hdisplay = 1080,
		.hsync_start = 1080 + 50,
		.hsync_end = 1080 + 50 + 16,
		.htotal = 1080 + 50 + 16 + 50,
		.vdisplay = 2400,
		.vsync_start = 2400 + 20,
		.vsync_end = 2400 + 20 + 4,
		.vtotal = 2400 + 20 + 4 + 12,
		.width_mm = 68,
		.height_mm = 152,
		.type = DRM_MODE_TYPE_DRIVER,
	},
	{
		/* stock timing@1 (90Hz): same porches, profile 0x2F sel 0x03. */
		.clock = (1080 + 50 + 16 + 50) * (2400 + 20 + 4 + 12) * 90 / 1000,
		.hdisplay = 1080,
		.hsync_start = 1080 + 50,
		.hsync_end = 1080 + 50 + 16,
		.htotal = 1080 + 50 + 16 + 50,
		.vdisplay = 2400,
		.vsync_start = 2400 + 20,
		.vsync_end = 2400 + 20 + 4,
		.vtotal = 2400 + 20 + 4 + 12,
		.width_mm = 68,
		.height_mm = 152,
		.type = DRM_MODE_TYPE_DRIVER,
	},
	{
		/* stock timing@0 (120Hz): the daily tier. */
		.clock = (1080 + 50 + 16 + 50) * (2400 + 20 + 4 + 12) * 120 / 1000,
		.hdisplay = 1080,
		.hsync_start = 1080 + 50,
		.hsync_end = 1080 + 50 + 16,
		.htotal = 1080 + 50 + 16 + 50,
		.vdisplay = 2400,
		.vsync_start = 2400 + 20,
		.vsync_end = 2400 + 20 + 4,
		.vtotal = 2400 + 20 + 4 + 12,
		.width_mm = 68,
		.height_mm = 152,
		.type = DRM_MODE_TYPE_DRIVER | DRM_MODE_TYPE_PREFERRED,
	},
	{
		/* stock timing@3 (144Hz): stock h-back/front 32/32 verbatim
		 * (sync width 16 kept), profile 0x2F sel 0x04. */
		.clock = (1080 + 32 + 16 + 32) * (2400 + 20 + 4 + 12) * 144 / 1000,
		.hdisplay = 1080,
		.hsync_start = 1080 + 32,
		.hsync_end = 1080 + 32 + 16,
		.htotal = 1080 + 32 + 16 + 32,
		.vdisplay = 2400,
		.vsync_start = 2400 + 20,
		.vsync_end = 2400 + 20 + 4,
		.vtotal = 2400 + 20 + 4 + 12,
		.width_mm = 68,
		.height_mm = 152,
		.type = DRM_MODE_TYPE_DRIVER,
	},
};

static int boe_b5011a05_get_modes(struct drm_panel *panel,
				 struct drm_connector *connector)
{
	struct boe_b5011a05 *ctx = to_boe_b5011a05(panel);
	unsigned int i;
	int count = 0;

	ctx->connector = connector;
	connector->display_info.width_mm = 68;
	connector->display_info.height_mm = 152;

	for (i = 0; i < ARRAY_SIZE(boe_b5011a05_modes); i++) {
		struct drm_display_mode *mode;

		mode = drm_mode_duplicate(connector->dev, &boe_b5011a05_modes[i]);
		if (!mode)
			continue;

		drm_mode_set_name(mode);
		drm_mode_probed_add(connector, mode);
		count++;
	}

	return count;
}

static const struct drm_panel_funcs boe_b5011a05_panel_funcs = {
	.prepare = boe_b5011a05_prepare,
	.enable = boe_b5011a05_enable,
	.unprepare = boe_b5011a05_unprepare,
	.get_modes = boe_b5011a05_get_modes,
};

/*
 * Defer a brightness write that could not be delivered yet (link still
 * settling after enable/recovery).  The requested value stays cached in
 * bl->props.brightness, so the retry work simply replays it; sysfs callers
 * (systemd-backlight) must not see a transient failure.
 */
static void boe_b5011a05_bl_defer(struct boe_b5011a05 *ctx)
{
	if (ctx->bl_retries++ >= 10) {
		ctx->bl_retries = 0;
		dev_warn_ratelimited(&ctx->dsi->dev,
				     "backlight brightness write keeps failing\n");
		return;
	}
	schedule_delayed_work(&ctx->bl_work, msecs_to_jiffies(100));
}

static void boe_b5011a05_bl_work(struct work_struct *work)
{
	struct boe_b5011a05 *ctx = container_of(to_delayed_work(work),
					       struct boe_b5011a05, bl_work);

	if (!READ_ONCE(ctx->panel_enabled) || !ctx->panel.backlight)
		return;
	if (READ_ONCE(ctx->recovery_in_progress)) {
		boe_b5011a05_bl_defer(ctx);
		return;
	}

	backlight_update_status(ctx->panel.backlight);
}

static int boe_b5011a05_bl_update_status(struct backlight_device *bl)
{
	struct mipi_dsi_device *dsi = bl_get_data(bl);
	struct boe_b5011a05 *ctx = mipi_dsi_get_drvdata(dsi);
	u16 brightness = backlight_get_brightness(bl);
	int ret;

	/* AMOLED: below ~50/3515 the panel emits nothing visible, and the
	 * userspace slider then parks the screen black with no way back
	 * (plasma re-asserts its stored value; observed 2026-10-03).  The
	 * floor keeps the UI dim-visible; actual blanking is DPMS's job. */
	brightness = max(brightness, (u16)BOE_B5011A05_BL_MIN_BRIGHTNESS);

	/* The panel is powered off by DPMS blanking; a DCS write over a
	 * dead link wedges the DSI host.  Backlight state is restored by
	 * enable() instead. */
	if (!READ_ONCE(ctx->panel_enabled)) {
		ctx->bl_retries = 0;
		return 0;
	}

	/* Never talk to the DSI link while the recovery replay is running;
	 * enable() will restore the cached brightness once it settles. */
	if (READ_ONCE(ctx->recovery_in_progress)) {
		boe_b5011a05_bl_defer(ctx);
		return 0;
	}

	/* Our DSI host times out HS command writes early in the enable
	 * path; command-mode panels accept DCS in LP.  The first write after
	 * a DPMS cycle can additionally race the DPU's first command-mode
	 * frame transfer.  Retry in boe_b5011a05_bl_write(); if it still
	 * times out, defer via the workqueue instead of failing the write. */
	ret = boe_b5011a05_bl_write(dsi, brightness);
	if (ret < 0) {
		dev_dbg(&dsi->dev, "brightness %u not applied (%d), retrying\n",
			brightness, ret);
		boe_b5011a05_bl_defer(ctx);
		return 0;
	}

	ctx->bl_retries = 0;
	return 0;
}

static const struct backlight_ops boe_b5011a05_bl_ops = {
	.update_status = boe_b5011a05_bl_update_status,
};

static struct backlight_device *
boe_b5011a05_create_backlight(struct mipi_dsi_device *dsi)
{
	struct device *dev = &dsi->dev;
	const struct backlight_properties props = {
		.type = BACKLIGHT_RAW,
		.brightness = 1200,
		/* OEM boe panel node: bl-max-level = <0xfff> (4095),
		 * bl-min-level = <0x0f> (15). */
		.max_brightness = 4095,
	};

	return devm_backlight_device_register(dev, dev_name(dev), dev, dsi,
					      &boe_b5011a05_bl_ops, &props);
}

static int boe_b5011a05_probe(struct mipi_dsi_device *dsi)
{
	struct device *dev = &dsi->dev;
	struct boe_b5011a05 *ctx;
	int ret;

	ctx = devm_drm_panel_alloc(dev, struct boe_b5011a05, panel,
				   &boe_b5011a05_panel_funcs,
				   DRM_MODE_CONNECTOR_DSI);
	if (IS_ERR(ctx))
		return PTR_ERR(ctx);

	ret = devm_regulator_bulk_get_const(&dsi->dev,
					    ARRAY_SIZE(boe_b5011a05_supplies),
					    boe_b5011a05_supplies,
					    &ctx->supplies);
	if (ret < 0)
		return ret;

	ctx->reset_gpio = devm_gpiod_get(dev, "reset", GPIOD_ASIS);
	if (IS_ERR(ctx->reset_gpio))
		return dev_err_probe(dev, PTR_ERR(ctx->reset_gpio),
				     "Failed to get reset-gpios\n");

	ctx->dsi = dsi;
	INIT_DELAYED_WORK(&ctx->recovery_work, boe_b5011a05_recovery_work);
	INIT_DELAYED_WORK(&ctx->bl_work, boe_b5011a05_bl_work);
	INIT_DELAYED_WORK(&ctx->esd_work, boe_b5011a05_esd_work);
	ctx->cur_profile = BOE_B5011A05_IDX_120;
	mipi_dsi_set_drvdata(dsi, ctx);

	dsi->lanes = 4;
	dsi->format = MIPI_DSI_FMT_RGB101010;
	dsi->mode_flags = MIPI_DSI_MODE_NO_EOT_PACKET |
			  MIPI_DSI_CLOCK_NON_CONTINUOUS |
			  MIPI_DSI_MODE_DSC_ALL_SLICES_IN_PKT;
	/* Stock UEFI session runs the HS link at 1094 Mbps/lane
	 * (DSIBitClockFrequency); hs_rate pins byteclk = hs_rate/8 in the
	 * msm DSI host. */
	dsi->hs_rate = 1094000000;

	ctx->panel.prepare_prev_first = true;

	ctx->panel.backlight = boe_b5011a05_create_backlight(dsi);
	if (IS_ERR(ctx->panel.backlight))
		return dev_err_probe(dev, PTR_ERR(ctx->panel.backlight),
				     "Failed to create backlight\n");

	ret = devm_device_add_group(dev, &boe_b5011a05_attr_group);
	if (ret)
		return dev_err_probe(dev, ret, "Failed to add sysfs attributes\n");

	drm_panel_add(&ctx->panel);

	/* This panel only supports DSC; unconditionally enable it */
	dsi->dsc = &ctx->dsc;

	ctx->dsc.dsc_version_major = 1;
	ctx->dsc.dsc_version_minor = 2;

	ctx->dsc.slice_height = 20;
	ctx->dsc.slice_width = 540;
	WARN_ON(1080 % ctx->dsc.slice_width);
	ctx->dsc.slice_count = 1080 / ctx->dsc.slice_width;
	ctx->dsc.bits_per_component = 10;
	ctx->dsc.bits_per_pixel = 8 << 4; /* 4 fractional bits */
	ctx->dsc.block_pred_enable = true;

	ret = mipi_dsi_attach(dsi);
	if (ret < 0) {
		drm_panel_remove(&ctx->panel);
		return dev_err_probe(dev, ret, "Failed to attach to DSI host\n");
	}

	return 0;
}

static void boe_b5011a05_remove(struct mipi_dsi_device *dsi)
{
	struct boe_b5011a05 *ctx = mipi_dsi_get_drvdata(dsi);
	int ret;

	cancel_delayed_work_sync(&ctx->recovery_work);
	cancel_delayed_work_sync(&ctx->bl_work);
	cancel_delayed_work_sync(&ctx->esd_work);

	ret = mipi_dsi_detach(dsi);
	if (ret < 0)
		dev_err(&dsi->dev, "Failed to detach from DSI host: %d\n", ret);

	drm_panel_remove(&ctx->panel);
}

static const struct of_device_id boe_b5011a05_of_match[] = {
	{ .compatible = "boe,b5011a05" },
	{ /* sentinel */ }
};
MODULE_DEVICE_TABLE(of, boe_b5011a05_of_match);

static struct mipi_dsi_driver boe_b5011a05_driver = {
	.probe = boe_b5011a05_probe,
	.remove = boe_b5011a05_remove,
	.driver = {
		.name = "panel-boe-b5011a05",
		.of_match_table = boe_b5011a05_of_match,
	},
};
module_mipi_dsi_driver(boe_b5011a05_driver);

MODULE_AUTHOR("ri");
MODULE_DESCRIPTION("DRM panel driver for BOE B5011A05 (Meizu 20 m2381)");
MODULE_LICENSE("GPL");
