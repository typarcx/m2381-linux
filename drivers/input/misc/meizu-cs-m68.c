// SPDX-License-Identifier: GPL-2.0-only
/*
 * Meizu CS M68 force-touch sensor
 *
 * The register protocol and board wiring are reconstructed from the M2381
 * factory DT and cs_press_m68 module. This driver does not update sensor
 * firmware or use Meizu's Android-only services.
 */

#include <drm/drm_panel.h>
#include <linux/delay.h>
#include <linux/gpio/consumer.h>
#include <linux/i2c.h>
#include <linux/input.h>
#include <linux/interrupt.h>
#include <linux/jiffies.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/regmap.h>
#include <linux/regulator/consumer.h>
#include <linux/slab.h>
#include <linux/workqueue.h>

#define CS_M68_READY_REG	0x20
#define CS_M68_DATA_REG	0x21
#define CS_M68_SAMPLE_PERIOD_MS	16

/*
 * The M68 exposes a 32-byte status snapshot taken by a burst read from
 * address 0x00.  A single-byte read of 0x20 only returns the first byte
 * of that snapshot (0x68), so the vendor's "ready" flag and 0x21..0x23
 * sample can not be fetched that way.  Inside the snapshot the current
 * force sample is a little-endian 16-bit value at offset 22, mirrored
 * by another copy at offset 24.
 */
#define CS_M68_BLOCK_LEN		32
#define CS_M68_PRESSURE_OFF		22
#define CS_M68_PRESS_THRESHOLD		60

struct meizu_cs_m68 {
	struct device *dev;
	struct regmap *regmap;
	struct regulator *vdd;
	struct gpio_desc *enable_gpio;
	struct gpio_desc *irq_gpio;
	struct input_dev *input;
	struct delayed_work pressure_work;
	struct mutex lock;
	struct mutex power_lock;
	struct work_struct panel_work;
	struct drm_panel_follower panel_follower;
	bool pressed;
	bool panel_blanked;
	bool powered;
	bool irq_enabled;
};

static const struct regmap_config meizu_cs_m68_regmap_config = {
	.reg_bits = 8,
	.val_bits = 8,
	.max_register = 0xff,
};

static void meizu_cs_m68_power_off(void *data)
{
	struct meizu_cs_m68 *press = data;
	int ret;

	ret = regulator_disable(press->vdd);
	if (ret)
		dev_warn(press->dev, "failed to disable VDD: %d\n", ret);

	gpiod_set_value_cansleep(press->enable_gpio, 0);
}

static int meizu_cs_m68_hw_init(struct meizu_cs_m68 *press)
{
	static const u8 skip[] = { 0x55, 0xa5, 0xaa };
	unsigned int v;
	int i, ret;

	/* The chip leaves boot state (0x16) on its own within ~150 ms. */
	for (i = 0; i < 5; i++) {
		ret = regmap_read(press->regmap, 0x00, &v);
		if (ret)
			return ret;
		if (v == 0x68 || v == 0x66)
			return 0;
		msleep(40);
	}

	/* vendor cs_press_power_reset + CsUpdataSkipcmd: keep app fw running */
	gpiod_set_value_cansleep(press->enable_gpio, 0);
	msleep(100);
	gpiod_set_value_cansleep(press->enable_gpio, 1);
	msleep(100);
	regmap_bulk_write(press->regmap, 0xa1, skip, sizeof(skip));
	msleep(30);
	regmap_read(press->regmap, 0x00, &v);
	dev_info(press->dev, "hw_init: after reset/skip r00=0x%02x\n", v);

	return 0;
}

static int meizu_cs_m68_power_cycle_and_init(struct meizu_cs_m68 *press)
{
	gpiod_set_value_cansleep(press->enable_gpio, 0);
	msleep(100);
	gpiod_set_value_cansleep(press->enable_gpio, 1);
	msleep(100);
	msleep(50);

	return meizu_cs_m68_hw_init(press);
}

static void meizu_cs_m68_cancel_work(void *data)
{
	struct meizu_cs_m68 *press = data;

	cancel_delayed_work_sync(&press->pressure_work);
}

static int meizu_cs_m68_read_block(struct meizu_cs_m68 *press, u8 *buf)
{
	struct i2c_client *client = to_i2c_client(press->dev);
	struct i2c_msg msgs[2];
	u8 reg = 0x00;
	int ret;

	msgs[0].addr = client->addr;
	msgs[0].flags = 0;
	msgs[0].len = 1;
	msgs[0].buf = &reg;
	msgs[1].addr = client->addr;
	msgs[1].flags = I2C_M_RD;
	msgs[1].len = CS_M68_BLOCK_LEN;
	msgs[1].buf = buf;

	ret = i2c_transfer(client->adapter, msgs, ARRAY_SIZE(msgs));
	if (ret < 0)
		return ret;
	if (ret != ARRAY_SIZE(msgs))
		return -EIO;

	return 0;
}

