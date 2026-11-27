// SPDX-License-Identifier: GPL-2.0
/*
 * SMSC/Microchip CAP1014 capacitive touch keys (Sharp PC-Z1 NetWalker).
 *
 * Init sequence, register values and key handling follow Sharp's vendor
 * driver (drivers/input/keyboard/mxc_touch_key.c, Nissin Systems 2009):
 * every touch is reported as an immediate press + release, as the chip is
 * configured without repeat/hold reporting.
 */

#include <linux/delay.h>
#include <linux/gpio/consumer.h>
#include <linux/i2c.h>
#include <linux/input.h>
#include <linux/interrupt.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/property.h>

#define CAP_MAIN		0x00
#define  CAP_MAIN_INT		BIT(0)
#define CAP_BUTTON_STATUS1	0x03
#define CAP_BUTTON_STATUS2	0x04
#define CAP_SENSITIVITY		0x1f
#define CAP_CONFIG		0x20
#define CAP_SENSOR_ENABLE	0x21
#define CAP_INT_ENABLE		0x27
#define CAP_THRESHOLD1		0x30
#define CAP_PRODUCT_ID		0xfd
#define CAP_REVISION		0xff

#define CAP_NUM_KEYS		7

struct cap1014 {
	struct i2c_client *client;
	struct input_dev *input;
	struct gpio_desc *reset;
	u32 keycodes[CAP_NUM_KEYS];
	u8 threshold;
	u8 last;
};

static int cap1014_init_chip(struct cap1014 *cap)
{
	struct i2c_client *c = cap->client;

	if (cap->reset) {
		gpiod_set_value_cansleep(cap->reset, 1);
		mdelay(5);
		gpiod_set_value_cansleep(cap->reset, 0);
		msleep(30);
	}

	/* vendor init_cap1014() */
	return i2c_smbus_write_byte_data(c, CAP_SENSITIVITY, 0x20) ?:
	       i2c_smbus_write_byte_data(c, CAP_CONFIG, 0x61) ?:
	       i2c_smbus_write_byte_data(c, CAP_SENSOR_ENABLE, 0xff) ?:
	       i2c_smbus_write_byte_data(c, CAP_INT_ENABLE, 0xff) ?:
	       i2c_smbus_write_byte_data(c, CAP_THRESHOLD1, cap->threshold);
}

static irqreturn_t cap1014_irq(int irq, void *data)
{
	struct cap1014 *cap = data;
	struct i2c_client *c = cap->client;
	int main, s1, s2, i;
	u8 now, pressed;

	main = i2c_smbus_read_byte_data(c, CAP_MAIN);
	if (main < 0)
		goto err;
	if (i2c_smbus_write_byte_data(c, CAP_MAIN, main & ~CAP_MAIN_INT))
		goto err;
	s1 = i2c_smbus_read_byte_data(c, CAP_BUTTON_STATUS1);
	s2 = i2c_smbus_read_byte_data(c, CAP_BUTTON_STATUS2);
	if (s1 < 0 || s2 < 0)
		goto err;

	dev_dbg(&c->dev, "main %02x status1 %02x status2 %02x\n", main, s1, s2);
	now = (s1 & 0x3f) | ((s2 << 6) & 0x40);
	pressed = now & ~cap->last;
	cap->last = now;

	for (i = 0; i < CAP_NUM_KEYS; i++) {
		if (!(pressed & BIT(i)) || !cap->keycodes[i])
			continue;
		input_report_key(cap->input, cap->keycodes[i], 1);
		input_sync(cap->input);
		input_report_key(cap->input, cap->keycodes[i], 0);
		input_sync(cap->input);
	}
	return IRQ_HANDLED;

err:
	/* the vendor driver re-initializes after bus errors */
	dev_warn_ratelimited(&c->dev, "i2c error, reinitializing\n");
	cap1014_init_chip(cap);
	return IRQ_HANDLED;
}

static int cap1014_probe(struct i2c_client *client)
{
	struct device *dev = &client->dev;
	struct cap1014 *cap;
	u32 threshold = 0x27;
	int ret, i, n, prod, rev;

	cap = devm_kzalloc(dev, sizeof(*cap), GFP_KERNEL);
	if (!cap)
		return -ENOMEM;
	cap->client = client;

	cap->reset = devm_gpiod_get_optional(dev, "reset", GPIOD_OUT_LOW);
	if (IS_ERR(cap->reset))
		return dev_err_probe(dev, PTR_ERR(cap->reset), "reset\n");

	device_property_read_u32(dev, "microchip,sensor-threshold", &threshold);
	cap->threshold = min_t(u32, threshold, 0x7f);

	/* vendor key map: Home, WWW, Mail, F24 */
	cap->keycodes[0] = KEY_HOMEPAGE;
	cap->keycodes[1] = KEY_WWW;
	cap->keycodes[2] = KEY_MAIL;
	cap->keycodes[3] = KEY_F24;
	n = device_property_count_u32(dev, "linux,keycodes");
	if (n > 0) {
		memset(cap->keycodes, 0, sizeof(cap->keycodes));
		device_property_read_u32_array(dev, "linux,keycodes",
					       cap->keycodes,
					       min(n, CAP_NUM_KEYS));
	}

	ret = cap1014_init_chip(cap);
	if (ret)
		return dev_err_probe(dev, ret, "init failed\n");

	prod = i2c_smbus_read_byte_data(client, CAP_PRODUCT_ID);
	rev = i2c_smbus_read_byte_data(client, CAP_REVISION);
	dev_info(dev, "CAP1014 product %02x revision %02x\n", prod, rev);

	cap->input = devm_input_allocate_device(dev);
	if (!cap->input)
		return -ENOMEM;
	cap->input->name = "CAP1014 touch keys";
	cap->input->id.bustype = BUS_I2C;
	for (i = 0; i < CAP_NUM_KEYS; i++)
		if (cap->keycodes[i])
			input_set_capability(cap->input, EV_KEY,
					     cap->keycodes[i]);

	ret = input_register_device(cap->input);
	if (ret)
		return ret;

	return devm_request_threaded_irq(dev, client->irq, NULL, cap1014_irq,
					 IRQF_ONESHOT, "cap1014", cap);
}

static const struct of_device_id cap1014_of_match[] = {
	{ .compatible = "microchip,cap1014" },
	{ }
};
MODULE_DEVICE_TABLE(of, cap1014_of_match);

static const struct i2c_device_id cap1014_id[] = {
	{ "cap1014" },
	{ }
};
MODULE_DEVICE_TABLE(i2c, cap1014_id);

static struct i2c_driver cap1014_driver = {
	.driver = {
		.name = "cap1014",
		.of_match_table = cap1014_of_match,
	},
	.probe = cap1014_probe,
	.id_table = cap1014_id,
};
module_i2c_driver(cap1014_driver);

MODULE_DESCRIPTION("CAP1014 capacitive touch keys (Sharp PC-Z1 NetWalker)");
MODULE_LICENSE("GPL");
