// SPDX-License-Identifier: GPL-2.0-only
/*
 * Meizu CS M68 force-touch sensor
 *
 * The register protocol and board wiring are reconstructed from the M2381
 * factory DT and cs_press_m68 module. This driver does not update sensor
 * firmware or use Meizu's Android-only services.
 */

#include <linux/delay.h>
#include <linux/gpio/consumer.h>
#include <linux/i2c.h>
#include <linux/input.h>
#include <linux/interrupt.h>
#include <linux/jiffies.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/notifier.h>
#include <linux/regmap.h>
#include <linux/regulator/consumer.h>
#include <linux/slab.h>
#include <linux/workqueue.h>
#include <linux/boe_b5011a05_panel.h>

#define CS_PRESS_READY_REG	0x20
#define CS_PRESS_DATA_REG	0x21
#define CS_PRESS_SAMPLE_PERIOD_MS	16

struct meizu_cs_press {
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
	struct notifier_block panel_notifier;
	bool pressed;
	bool panel_blanked;
	bool powered;
	bool irq_enabled;
};

static const struct regmap_config meizu_cs_press_regmap_config = {
	.reg_bits = 8,
	.val_bits = 8,
	.max_register = 0xff,
};

static void meizu_cs_press_power_off(void *data)
{
	struct meizu_cs_press *press = data;
	int ret;

	ret = regulator_disable(press->vdd);
	if (ret)
		dev_warn(press->dev, "failed to disable VDD: %d\n", ret);

	gpiod_set_value_cansleep(press->enable_gpio, 0);
}

static int meizu_cs_press_hw_init(struct meizu_cs_press *press)
{
	static const u8 mode[] = { 0x55, 0xa5, 0xaa };
	unsigned int value;
	int ret;

	msleep(10);

	ret = regmap_read(press->regmap, 0x00, &value);
	if (ret)
		return ret;

	ret = regmap_bulk_write(press->regmap, 0xa1, mode, sizeof(mode));
	if (ret)
		return ret;

	msleep(10);

	return 0;
}

static void meizu_cs_press_cancel_work(void *data)
{
	struct meizu_cs_press *press = data;

	cancel_delayed_work_sync(&press->pressure_work);
}

static int meizu_cs_press_read_pressure(struct meizu_cs_press *press,
					int *pressure)
{
	u8 sample[3];
	unsigned int ready;
	unsigned int unused;
	int ret;

	ret = regmap_read(press->regmap, 0x02, &unused);
	if (ret)
		return ret;

	ret = regmap_read(press->regmap, CS_PRESS_READY_REG, &ready);
	if (ret)
		return ret;
	if (ready != 1)
		return -EAGAIN;

	ret = regmap_bulk_read(press->regmap, CS_PRESS_DATA_REG, sample,
			       sizeof(sample));
	if (ret)
		return ret;

	if ((u8)(sample[0] + sample[1]) != sample[2]) {
		/* OEM cs_get_press reports its -1-initialized value here. */
		*pressure = -1;
		return 0;
	}

	*pressure = (s16)(sample[0] | (sample[1] << 8));

	return 0;
}

static void meizu_cs_press_pressure_work(struct work_struct *work)
{
	struct meizu_cs_press *press =
		container_of(to_delayed_work(work), struct meizu_cs_press,
			     pressure_work);
	int pressure;
	int ret;

	mutex_lock(&press->lock);
	if (!press->pressed)
		goto unlock;

	ret = meizu_cs_press_read_pressure(press, &pressure);
	if (!ret) {
		input_report_abs(press->input, ABS_MT_PRESSURE, pressure);
		input_mt_sync(press->input);
	} else if (ret != -EAGAIN) {
		dev_err_ratelimited(press->dev,
				    "failed to read pressure sample: %d\n", ret);
	}

	if (press->pressed)
		mod_delayed_work(system_wq, &press->pressure_work,
				 msecs_to_jiffies(CS_PRESS_SAMPLE_PERIOD_MS));
unlock:
	mutex_unlock(&press->lock);
}

static void meizu_cs_press_update_state(struct meizu_cs_press *press,
					bool pressed)
{
	mutex_lock(&press->lock);
	if (press->pressed == pressed)
		goto unlock;

	press->pressed = pressed;
	input_report_key(press->input, KEY_PERFORMANCE, pressed);
	if (pressed) {
		mod_delayed_work(system_wq, &press->pressure_work, 0);
	} else {
		cancel_delayed_work(&press->pressure_work);
		input_report_abs(press->input, ABS_MT_PRESSURE, 0);
	}
	input_sync(press->input);
unlock:
	mutex_unlock(&press->lock);
}

static int meizu_cs_press_set_panel_power_locked(
					struct meizu_cs_press *press)
{
	struct i2c_client *client = to_i2c_client(press->dev);
	bool should_power = !press->panel_blanked;
	int ret;

	if (press->powered == should_power)
		return 0;