static int meizu_cs_m68_read_pressure(struct meizu_cs_m68 *press,
					int *pressure)
{
	u8 block[CS_M68_BLOCK_LEN];
	int raw;
	int ret;

	ret = meizu_cs_m68_read_block(press, block);
	if (ret)
		return ret;

	raw = (s16)(block[CS_M68_PRESSURE_OFF] |
		    (block[CS_M68_PRESSURE_OFF + 1] << 8));
	/* the differential reading undershoots negative right after release */
	if (raw < 0)
		raw = 0;

	*pressure = raw;

	return 0;
}

static void meizu_cs_m68_update_state(struct meizu_cs_m68 *press,
					bool pressed);

static void meizu_cs_m68_pressure_work(struct work_struct *work)
{
	struct meizu_cs_m68 *press =
		container_of(to_delayed_work(work), struct meizu_cs_m68,
			     pressure_work);
	int pressure = 0;
	int ret;

	mutex_lock(&press->lock);
	if (press->powered && !press->panel_blanked)
		ret = meizu_cs_m68_read_pressure(press, &pressure);
	else
		ret = -ENODEV;
	mutex_unlock(&press->lock);

	if (!ret) {
		input_report_abs(press->input, ABS_MT_PRESSURE, pressure);
		input_mt_sync(press->input);
		input_sync(press->input);
		/* Key state follows the force sample, not the raw IRQ level. */
		meizu_cs_m68_update_state(press,
					  pressure >= CS_M68_PRESS_THRESHOLD);
	} else if (ret != -ENODEV) {
		dev_err_ratelimited(press->dev,
				    "failed to read pressure sample: %d\n", ret);
	}

	if (press->powered && !press->panel_blanked)
		mod_delayed_work(system_wq, &press->pressure_work,
				 msecs_to_jiffies(CS_M68_SAMPLE_PERIOD_MS));
}

static void meizu_cs_m68_update_state(struct meizu_cs_m68 *press,
					bool pressed)
{
	mutex_lock(&press->lock);
	if (press->pressed == pressed)
		goto unlock;

	press->pressed = pressed;
	input_report_key(press->input, KEY_PERFORMANCE, pressed);
	input_sync(press->input);
unlock:
	mutex_unlock(&press->lock);
}

static int meizu_cs_m68_set_panel_power_locked(
					struct meizu_cs_m68 *press)
{
	struct i2c_client *client = to_i2c_client(press->dev);
	bool should_power = !press->panel_blanked;
	int ret;

	if (press->powered == should_power)
		return 0;

	if (!should_power) {
		cancel_delayed_work_sync(&press->pressure_work);
		meizu_cs_m68_update_state(press, false);
		gpiod_set_value_cansleep(press->enable_gpio, 0);
		usleep_range(10000, 12000);
		if (press->irq_enabled) {
			disable_irq_nosync(client->irq);
			press->irq_enabled = false;
		}
		press->powered = false;
		return 0;
	}

	if (press->irq_enabled) {
		disable_irq_nosync(client->irq);
		press->irq_enabled = false;
	}

	ret = meizu_cs_m68_power_cycle_and_init(press);
	if (ret)
		goto err_power_off;

	press->powered = true;
	if (!press->irq_enabled) {
		enable_irq(client->irq);
		press->irq_enabled = true;
	}
	mod_delayed_work(system_wq, &press->pressure_work, 0);

	return 0;

err_power_off:
	gpiod_set_value_cansleep(press->enable_gpio, 0);
	return ret;
}

static void meizu_cs_m68_panel_work(struct work_struct *work)
{
	struct meizu_cs_m68 *press =
		container_of(work, struct meizu_cs_m68, panel_work);
	int ret;

	mutex_lock(&press->power_lock);
	ret = meizu_cs_m68_set_panel_power_locked(press);
	mutex_unlock(&press->power_lock);

	if (ret)
		dev_err(press->dev, "failed to follow panel power state: %d\n",
			ret);
}

static void meizu_cs_m68_panel_set_blanked(struct meizu_cs_m68 *press,
					   bool blanked)
{
	mutex_lock(&press->power_lock);
	press->panel_blanked = blanked;
	mutex_unlock(&press->power_lock);
	schedule_work(&press->panel_work);
}

static int meizu_cs_m68_panel_enabled(struct drm_panel_follower *follower)
{
	struct meizu_cs_m68 *press =
		container_of(follower, struct meizu_cs_m68, panel_follower);

	meizu_cs_m68_panel_set_blanked(press, false);

	return 0;
}

static int meizu_cs_m68_panel_disabling(struct drm_panel_follower *follower)
{
	struct meizu_cs_m68 *press =
		container_of(follower, struct meizu_cs_m68, panel_follower);

	meizu_cs_m68_panel_set_blanked(press, true);

	return 0;
}

static const struct drm_panel_follower_funcs meizu_cs_m68_panel_follower_funcs = {
	.panel_enabled = meizu_cs_m68_panel_enabled,
	.panel_disabling = meizu_cs_m68_panel_disabling,
};

static void meizu_cs_m68_cancel_panel_work(void *data)
{
	struct meizu_cs_m68 *press = data;

	cancel_work_sync(&press->panel_work);
}

