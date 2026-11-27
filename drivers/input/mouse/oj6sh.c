// SPDX-License-Identifier: GPL-2.0
/*
 * SPI optical joystick OJ6SH-T25 of the Sharp PC-Z1 NetWalker.
 *
 * Register interface as in Sharp's vendor driver (drivers/input/joystick/
 * oj6sh.c, Nissin Systems 2009) and NetBSD's oj6sh(4): 16-bit SPI frames,
 * bit 15 = write, bits 14..8 = register, bits 7..0 = data; on reads the
 * data comes back in the low byte of the same frame.
 *
 * The two click buttons next to the sensor are reported by this driver
 * too, so pointer and buttons form one mouse device.
 */

#include <linux/delay.h>
#include <linux/gpio/consumer.h>
#include <linux/input.h>
#include <linux/interrupt.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/spi/spi.h>

#define OJ_PRODUCT_ID		0x00
#define OJ_REVISION_ID		0x01
#define OJ_MOTION		0x02
#define  OJ_MOTION_MOT		BIT(7)
#define OJ_DELTA_X		0x03	/* physically vertical */
#define OJ_DELTA_Y		0x04	/* physically horizontal */
#define OJ_SQUAL		0x05
#define OJ_SHUTTER_UPPER	0x06
#define OJ_SHUTTER_LOWER	0x07
#define OJ_CONFIG		0x11
#define  OJ_CONFIG_RES800	0x80
#define OJ_POWER_UP_RESET	0x3a
#define  OJ_RESET_MAGIC		0x5a
#define OJ_INV_REVISION		0x3e
#define OJ_INV_PRODUCT		0x3f

#define OJ_WHEEL_STEP		24	/* counts per wheel notch */

struct oj6sh {
	struct spi_device *spi;
	struct input_dev *input;
	struct gpio_desc *shutdown;
	struct gpio_desc *btn[2];
	bool wheel_mode;		/* finger motion scrolls (vendor Fn key) */
	int wheel_x, wheel_y;		/* accumulated motion in wheel mode */
	u8 tx[2] ____cacheline_aligned;
	u8 rx[2];
};

static const unsigned int oj6sh_btn_code[2] = { BTN_LEFT, BTN_RIGHT };

static int oj6sh_xfer(struct oj6sh *oj, u8 b0, u8 b1, u8 *val)
{
	struct spi_transfer t = {
		.tx_buf = oj->tx,
		.rx_buf = oj->rx,
		.len = 2,
	};
	int ret;

	oj->tx[0] = b0;
	oj->tx[1] = b1;
	ret = spi_sync_transfer(oj->spi, &t, 1);
	if (!ret && val)
		*val = oj->rx[1];
	return ret;
}

static int oj6sh_read(struct oj6sh *oj, u8 reg, u8 *val)
{
	return oj6sh_xfer(oj, reg & 0x7f, 0, val);
}

static int oj6sh_write(struct oj6sh *oj, u8 reg, u8 val)
{
	return oj6sh_xfer(oj, 0x80 | reg, val, NULL);
}

