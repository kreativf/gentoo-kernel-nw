// SPDX-License-Identifier: GPL-2.0-only
/*
 * Driver for the Freescale Semiconductor MC13783 and MC13892 touchscreen.
 *
 * Copyright 2004-2007 Freescale Semiconductor, Inc. All Rights Reserved.
 * Copyright (C) 2009 Sascha Hauer, Pengutronix
 *
 * Initial development of this code was funded by
 * Phytec Messtechnik GmbH, http://www.phytec.de/
 */
#include <linux/platform_device.h>
#include <linux/mfd/mc13783.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/input.h>
#include <linux/sched.h>
#include <linux/slab.h>
#include <linux/init.h>

#define MC13783_TS_NAME	"mc13783-ts"
#define MC13892_TS_NAME	"MC13892 touchscreen"

#define DEFAULT_SAMPLE_TOLERANCE 300

static unsigned int sample_tolerance = DEFAULT_SAMPLE_TOLERANCE;
module_param(sample_tolerance, uint, S_IRUGO | S_IWUSR);
MODULE_PARM_DESC(sample_tolerance,
		"If the minimal and maximal value read out for one axis (out "
		"of three) differ by this value (default: "
		__stringify(DEFAULT_SAMPLE_TOLERANCE) ") or more, the reading "
		"is supposed to be wrong and is discarded.  Set to 0 to "
		"disable this check.");

static bool mc13892_raw;
module_param_named(raw, mc13892_raw, bool, 0644);
MODULE_PARM_DESC(raw,
		"MC13892: report the uncalibrated 10-bit ADC readings (0..1023 on "
		"both axes, Y not inverted) instead of screen coordinates.");

enum mc13xxx_ts_chip {
	MC13XXX_TS_MC13783,
	MC13XXX_TS_MC13892,
};

/*
 * MC13892 (Sharp PC-Z1 NetWalker, values from Sharp's mxc_ts.c/pmic_adc.c):
 * the panel is sampled every 20 ms while touched; with no contact the
 * contact-resistance channel reads full scale (>= 1000 of 1023).
 */
#define MC13892_TS_ATO			5	/* ADC1 0x002800 */
#define MC13892_TS_NO_CONTACT		1000
#define MC13892_TS_DELTA_MAX		50
#define MC13892_TS_DEADBAND_X		6
#define MC13892_TS_DEADBAND_Y		3
#define MC13892_TS_WIDTH		1024
#define MC13892_TS_HEIGHT		600

static struct mc13xxx_ts_platform_data mc13892_ts_default_pdata = {
	.ato = MC13892_TS_ATO,
	.atox = false,
};

struct mc13783_ts_priv {
	struct input_dev *idev;
	struct mc13xxx *mc13xxx;
	struct delayed_work work;
	unsigned int sample[4];
	struct mc13xxx_ts_platform_data *touch;
	enum mc13xxx_ts_chip chip;
	/* MC13892: pen down, sampling by timer with the pen interrupt off */
	bool polling;
	int last_x, last_y;
};

static irqreturn_t mc13783_ts_handler(int irq, void *data)
{
	struct mc13783_ts_priv *priv = data;

	if (priv->chip == MC13XXX_TS_MC13892) {
		/* stale pen interrupt while already sampling */
		if (!READ_ONCE(priv->polling))
			mod_delayed_work(system_wq, &priv->work, 0);
		return IRQ_HANDLED;
	}

	/*
	 * Kick off reading coordinates. Note that if work happens already
	 * be queued for future execution (it rearms itself) it will not
	 * be rescheduled for immediate execution here. However the rearm
	 * delay is HZ / 50 which is acceptable.
	 */
	schedule_delayed_work(&priv->work, 0);

	return IRQ_HANDLED;
}

#define sort3(a0, a1, a2) ({						\
		if (a0 > a1)						\
			swap(a0, a1);					\
		if (a1 > a2)						\
			swap(a1, a2);					\
		if (a0 > a1)						\
			swap(a0, a1);					\
		})