static irqreturn_t meizu_cs_m68_irq_thread(int irq, void *data)
{
	struct meizu_cs_m68 *press = data;

	/* Sample immediately; the periodic work tracks press/release state. */
	mod_delayed_work(system_wq, &press->pressure_work, 0);

	return IRQ_HANDLED;
}

static int meizu_cs_m68_probe(struct i2c_client *client)
{
	struct device *dev = &client->dev;
	struct meizu_cs_m68 *press;
	int ret;

	press = devm_kzalloc(dev, sizeof(*press), GFP_KERNEL);
	if (!press)
		return -ENOMEM;

	press->dev = dev;
	mutex_init(&press->lock);
	mutex_init(&press->power_lock);
	INIT_DELAYED_WORK(&press->pressure_work,
			  meizu_cs_m68_pressure_work);
	INIT_WORK(&press->panel_work, meizu_cs_m68_panel_work);
	i2c_set_clientdata(client, press);

	press->regmap = devm_regmap_init_i2c(client,
					     &meizu_cs_m68_regmap_config);
	if (IS_ERR(press->regmap))
		return dev_err_probe(dev, PTR_ERR(press->regmap),
				     "failed to initialize register map\n");

	press->vdd = devm_regulator_get(dev, "vdd-2v8");
	if (IS_ERR(press->vdd))
		return dev_err_probe(dev, PTR_ERR(press->vdd),
				     "failed to get VDD supply\n");

	press->enable_gpio = devm_gpiod_get(dev, "enable", GPIOD_OUT_LOW);
	if (IS_ERR(press->enable_gpio))
		return dev_err_probe(dev, PTR_ERR(press->enable_gpio),
				     "failed to get enable GPIO\n");

	press->irq_gpio = devm_gpiod_get(dev, "irq", GPIOD_IN);
	if (IS_ERR(press->irq_gpio))
		return dev_err_probe(dev, PTR_ERR(press->irq_gpio),
				     "failed to get interrupt GPIO\n");

	gpiod_set_value_cansleep(press->enable_gpio, 1);
	msleep(40);

	ret = regulator_enable(press->vdd);
	if (ret) {
		gpiod_set_value_cansleep(press->enable_gpio, 0);
		return dev_err_probe(dev, ret, "failed to enable VDD supply\n");
	}

	ret = devm_add_action_or_reset(dev, meizu_cs_m68_power_off, press);
	if (ret)
		return ret;

	msleep(40);
	ret = meizu_cs_m68_power_cycle_and_init(press);
	if (ret)
		return dev_err_probe(dev, ret,
				     "failed to initialize force-touch sensor\n");
	press->powered = true;

	press->input = devm_input_allocate_device(dev);
	if (!press->input)
		return -ENOMEM;

	press->input->name = "Meizu CS M68 Force Touch";
	input_set_capability(press->input, EV_KEY, KEY_PERFORMANCE);
	input_set_abs_params(press->input, ABS_MT_PRESSURE, 0, 65535, 0, 0);

	ret = input_register_device(press->input);
	if (ret)
		return dev_err_probe(dev, ret, "failed to register input device\n");

	ret = devm_add_action_or_reset(dev, meizu_cs_m68_cancel_work, press);
	if (ret)
		return ret;

	if (client->irq <= 0)
		return dev_err_probe(dev, -EINVAL, "missing interrupt\n");

	ret = devm_request_threaded_irq(dev, client->irq, NULL,
					meizu_cs_m68_irq_thread,
					IRQF_ONESHOT, dev_name(dev), press);
	if (ret)
		return dev_err_probe(dev, ret, "failed to request interrupt\n");
	press->irq_enabled = true;

	ret = devm_add_action_or_reset(dev, meizu_cs_m68_cancel_panel_work,
				       press);
	if (ret)
		return ret;

	press->panel_follower.funcs = &meizu_cs_m68_panel_follower_funcs;
	ret = devm_drm_panel_add_follower(dev, &press->panel_follower);
	if (ret)
		return dev_err_probe(dev, ret,
				     "failed to register panel follower\n");

	mod_delayed_work(system_wq, &press->pressure_work, 0);

	return 0;
}

static const struct of_device_id meizu_cs_m68_of_match[] = {
	{ .compatible = "meizu,cs-m68" },
	{ }
};
MODULE_DEVICE_TABLE(of, meizu_cs_m68_of_match);

static const struct i2c_device_id meizu_cs_m68_i2c_ids[] = {
	{ "cs-m68", 0 },
	{ }
};
MODULE_DEVICE_TABLE(i2c, meizu_cs_m68_i2c_ids);

static struct i2c_driver meizu_cs_m68_driver = {
	.driver = {
		.name = "meizu-cs-m68",
		.of_match_table = meizu_cs_m68_of_match,
	},
	.probe = meizu_cs_m68_probe,
	.id_table = meizu_cs_m68_i2c_ids,
};
module_i2c_driver(meizu_cs_m68_driver);

MODULE_DESCRIPTION("Meizu CS M68 force-touch sensor");
MODULE_LICENSE("GPL");