static irqreturn_t oj6sh_motion_irq(int irq, void *data)
{
	struct oj6sh *oj = data;
	u8 motion, dx, dy, squal, sh_hi, sh_lo;
	int x, y, shutter;

	if (oj6sh_read(oj, OJ_MOTION, &motion) || !(motion & OJ_MOTION_MOT))
		return IRQ_HANDLED;

	if (oj6sh_read(oj, OJ_DELTA_X, &dy) || oj6sh_read(oj, OJ_DELTA_Y, &dx) ||
	    oj6sh_read(oj, OJ_SQUAL, &squal) ||
	    oj6sh_read(oj, OJ_SHUTTER_UPPER, &sh_hi) ||
	    oj6sh_read(oj, OJ_SHUTTER_LOWER, &sh_lo))
		return IRQ_HANDLED;

	x = -(s8)dx;
	y = -(s8)dy;
	shutter = sh_hi << 8 | sh_lo;

	/* vendor jitter filter: no finger / bad surface */
	if ((!x && !y) || (squal <= 25 && shutter >= 600))
		return IRQ_HANDLED;

	if (READ_ONCE(oj->wheel_mode)) {
		/*
		 * Wheel mode: accumulate motion (the sensor is read on every
		 * motion IRQ, so single deltas are tiny) and emit one notch per
		 * OJ_WHEEL_STEP counts along the dominant axis.
		 */
		oj->wheel_x += x;
		oj->wheel_y += y;
		if (abs(oj->wheel_y) >= OJ_WHEEL_STEP &&
		    abs(oj->wheel_y) >= abs(oj->wheel_x)) {
			input_report_rel(oj->input, REL_WHEEL,
					 oj->wheel_y < 0 ? 1 : -1);
			input_sync(oj->input);
			oj->wheel_x = oj->wheel_y = 0;
		} else if (abs(oj->wheel_x) >= OJ_WHEEL_STEP) {
			input_report_rel(oj->input, REL_HWHEEL,
					 oj->wheel_x > 0 ? 1 : -1);
			input_sync(oj->input);
			oj->wheel_x = oj->wheel_y = 0;
		}
		return IRQ_HANDLED;
	}

	input_report_rel(oj->input, REL_X, x);
	input_report_rel(oj->input, REL_Y, y);
	input_sync(oj->input);

	return IRQ_HANDLED;
}

static ssize_t wheel_mode_show(struct device *dev,
			       struct device_attribute *attr, char *buf)
{
	struct oj6sh *oj = spi_get_drvdata(to_spi_device(dev));

	return sysfs_emit(buf, "%d\n", READ_ONCE(oj->wheel_mode));
}

static ssize_t wheel_mode_store(struct device *dev,
				struct device_attribute *attr,
				const char *buf, size_t count)
{
	struct oj6sh *oj = spi_get_drvdata(to_spi_device(dev));
	bool val;
	int ret;

	ret = kstrtobool(buf, &val);
	if (ret)
		return ret;
	oj->wheel_x = oj->wheel_y = 0;
	WRITE_ONCE(oj->wheel_mode, val);
	return count;
}
static DEVICE_ATTR_RW(wheel_mode);

static struct attribute *oj6sh_attrs[] = {
	&dev_attr_wheel_mode.attr,
	NULL
};
ATTRIBUTE_GROUPS(oj6sh);

static irqreturn_t oj6sh_button_irq(int irq, void *data)
{
	struct oj6sh *oj = data;
	int i, v;

	for (i = 0; i < ARRAY_SIZE(oj->btn); i++) {
		if (!oj->btn[i])
			continue;
		v = gpiod_get_value_cansleep(oj->btn[i]);
		if (v >= 0)
			input_report_key(oj->input, oj6sh_btn_code[i], v);
	}
	input_sync(oj->input);

	return IRQ_HANDLED;
}

static int oj6sh_power_up(struct oj6sh *oj)
{
	u8 prod, rev, iprod, irev, dummy;
	int ret;

	gpiod_set_value_cansleep(oj->shutdown, 0);
	msleep(100);

	ret = oj6sh_write(oj, OJ_POWER_UP_RESET, OJ_RESET_MAGIC);
	if (ret)
		return ret;
	msleep(10);
	ret = oj6sh_write(oj, OJ_CONFIG, OJ_CONFIG_RES800);
	if (ret)
		return ret;

	ret = oj6sh_read(oj, OJ_PRODUCT_ID, &prod) ?:
	      oj6sh_read(oj, OJ_REVISION_ID, &rev) ?:
	      oj6sh_read(oj, OJ_INV_PRODUCT, &iprod) ?:
	      oj6sh_read(oj, OJ_INV_REVISION, &irev);
	if (ret)
		return ret;
	if (prod != (u8)~iprod || rev != (u8)~irev) {
		dev_err(&oj->spi->dev,
			"no sensor: product %02x/%02x revision %02x/%02x\n",
			prod, iprod, rev, irev);
		return -ENODEV;
	}
	dev_info(&oj->spi->dev, "product %02x revision %02x\n", prod, rev);

	/* clear pending motion */
	oj6sh_read(oj, OJ_MOTION, &dummy);
	oj6sh_read(oj, OJ_DELTA_X, &dummy);
	oj6sh_read(oj, OJ_DELTA_Y, &dummy);

	return 0;
}