static void mc13783_ts_report_sample(struct mc13783_ts_priv *priv)
{
	struct input_dev *idev = priv->idev;
	int x0, x1, x2, y0, y1, y2;
	int cr0, cr1;

	/*
	 * the values are 10-bit wide only, but the two least significant
	 * bits are for future 12 bit use and reading yields 0
	 */
	x0 = priv->sample[0] & 0xfff;
	x1 = priv->sample[1] & 0xfff;
	x2 = priv->sample[2] & 0xfff;
	y0 = priv->sample[3] & 0xfff;
	y1 = (priv->sample[0] >> 12) & 0xfff;
	y2 = (priv->sample[1] >> 12) & 0xfff;
	cr0 = (priv->sample[2] >> 12) & 0xfff;
	cr1 = (priv->sample[3] >> 12) & 0xfff;

	dev_dbg(&idev->dev,
		"x: (% 4d,% 4d,% 4d) y: (% 4d, % 4d,% 4d) cr: (% 4d, % 4d)\n",
		x0, x1, x2, y0, y1, y2, cr0, cr1);

	sort3(x0, x1, x2);
	sort3(y0, y1, y2);

	cr0 = (cr0 + cr1) / 2;

	if (!cr0 || !sample_tolerance ||
			(x2 - x0 < sample_tolerance &&
			 y2 - y0 < sample_tolerance)) {
		/* report the median coordinate and average pressure */
		if (cr0) {
			input_report_abs(idev, ABS_X, x1);
			input_report_abs(idev, ABS_Y, y1);

			dev_dbg(&idev->dev, "report (%d, %d, %d)\n",
					x1, y1, 0x1000 - cr0);
			schedule_delayed_work(&priv->work, HZ / 50);
		} else {
			dev_dbg(&idev->dev, "report release\n");
		}

		input_report_abs(idev, ABS_PRESSURE,
				cr0 ? 0x1000 - cr0 : cr0);
		input_report_key(idev, BTN_TOUCH, cr0);
		input_sync(idev);
	} else {
		dev_dbg(&idev->dev, "discard event\n");
	}
}

/* (re-)arm the pen-down interrupt: ADC0 TSMOD = 1 plus ADREFEN (0x001400) */
static int mc13892_ts_arm(struct mc13783_ts_priv *priv, bool on)
{
	int ret;

	mc13xxx_lock(priv->mc13xxx);
	ret = mc13xxx_reg_rmw(priv->mc13xxx, MC13XXX_ADC0,
			MC13XXX_ADC0_TSMOD_MASK | MC13XXX_ADC0_ADREFEN,
			on ? MC13XXX_ADC0_TSMOD0 | MC13XXX_ADC0_ADREFEN : 0);
	mc13xxx_unlock(priv->mc13xxx);

	return ret;
}

/*
 * Sharp's fixed calibration for the PC-Z1 panel (mxc_ts.c), from the
 * 10-bit readings to 1024x600 screen pixels; Y is inverted.
 */
static void mc13892_ts_calibrate(int *x, int *y)
{
	*x = (*x * 1000 / 950 - 50) * 1024 / 1000;
	*y = 600 - ((*y * 970 / 905 - 65) * 600 / 970);

	*x = clamp(*x, 0, MC13892_TS_WIDTH - 1);
	*y = clamp(*y, 0, MC13892_TS_HEIGHT - 1);
}