	if (!should_power) {
		cancel_delayed_work_sync(&press->pressure_work);
		meizu_cs_press_update_state(press, false);
		gpiod_set_value_cansleep(press->enable_gpio, 0);
		msleep(10);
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

	gpiod_set_value_cansleep(press->enable_gpio, 1);
	ret = meizu_cs_press_hw_init(press);
	if (ret)
		goto err_power_off;

	press->powered = true;
	if (!press->irq_enabled) {
		enable_irq(client->irq);
		press->irq_enabled = true;
	}

	return 0;

err_power_off:
	gpiod_set_value_cansleep(press->enable_gpio, 0);
	return ret;
}

static void meizu_cs_press_panel_work(struct work_struct *work)
{
	struct meizu_cs_press *press =
		container_of(work, struct meizu_cs_press, panel_work);
	int ret;

	mutex_lock(&press->power_lock);
	ret = meizu_cs_press_set_panel_power_locked(press);
	mutex_unlock(&press->power_lock);

	if (ret)
		dev_err(press->dev, "failed to follow panel power state: %d\n",
			ret);
}

static int meizu_cs_press_panel_event(struct notifier_block *nb,
				      unsigned long event, void *data)
{
	struct meizu_cs_press *press =
		container_of(nb, struct meizu_cs_press, panel_notifier);

	switch (event) {
	case BOE_B5011A05_PANEL_BLANK:
	case BOE_B5011A05_PANEL_BLANK_LP:
		mutex_lock(&press->power_lock);
		press->panel_blanked = true;
		mutex_unlock(&press->power_lock);
		break;
	case BOE_B5011A05_PANEL_UNBLANK:
		mutex_lock(&press->power_lock);
		press->panel_blanked = false;
		mutex_unlock(&press->power_lock);
		break;
	default:
		return NOTIFY_DONE;
	}

	schedule_work(&press->panel_work);
	return NOTIFY_OK;
}

static void meizu_cs_press_cancel_panel_work(void *data)
{
	struct meizu_cs_press *press = data;

	cancel_work_sync(&press->panel_work);
}

static void meizu_cs_press_unregister_panel_notifier(void *data)
{
	struct meizu_cs_press *press = data;
	int ret;

	ret = boe_b5011a05_panel_unregister_notifier(&press->panel_notifier);
	if (ret)
		dev_warn(press->dev, "failed to unregister panel notifier: %d\n",
			 ret);
}

static irqreturn_t meizu_cs_press_irq_thread(int irq, void *data)
{
	struct meizu_cs_press *press = data;
	int pressed;

	pressed = gpiod_get_value_cansleep(press->irq_gpio);
	if (pressed < 0) {
		dev_err_ratelimited(press->dev,
				    "failed to read interrupt GPIO: %d\n",
				    pressed);
		return IRQ_HANDLED;
	}

	meizu_cs_press_update_state(press, pressed);

	return IRQ_HANDLED;
}

static int meizu_cs_press_probe(struct i2c_client *client)
{
	struct device *dev = &client->dev;
	struct meizu_cs_press *press;
	int irq_state;
	int ret;

	press = devm_kzalloc(dev, sizeof(*press), GFP_KERNEL);
	if (!press)
		return -ENOMEM;

	press->dev = dev;
	mutex_init(&press->lock);
	mutex_init(&press->power_lock);
	INIT_DELAYED_WORK(&press->pressure_work,
			  meizu_cs_press_pressure_work);
	INIT_WORK(&press->panel_work, meizu_cs_press_panel_work);
	i2c_set_clientdata(client, press);

	press->regmap = devm_regmap_init_i2c(client,
					     &meizu_cs_press_regmap_config);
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

	ret = devm_add_action_or_reset(dev, meizu_cs_press_power_off, press);
	if (ret)
		return ret;

	msleep(40);
	ret = meizu_cs_press_hw_init(press);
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

	ret = devm_add_action_or_reset(dev, meizu_cs_press_cancel_work, press);
	if (ret)
		return ret;

	if (client->irq <= 0)
		return dev_err_probe(dev, -EINVAL, "missing interrupt\n");

	ret = devm_request_threaded_irq(dev, client->irq, NULL,
					meizu_cs_press_irq_thread,
					IRQF_ONESHOT, dev_name(dev), press);
	if (ret)
		return dev_err_probe(dev, ret, "failed to request interrupt\n");
	press->irq_enabled = true;

	irq_state = gpiod_get_value_cansleep(press->irq_gpio);
	if (irq_state < 0)
		return dev_err_probe(dev, irq_state,
				     "failed to read initial interrupt state\n");
	meizu_cs_press_update_state(press, irq_state);

	ret = devm_add_action_or_reset(dev, meizu_cs_press_cancel_panel_work,
				       press);
	if (ret)
		return ret;

	press->panel_notifier.notifier_call = meizu_cs_press_panel_event;
	ret = boe_b5011a05_panel_register_notifier(&press->panel_notifier);
	if (ret)
		return dev_err_probe(dev, ret,
				     "failed to register panel notifier\n");

	ret = devm_add_action_or_reset(dev,
				       meizu_cs_press_unregister_panel_notifier,
				       press);
	if (ret)
		return ret;

	return 0;
}

static const struct of_device_id meizu_cs_press_of_match[] = {
	{ .compatible = "meizu,cs_press_m68" },
	{ }
};
MODULE_DEVICE_TABLE(of, meizu_cs_press_of_match);

static const struct i2c_device_id meizu_cs_press_i2c_ids[] = {
	{ "ndt", 0 },
	{ }
};
MODULE_DEVICE_TABLE(i2c, meizu_cs_press_i2c_ids);

static struct i2c_driver meizu_cs_press_driver = {
	.driver = {
		.name = "meizu-cs-press",
		.of_match_table = meizu_cs_press_of_match,
	},
	.probe = meizu_cs_press_probe,
	.id_table = meizu_cs_press_i2c_ids,
};
module_i2c_driver(meizu_cs_press_driver);

MODULE_DESCRIPTION("Meizu CS M68 force-touch sensor");
MODULE_LICENSE("GPL");