static int oj6sh_probe(struct spi_device *spi)
{
	static const char * const btn_names[2] = { "left", "right" };
	struct device *dev = &spi->dev;
	struct oj6sh *oj;
	int i, irq, ret;

	oj = devm_kzalloc(dev, sizeof(*oj), GFP_KERNEL);
	if (!oj)
		return -ENOMEM;
	oj->spi = spi;
	spi_set_drvdata(spi, oj);

	spi->bits_per_word = 8;
	spi->mode = SPI_MODE_0;
	ret = spi_setup(spi);
	if (ret)
		return ret;

	oj->shutdown = devm_gpiod_get(dev, "shutdown", GPIOD_OUT_LOW);
	if (IS_ERR(oj->shutdown))
		return dev_err_probe(dev, PTR_ERR(oj->shutdown), "shutdown\n");
	for (i = 0; i < ARRAY_SIZE(oj->btn); i++) {
		char name[16];

		snprintf(name, sizeof(name), "%s-button", btn_names[i]);
		oj->btn[i] = devm_gpiod_get_optional(dev, name, GPIOD_IN);
		if (IS_ERR(oj->btn[i]))
			return dev_err_probe(dev, PTR_ERR(oj->btn[i]), "%s\n",
					     name);
	}

	ret = oj6sh_power_up(oj);
	if (ret)
		return ret;

	oj->input = devm_input_allocate_device(dev);
	if (!oj->input)
		return -ENOMEM;
	oj->input->name = "OJ6SH optical joystick";
	oj->input->phys = "spi/oj6sh";
	oj->input->id.bustype = BUS_SPI;
	input_set_capability(oj->input, EV_REL, REL_X);
	input_set_capability(oj->input, EV_REL, REL_Y);
	input_set_capability(oj->input, EV_REL, REL_WHEEL);
	input_set_capability(oj->input, EV_REL, REL_HWHEEL);
	for (i = 0; i < ARRAY_SIZE(oj->btn); i++)
		input_set_capability(oj->input, EV_KEY, oj6sh_btn_code[i]);

	ret = input_register_device(oj->input);
	if (ret)
		return ret;

	ret = devm_request_threaded_irq(dev, spi->irq, NULL, oj6sh_motion_irq,
					IRQF_ONESHOT, "oj6sh-motion", oj);
	if (ret)
		return dev_err_probe(dev, ret, "motion irq\n");

	for (i = 0; i < ARRAY_SIZE(oj->btn); i++) {
		if (!oj->btn[i])
			continue;
		irq = gpiod_to_irq(oj->btn[i]);
		if (irq < 0)
			return irq;
		ret = devm_request_threaded_irq(dev, irq, NULL,
				oj6sh_button_irq,
				IRQF_ONESHOT | IRQF_TRIGGER_RISING |
				IRQF_TRIGGER_FALLING, "oj6sh-button", oj);
		if (ret)
			return dev_err_probe(dev, ret, "button irq\n");
	}

	return 0;
}

static void oj6sh_shutdown(struct spi_device *spi)
{
	struct oj6sh *oj = spi_get_drvdata(spi);

	if (oj)
		gpiod_set_value_cansleep(oj->shutdown, 1);
}

static const struct of_device_id oj6sh_of_match[] = {
	{ .compatible = "sharp,oj6sh-t25" },
	{ }
};
MODULE_DEVICE_TABLE(of, oj6sh_of_match);

static const struct spi_device_id oj6sh_id[] = {
	{ "oj6sh-t25" },
	{ }
};
MODULE_DEVICE_TABLE(spi, oj6sh_id);

static struct spi_driver oj6sh_driver = {
	.driver = {
		.name = "oj6sh",
		.of_match_table = oj6sh_of_match,
		.dev_groups = oj6sh_groups,
	},
	.id_table = oj6sh_id,
	.probe = oj6sh_probe,
	.shutdown = oj6sh_shutdown,
};
module_spi_driver(oj6sh_driver);

MODULE_DESCRIPTION("OJ6SH-T25 optical joystick (Sharp PC-Z1 NetWalker)");
MODULE_LICENSE("GPL");