static void mc13892_ts_work(struct mc13783_ts_priv *priv)
{
	struct input_dev *idev = priv->idev;
	int x0, x1, y0, y1, cr;
	int x, y;
	int ret;

	ret = mc13xxx_adc_do_conversion(priv->mc13xxx, MC13XXX_ADC_MODE_TS,
					12, priv->touch->ato,
					priv->touch->atox, priv->sample);
	if (ret == -EBUSY) {
		/* another ADC user (battery, hwmon) is converting */
		schedule_delayed_work(&priv->work, HZ / 50);
		return;
	}
	if (ret) {
		dev_warn_ratelimited(&idev->dev, "conversion failed: %d\n",
				     ret);
		cr = MC13892_TS_NO_CONTACT;	/* treat as pen up, re-arm */
		goto release;
	}

	/*
	 * Result layout as on the MC13783 (10-bit values): ADD1 of the four
	 * reads = X, X, X, Y; ADD2 = Y, Y, contact, contact. Sharp's driver
	 * uses the first two X/Y readings and the first contact reading.
	 */
	x0 = (priv->sample[0] >> 2) & 0x3ff;
	x1 = (priv->sample[1] >> 2) & 0x3ff;
	y0 = (priv->sample[3] >> 2) & 0x3ff;
	y1 = (priv->sample[0] >> 14) & 0x3ff;
	cr = (priv->sample[2] >> 14) & 0x3ff;

	dev_dbg(&idev->dev, "x %d %d y %d %d cr %d (%06x %06x %06x %06x)\n",
		x0, x1, y0, y1, cr, priv->sample[0], priv->sample[1],
		priv->sample[2], priv->sample[3]);

	if (cr >= MC13892_TS_NO_CONTACT)
		goto release;

	WRITE_ONCE(priv->polling, true);
	schedule_delayed_work(&priv->work, HZ / 50);

	if (abs(x0 - x1) > MC13892_TS_DELTA_MAX ||
	    abs(y0 - y1) > MC13892_TS_DELTA_MAX)
		return;		/* noisy sample, drop it */

	x = (x0 + x1) / 2;
	y = (y0 + y1) / 2;

	if (!mc13892_raw) {
		mc13892_ts_calibrate(&x, &y);
		/* Sharp's dead band against jitter while the pen rests */
		if (abs(priv->last_x - x) < MC13892_TS_DEADBAND_X &&
		    abs(priv->last_y - y) < MC13892_TS_DEADBAND_Y) {
			x = priv->last_x;
			y = priv->last_y;
		}
	}
	priv->last_x = x;
	priv->last_y = y;

	input_report_abs(idev, ABS_X, x);
	input_report_abs(idev, ABS_Y, y);
	input_report_abs(idev, ABS_PRESSURE, 1023 - cr);
	input_report_key(idev, BTN_TOUCH, 1);
	input_sync(idev);
	return;

release:
	if (READ_ONCE(priv->polling)) {
		input_report_abs(idev, ABS_PRESSURE, 0);
		input_report_key(idev, BTN_TOUCH, 0);
		input_sync(idev);
	}
	WRITE_ONCE(priv->polling, false);
	/* the conversion left TSMOD = 0: wait for the next pen-down */
	mc13892_ts_arm(priv, true);
}

static void mc13783_ts_work(struct work_struct *work)
{
	struct mc13783_ts_priv *priv =
		container_of(work, struct mc13783_ts_priv, work.work);
	unsigned int mode = MC13XXX_ADC_MODE_TS;
	unsigned int channel = 12;

	if (priv->chip == MC13XXX_TS_MC13892) {
		mc13892_ts_work(priv);
		return;
	}

	if (mc13xxx_adc_do_conversion(priv->mc13xxx,
				mode, channel,
				priv->touch->ato, priv->touch->atox,
				priv->sample) == 0)
		mc13783_ts_report_sample(priv);
}

/*
 * MC13892: nothing runs while the device is closed or inhibited (TSMOD = 0,
 * pen interrupt freed, no work). Open arms the pen-down interrupt and takes
 * one sample in case the pen is already down.
 */
static int mc13892_ts_open(struct mc13783_ts_priv *priv)
{
	int ret;

	WRITE_ONCE(priv->polling, false);

	ret = mc13892_ts_arm(priv, true);
	if (ret)
		return ret;

	ret = mc13xxx_irq_request(priv->mc13xxx, MC13XXX_IRQ_TS,
				  mc13783_ts_handler, "mc13892-ts", priv);
	if (ret) {
		mc13892_ts_arm(priv, false);
		return ret;
	}

	schedule_delayed_work(&priv->work, 0);
	return 0;
}

static void mc13892_ts_close(struct mc13783_ts_priv *priv)
{
	mc13xxx_irq_free(priv->mc13xxx, MC13XXX_IRQ_TS, priv);
	cancel_delayed_work_sync(&priv->work);
	mc13892_ts_arm(priv, false);
	WRITE_ONCE(priv->polling, false);
}

static int mc13783_ts_open(struct input_dev *dev)
{
	struct mc13783_ts_priv *priv = input_get_drvdata(dev);
	int ret;

	if (priv->chip == MC13XXX_TS_MC13892)
		return mc13892_ts_open(priv);

	mc13xxx_lock(priv->mc13xxx);

	ret = mc13xxx_irq_request(priv->mc13xxx, MC13XXX_IRQ_TS,
		mc13783_ts_handler, MC13783_TS_NAME, priv);
	if (ret)
		goto out;

	ret = mc13xxx_reg_rmw(priv->mc13xxx, MC13XXX_ADC0,
			MC13XXX_ADC0_TSMOD_MASK, MC13XXX_ADC0_TSMOD0);
	if (ret)
		mc13xxx_irq_free(priv->mc13xxx, MC13XXX_IRQ_TS, priv);
out:
	mc13xxx_unlock(priv->mc13xxx);
	return ret;
}

