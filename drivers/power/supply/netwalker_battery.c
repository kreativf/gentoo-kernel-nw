// SPDX-License-Identifier: GPL-2.0
/*
 * Battery and AC adapter of the Sharp PC-Z1 NetWalker.
 *
 * The board charges its 2-cell Li-ion battery with a stand-alone TI bq24105;
 * the MC13892's own charger is unused. Following Sharp's vendor kernel
 * (drivers/mxc/pmic/mc13892/pmic_battery.c):
 *  - battery voltage on MC13892 ADIN5, DC input voltage on ADIN7, both behind
 *    dividers that are only connected while REFON is high,
 *  - charge state from the bq24105 STAT1/STAT2 outputs,
 *  - the BAT_AC2 power path switch is set every poll: 0 (run from DC input)
 *    while the adapter delivers >= 8.5 V, 1 (run from battery) otherwise,
 *    and back to 0 on shutdown (as the vendor gpio_poweroff() does).
 */

#include <linux/delay.h>
#include <linux/device.h>
#include <linux/gpio/consumer.h>
#include <linux/mfd/mc13xxx.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/power_supply.h>
#include <linux/spi/spi.h>
#include <linux/workqueue.h>

#define NW_POLL_MS		5000
#define NW_DCIN_GOOD_MV		8500
#define NW_BATT_FULL_UV		8300000

/* Sharp's batt_cap[] thresholds (raw 947/892/873/771/770) in mV -> % */
static const struct { int mv, pct; } nw_cap_table[] = {
	{ 8300, 100 },
	{ 7932, 90 },
	{ 7471, 50 },
	{ 7312, 20 },
	{ 6458, 8 },
	{ 6449, 2 },
	{ 0, 0 },
};

struct nw_battery {
	struct device *dev;
	struct mc13xxx *mc13xxx;
	struct gpio_desc *refon;
	struct gpio_desc *stat1;	/* "charging" */
	struct gpio_desc *stat2;	/* "complete" */
	struct gpio_desc *power_path;	/* BAT_AC2: 1 = run from battery */
	struct power_supply *ac;
	struct power_supply *bat;
	struct delayed_work work;
	struct mutex lock;
	int batt_mv;
	int dcin_mv;
	bool online;
	bool valid;
	unsigned long charging_seen;	/* jiffies of the last STAT1 = charging */
};

static int nw_convert(struct nw_battery *nw, unsigned int *batt_raw,
		      unsigned int *dcin_raw)
{
	unsigned int sample[4];
	int ret, tries;

	for (tries = 0; tries < 10; tries++) {
		gpiod_set_value_cansleep(nw->refon, 1);
		ret = mc13xxx_adc_do_conversion(nw->mc13xxx,
						MC13XXX_ADC_MODE_MULT_CHAN,
						0, 0, false, sample);
		gpiod_set_value_cansleep(nw->refon, 0);
		if (ret != -EBUSY)
			break;
		msleep(20);	/* hwmon or touchscreen conversion running */
	}
	if (ret)
		return ret;

	/* MULT_CHAN: sample[n] holds channel n in 11:2, channel n + 4 in 23:14 */
	*batt_raw = (sample[1] >> 14) & 0x3ff;
	*dcin_raw = (sample[3] >> 14) & 0x3ff;

	return 0;
}

static void nw_update(struct nw_battery *nw)
{
	unsigned int b[5], d[5], bmin = ~0u, bmax = 0, bsum = 0;
	int i, n = 0, ret;

	/* 5 samples, drop min and max, average the rest (as the vendor) */
	for (i = 0; i < 5; i++) {
		ret = nw_convert(nw, &b[n], &d[n]);
		if (ret) {
			dev_dbg(nw->dev, "ADC conversion failed: %d\n", ret);
			continue;
		}
		bmin = min(bmin, b[n]);
		bmax = max(bmax, b[n]);
		bsum += b[n];
		n++;
		if (i < 4)
			msleep(10);
	}
	if (n < 3)
		return;

	mutex_lock(&nw->lock);
	nw->batt_mv = (bsum - bmin - bmax) * 8300 / (991 * (n - 2));
	nw->dcin_mv = d[n - 1] * 20398 / 1023;
	nw->online = nw->dcin_mv >= NW_DCIN_GOOD_MV;
	nw->valid = true;
	mutex_unlock(&nw->lock);

	if (gpiod_get_value_cansleep(nw->stat1) > 0)
		nw->charging_seen = jiffies;

	if (nw->power_path)
		gpiod_direction_output(nw->power_path, !nw->online);
}

static void nw_work(struct work_struct *work)
{
	struct nw_battery *nw = container_of(to_delayed_work(work),
					     struct nw_battery, work);
	bool was_online = nw->online;

	nw_update(nw);
	if (nw->online != was_online)
		power_supply_changed(nw->ac);
	power_supply_changed(nw->bat);

	schedule_delayed_work(&nw->work, msecs_to_jiffies(NW_POLL_MS));
}

static int nw_capacity(int mv)
{
	int i;

	if (mv >= nw_cap_table[0].mv)
		return 100;
	for (i = 1; i < ARRAY_SIZE(nw_cap_table); i++) {
		int hi_mv = nw_cap_table[i - 1].mv, hi = nw_cap_table[i - 1].pct;
		int lo_mv = nw_cap_table[i].mv, lo = nw_cap_table[i].pct;

		if (mv >= lo_mv)
			return lo + (mv - lo_mv) * (hi - lo) / (hi_mv - lo_mv);
	}
	return 0;
}

static int nw_status(struct nw_battery *nw)
{
	int charging = gpiod_get_value_cansleep(nw->stat1);
	int complete = gpiod_get_value_cansleep(nw->stat2);

	if (!nw->online)
		return POWER_SUPPLY_STATUS_DISCHARGING;
	if (complete > 0)
		return POWER_SUPPLY_STATUS_FULL;
	/*
	 * The bq24105 pulses STAT1 during top-off charging; report charging
	 * while it was seen within the last 30 s instead of flickering.
	 */
	if (charging > 0)
		nw->charging_seen = jiffies;
	if (nw->charging_seen &&
	    time_before(jiffies, nw->charging_seen + 30 * HZ))
		return POWER_SUPPLY_STATUS_CHARGING;
	return POWER_SUPPLY_STATUS_NOT_CHARGING;
}

static int nw_ac_get(struct power_supply *psy, enum power_supply_property psp,
		     union power_supply_propval *val)
{
	struct nw_battery *nw = power_supply_get_drvdata(psy);

	switch (psp) {
	case POWER_SUPPLY_PROP_ONLINE:
		val->intval = nw->online;
		return 0;
	case POWER_SUPPLY_PROP_VOLTAGE_NOW:
		val->intval = nw->dcin_mv * 1000;
		return 0;
	default:
		return -EINVAL;
	}
}

static int nw_bat_get(struct power_supply *psy, enum power_supply_property psp,
		      union power_supply_propval *val)
{
	struct nw_battery *nw = power_supply_get_drvdata(psy);
	int ret = 0;

	mutex_lock(&nw->lock);
	if (!nw->valid && psp != POWER_SUPPLY_PROP_PRESENT &&
	    psp != POWER_SUPPLY_PROP_TECHNOLOGY) {
		ret = -EAGAIN;
		goto out;
	}

	switch (psp) {
	case POWER_SUPPLY_PROP_STATUS:
		val->intval = nw_status(nw);
		break;
	case POWER_SUPPLY_PROP_PRESENT:
		val->intval = 1;
		break;
	case POWER_SUPPLY_PROP_TECHNOLOGY:
		val->intval = POWER_SUPPLY_TECHNOLOGY_LION;
		break;
	case POWER_SUPPLY_PROP_VOLTAGE_NOW:
		val->intval = nw->batt_mv * 1000;
		break;
	case POWER_SUPPLY_PROP_VOLTAGE_MAX_DESIGN:
		val->intval = NW_BATT_FULL_UV;
		break;
	case POWER_SUPPLY_PROP_CAPACITY:
		val->intval = nw_capacity(nw->batt_mv);
		break;
	default:
		ret = -EINVAL;
	}
out:
	mutex_unlock(&nw->lock);
	return ret;
}

static enum power_supply_property nw_ac_props[] = {
	POWER_SUPPLY_PROP_ONLINE,
	POWER_SUPPLY_PROP_VOLTAGE_NOW,
};

static enum power_supply_property nw_bat_props[] = {
	POWER_SUPPLY_PROP_STATUS,
	POWER_SUPPLY_PROP_PRESENT,
	POWER_SUPPLY_PROP_TECHNOLOGY,
	POWER_SUPPLY_PROP_VOLTAGE_NOW,
	POWER_SUPPLY_PROP_VOLTAGE_MAX_DESIGN,
	POWER_SUPPLY_PROP_CAPACITY,
};

static char *nw_supplied_to[] = { "battery" };