static void mc13783_ts_close(struct input_dev *dev)
{
	struct mc13783_ts_priv *priv = input_get_drvdata(dev);

	if (priv->chip == MC13XXX_TS_MC13892) {
		mc13892_ts_close(priv);
		return;
	}

	mc13xxx_lock(priv->mc13xxx);
	mc13xxx_reg_rmw(priv->mc13xxx, MC13XXX_ADC0,
			MC13XXX_ADC0_TSMOD_MASK, 0);
	mc13xxx_irq_free(priv->mc13xxx, MC13XXX_IRQ_TS, priv);
	mc13xxx_unlock(priv->mc13xxx);

	cancel_delayed_work_sync(&priv->work);
}

static int mc13783_ts_probe(struct platform_device *pdev)
{
	struct mc13783_ts_priv *priv;
	struct input_dev *idev;
	int ret = -ENOMEM;

	priv = kzalloc(sizeof(*priv), GFP_KERNEL);
	idev = input_allocate_device();
	if (!priv || !idev)
		goto err_free_mem;

	INIT_DELAYED_WORK(&priv->work, mc13783_ts_work);
	priv->mc13xxx = dev_get_drvdata(pdev->dev.parent);
	priv->idev = idev;
	priv->chip = platform_get_device_id(pdev)->driver_data;
	priv->touch = dev_get_platdata(&pdev->dev);
	if (!priv->touch && priv->chip == MC13XXX_TS_MC13892)
		/* DT: fsl,mc13xxx-uses-touch, no platform data */
		priv->touch = &mc13892_ts_default_pdata;
	if (!priv->touch) {
		dev_err(&pdev->dev, "missing platform data\n");
		ret = -ENODEV;
		goto err_free_mem;
	}

	idev->dev.parent = &pdev->dev;

	idev->evbit[0] = BIT_MASK(EV_KEY) | BIT_MASK(EV_ABS);
	idev->keybit[BIT_WORD(BTN_TOUCH)] = BIT_MASK(BTN_TOUCH);
	if (priv->chip == MC13XXX_TS_MC13892) {
		idev->name = MC13892_TS_NAME;
		idev->id.bustype = BUS_HOST;
		__set_bit(INPUT_PROP_DIRECT, idev->propbit);
		input_set_abs_params(idev, ABS_X, 0, MC13892_TS_WIDTH - 1,
				     0, 0);
		input_set_abs_params(idev, ABS_Y, 0, MC13892_TS_HEIGHT - 1,
				     0, 0);
		input_set_abs_params(idev, ABS_PRESSURE, 0, 1023, 0, 0);
	} else {
		idev->name = MC13783_TS_NAME;
		input_set_abs_params(idev, ABS_X, 0, 0xfff, 0, 0);
		input_set_abs_params(idev, ABS_Y, 0, 0xfff, 0, 0);
		input_set_abs_params(idev, ABS_PRESSURE, 0, 0xfff, 0, 0);
	}

	idev->open = mc13783_ts_open;
	idev->close = mc13783_ts_close;

	input_set_drvdata(idev, priv);

	ret = input_register_device(priv->idev);
	if (ret) {
		dev_err(&pdev->dev,
			"register input device failed with %d\n", ret);
		goto err_free_mem;
	}

	platform_set_drvdata(pdev, priv);
	return 0;

err_free_mem:
	input_free_device(idev);
	kfree(priv);
	return ret;
}

static void mc13783_ts_remove(struct platform_device *pdev)
{
	struct mc13783_ts_priv *priv = platform_get_drvdata(pdev);

	input_unregister_device(priv->idev);
	kfree(priv);
}

static const struct platform_device_id mc13783_ts_id_table[] = {
	{ "mc13783-ts", MC13XXX_TS_MC13783 },
	{ "mc13892-ts", MC13XXX_TS_MC13892 },
	{ }
};
MODULE_DEVICE_TABLE(platform, mc13783_ts_id_table);

static struct platform_driver mc13783_ts_driver = {
	.probe		= mc13783_ts_probe,
	.id_table	= mc13783_ts_id_table,
	.remove		= mc13783_ts_remove,
	.driver		= {
		.name	= MC13783_TS_NAME,
	},
};

module_platform_driver(mc13783_ts_driver);

MODULE_DESCRIPTION("MC13783/MC13892 input touchscreen driver");
MODULE_AUTHOR("Sascha Hauer <s.hauer@pengutronix.de>");
MODULE_LICENSE("GPL v2");