static const struct power_supply_desc nw_ac_desc = {
	.name = "ac",
	.type = POWER_SUPPLY_TYPE_MAINS,
	.properties = nw_ac_props,
	.num_properties = ARRAY_SIZE(nw_ac_props),
	.get_property = nw_ac_get,
};

static const struct power_supply_desc nw_bat_desc = {
	.name = "battery",
	.type = POWER_SUPPLY_TYPE_BATTERY,
	.properties = nw_bat_props,
	.num_properties = ARRAY_SIZE(nw_bat_props),
	.get_property = nw_bat_get,
};

static int nw_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct power_supply_config cfg = {};
	struct device_node *pmic_np;
	struct device *pmic;
	struct nw_battery *nw;

	nw = devm_kzalloc(dev, sizeof(*nw), GFP_KERNEL);
	if (!nw)
		return -ENOMEM;
	nw->dev = dev;
	mutex_init(&nw->lock);

	pmic_np = of_parse_phandle(dev->of_node, "pmic", 0);
	if (!pmic_np)
		return dev_err_probe(dev, -EINVAL, "no pmic phandle\n");
	pmic = bus_find_device_by_of_node(&spi_bus_type, pmic_np);
	of_node_put(pmic_np);
	if (!pmic || !dev_get_drvdata(pmic)) {
		put_device(pmic);
		return -EPROBE_DEFER;
	}
	nw->mc13xxx = dev_get_drvdata(pmic);
	put_device(pmic);

	nw->refon = devm_gpiod_get(dev, "refon", GPIOD_OUT_LOW);
	if (IS_ERR(nw->refon))
		return dev_err_probe(dev, PTR_ERR(nw->refon), "refon\n");
	nw->stat1 = devm_gpiod_get(dev, "charging", GPIOD_IN);
	if (IS_ERR(nw->stat1))
		return dev_err_probe(dev, PTR_ERR(nw->stat1), "charging\n");
	nw->stat2 = devm_gpiod_get(dev, "complete", GPIOD_IN);
	if (IS_ERR(nw->stat2))
		return dev_err_probe(dev, PTR_ERR(nw->stat2), "complete\n");
	/* kept as the bootloader left it until the first measurement */
	nw->power_path = devm_gpiod_get_optional(dev, "power-path", GPIOD_ASIS);
	if (IS_ERR(nw->power_path))
		return dev_err_probe(dev, PTR_ERR(nw->power_path),
				     "power-path\n");

	platform_set_drvdata(pdev, nw);
	INIT_DELAYED_WORK(&nw->work, nw_work);

	cfg.drv_data = nw;
	cfg.fwnode = dev_fwnode(dev);
	cfg.supplied_to = nw_supplied_to;
	cfg.num_supplicants = ARRAY_SIZE(nw_supplied_to);
	nw->ac = devm_power_supply_register(dev, &nw_ac_desc, &cfg);
	if (IS_ERR(nw->ac))
		return PTR_ERR(nw->ac);

	cfg.supplied_to = NULL;
	cfg.num_supplicants = 0;
	nw->bat = devm_power_supply_register(dev, &nw_bat_desc, &cfg);
	if (IS_ERR(nw->bat))
		return PTR_ERR(nw->bat);

	nw_update(nw);
	if (nw->valid)
		dev_info(dev, "battery %d mV, DC input %d mV (%s)\n",
			 nw->batt_mv, nw->dcin_mv,
			 nw->online ? "adapter" : "battery");
	schedule_delayed_work(&nw->work, msecs_to_jiffies(NW_POLL_MS));

	return 0;
}

static void nw_remove(struct platform_device *pdev)
{
	struct nw_battery *nw = platform_get_drvdata(pdev);

	cancel_delayed_work_sync(&nw->work);
}

/* vendor gpio_poweroff(): DC input power path before the latch drops */
static void nw_shutdown(struct platform_device *pdev)
{
	struct nw_battery *nw = platform_get_drvdata(pdev);

	cancel_delayed_work_sync(&nw->work);
	if (nw->power_path)
		gpiod_direction_output(nw->power_path, 0);
}

static const struct of_device_id nw_of_match[] = {
	{ .compatible = "sharp,pc-z1-battery" },
	{ }
};
MODULE_DEVICE_TABLE(of, nw_of_match);

static struct platform_driver nw_driver = {
	.probe = nw_probe,
	.remove = nw_remove,
	.shutdown = nw_shutdown,
	.driver = {
		.name = "netwalker-battery",
		.of_match_table = nw_of_match,
	},
};
module_platform_driver(nw_driver);

MODULE_DESCRIPTION("Sharp PC-Z1 NetWalker battery and AC adapter");
MODULE_LICENSE("GPL");
