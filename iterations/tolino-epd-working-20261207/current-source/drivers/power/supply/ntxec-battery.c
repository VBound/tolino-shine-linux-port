// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * Minimal battery driver for the Netronix embedded controller used by
 * the original Tolino Shine (EC firmware 0xc851).
 *
 * The raw battery sample is read from EC register 0x41. The conversion
 * table and interpolation behavior were recovered from the vendor
 * Linux 2.6.35 kernel.
 *
 * Charging state follows the vendor ntx_charge_status() for this board
 * (PCB E606E0): external power = VBUS present (GPIO4_19, owned by the USB
 * PHY; we read it through the PHY's VBUS state), charging = EC register
 * 0x60 bit 3 clear. With VBUS present and bit 3 set the battery is full.
 */

#include <linux/errno.h>
#include <linux/mfd/ntxec.h>
#include <linux/module.h>
#include <linux/platform_device.h>
#include <linux/power_supply.h>
#include <linux/regmap.h>
#include <linux/types.h>
#include <linux/gpio/consumer.h>
#include <linux/of.h>
#include <linux/usb/otg.h>
#include <linux/usb/phy.h>
#include <linux/workqueue.h>
#include <linux/devm-helpers.h>

/* the EC changes charging <-> full without an event: poll for it */
#define NTXEC_BATTERY_POLL_MS	10000

#define NTXEC_REG_BATTERY_RAW		0x41
#define NTXEC_REG_CHARGE_STATUS		0x60
#define NTXEC_CHARGE_STATUS_NOT_CHARGING	BIT(3)

#define NTXEC_BATTERY_EMPTY_UV		3400000
#define NTXEC_BATTERY_FULL_UV		4100000

struct ntxec_battery {
	struct ntxec *ec;
	struct power_supply *psy;
	struct power_supply *usb_psy;
	struct usb_phy *phy;
	struct gpio_desc *vbus_gpio;
	struct notifier_block phy_nb;
	struct delayed_work poll_work;
	int last_status;
};

static bool ntxec_battery_vbus(struct ntxec_battery *bat)
{
	/*
	 * The VBUS detect line itself is authoritative: the PHY's event and
	 * OTG state only describe the device role and read "no VBUS" while
	 * the port is in host mode, although a charger may be connected.
	 */
	if (bat->vbus_gpio)
		return gpiod_get_value_cansleep(bat->vbus_gpio) > 0;
	if (!bat->phy)
		return false;
	if (bat->phy->last_event == USB_EVENT_VBUS)
		return true;
	if (bat->phy->last_event == USB_EVENT_NONE && bat->phy->otg)
		return bat->phy->otg->state == OTG_STATE_B_PERIPHERAL;
	return false;
}

static int ntxec_battery_status(struct ntxec_battery *bat)
{
	unsigned int st;

	if (!ntxec_battery_vbus(bat))
		return POWER_SUPPLY_STATUS_DISCHARGING;
	if (regmap_read(bat->ec->regmap, NTXEC_REG_CHARGE_STATUS, &st))
		return POWER_SUPPLY_STATUS_UNKNOWN;
	return (st & NTXEC_CHARGE_STATUS_NOT_CHARGING) ?
		POWER_SUPPLY_STATUS_FULL : POWER_SUPPLY_STATUS_CHARGING;
}

/*
 * Raw ADC thresholds corresponding to 3.0 V through 4.2 V in 0.1 V
 * increments.
 */
static const u16 ntxec_battery_raw_table[] = {
	767, 791, 812, 833, 852, 877, 903,
	928, 950, 979, 993, 1019, 1023,
};

static int ntxec_battery_raw_to_uv(unsigned int raw)
{
	unsigned int i;
	unsigned int low;
	unsigned int high;
	unsigned int delta;
	unsigned int offset;

	raw &= 0x7fff;

	if (raw <= ntxec_battery_raw_table[0])
		return 3000000;

	for (i = 1; i < ARRAY_SIZE(ntxec_battery_raw_table); i++) {
		if (raw <= ntxec_battery_raw_table[i]) {
			low = ntxec_battery_raw_table[i - 1];
			high = ntxec_battery_raw_table[i];

			if (high == low)
				return 3000000 + i * 100000;

			delta = raw - low;
			offset = DIV_ROUND_CLOSEST(delta * 100000,
						   high - low);

			return 3000000 + (i - 1) * 100000 + offset;
		}
	}

	return 4200000;
}

static int ntxec_battery_read_voltage(struct ntxec_battery *bat,
				      int *voltage_uv)
{
	unsigned int raw;
	int ret;

	ret = regmap_read(bat->ec->regmap, NTXEC_REG_BATTERY_RAW, &raw);
	if (ret)
		return ret;

	if (!(raw & 0x7fff))
		return -ENODATA;

	*voltage_uv = ntxec_battery_raw_to_uv(raw);

	return 0;
}

static int ntxec_battery_voltage_to_capacity(int voltage_uv)
{
	if (voltage_uv <= NTXEC_BATTERY_EMPTY_UV)
		return 0;

	if (voltage_uv >= NTXEC_BATTERY_FULL_UV)
		return 100;

	return DIV_ROUND_CLOSEST(
		(voltage_uv - NTXEC_BATTERY_EMPTY_UV) * 100,
		NTXEC_BATTERY_FULL_UV - NTXEC_BATTERY_EMPTY_UV);
}

static enum power_supply_property ntxec_battery_properties[] = {
	POWER_SUPPLY_PROP_STATUS,
	POWER_SUPPLY_PROP_PRESENT,
	POWER_SUPPLY_PROP_VOLTAGE_NOW,
	POWER_SUPPLY_PROP_CAPACITY,
};

static int ntxec_battery_get_property(struct power_supply *psy,
				      enum power_supply_property psp,
				      union power_supply_propval *val)
{
	struct ntxec_battery *bat = power_supply_get_drvdata(psy);
	int voltage_uv;
	int ret;

	switch (psp) {
	case POWER_SUPPLY_PROP_STATUS:
		val->intval = ntxec_battery_status(bat);
		return 0;

	case POWER_SUPPLY_PROP_PRESENT:
		val->intval = 1;
		return 0;

	case POWER_SUPPLY_PROP_VOLTAGE_NOW:
		ret = ntxec_battery_read_voltage(bat, &voltage_uv);
		if (ret)
			return ret;

		val->intval = voltage_uv;
		return 0;

	case POWER_SUPPLY_PROP_CAPACITY:
		ret = ntxec_battery_read_voltage(bat, &voltage_uv);
		if (ret)
			return ret;

		val->intval =
			ntxec_battery_voltage_to_capacity(voltage_uv);
		return 0;

	default:
		return -EINVAL;
	}
}

static const struct power_supply_desc ntxec_battery_desc = {
	.name = "ntxec-battery",
	.type = POWER_SUPPLY_TYPE_BATTERY,
	.properties = ntxec_battery_properties,
	.num_properties = ARRAY_SIZE(ntxec_battery_properties),
	.get_property = ntxec_battery_get_property,
};

static enum power_supply_property ntxec_usb_properties[] = {
	POWER_SUPPLY_PROP_ONLINE,
};

static int ntxec_usb_get_property(struct power_supply *psy,
				  enum power_supply_property psp,
				  union power_supply_propval *val)
{
	struct ntxec_battery *bat = power_supply_get_drvdata(psy);

	if (psp != POWER_SUPPLY_PROP_ONLINE)
		return -EINVAL;
	val->intval = ntxec_battery_vbus(bat);
	return 0;
}

static const struct power_supply_desc ntxec_usb_desc = {
	.name = "ntxec-usb",
	.type = POWER_SUPPLY_TYPE_USB,
	.properties = ntxec_usb_properties,
	.num_properties = ARRAY_SIZE(ntxec_usb_properties),
	.get_property = ntxec_usb_get_property,
};

static char *ntxec_usb_supplied_to[] = { "ntxec-battery" };

/* VBUS change from the USB PHY (atomic notifier chain) */
static int ntxec_battery_phy_notify(struct notifier_block *nb,
				    unsigned long event, void *data)
{
	struct ntxec_battery *bat = container_of(nb, struct ntxec_battery,
						 phy_nb);

	if (bat->usb_psy)
		power_supply_changed(bat->usb_psy);
	if (bat->psy)
		power_supply_changed(bat->psy);
	return NOTIFY_OK;
}

static void ntxec_battery_poll(struct work_struct *work)
{
	struct ntxec_battery *bat = container_of(to_delayed_work(work),
						 struct ntxec_battery,
						 poll_work);
	int status = ntxec_battery_status(bat);

	if (status != bat->last_status) {
		bat->last_status = status;
		power_supply_changed(bat->psy);
	}
	/* freezable: never runs while the I2C bus is suspended */
	queue_delayed_work(system_freezable_wq, &bat->poll_work,
			   msecs_to_jiffies(NTXEC_BATTERY_POLL_MS));
}

static int ntxec_battery_resume(struct device *dev)
{
	struct ntxec_battery *bat = dev_get_drvdata(dev);

	/* re-check status right after resume (cable may have changed) */
	if (bat->phy)
		mod_delayed_work(system_freezable_wq, &bat->poll_work, 0);
	return 0;
}

static DEFINE_SIMPLE_DEV_PM_OPS(ntxec_battery_pm_ops, NULL,
				ntxec_battery_resume);

static int ntxec_battery_probe(struct platform_device *pdev)
{
	struct power_supply_config psy_cfg = {};
	struct power_supply_config usb_cfg = {};
	struct device_node *phy_np;
	struct ntxec_battery *bat;

	bat = devm_kzalloc(&pdev->dev, sizeof(*bat), GFP_KERNEL);
	if (!bat)
		return -ENOMEM;

	bat->ec = dev_get_drvdata(pdev->dev.parent);
	if (!bat->ec)
		return -ENODEV;

	platform_set_drvdata(pdev, bat);

	/* optional: EC node "vbus-gpios", shared with the USB PHY */
	bat->vbus_gpio = devm_fwnode_gpiod_get(&pdev->dev,
					       of_fwnode_handle(pdev->dev.parent->of_node),
					       "vbus", GPIOD_IN | GPIOD_FLAGS_BIT_NONEXCLUSIVE,
					       "ntxec-battery vbus");
	if (IS_ERR(bat->vbus_gpio)) {
		if (PTR_ERR(bat->vbus_gpio) != -ENOENT)
			return dev_err_probe(&pdev->dev, PTR_ERR(bat->vbus_gpio),
					     "failed to get vbus gpio\n");
		bat->vbus_gpio = NULL;
	}

	/* optional: EC node "usb-phy" = the PHY that owns the VBUS GPIO */
	phy_np = of_parse_phandle(pdev->dev.parent->of_node, "usb-phy", 0);
	if (phy_np) {
		bat->phy_nb.notifier_call = ntxec_battery_phy_notify;
		bat->phy = devm_usb_get_phy_by_node(&pdev->dev, phy_np,
						    &bat->phy_nb);
		of_node_put(phy_np);
		if (IS_ERR(bat->phy))
			return dev_err_probe(&pdev->dev, PTR_ERR(bat->phy),
					     "failed to get usb-phy\n");
	}

	psy_cfg.drv_data = bat;
	psy_cfg.of_node = pdev->dev.parent->of_node;

	bat->psy = devm_power_supply_register(&pdev->dev,
					      &ntxec_battery_desc,
					      &psy_cfg);
	if (IS_ERR(bat->psy))
		return dev_err_probe(&pdev->dev, PTR_ERR(bat->psy),
				     "failed to register battery\n");

	if (bat->phy) {
		usb_cfg.drv_data = bat;
		usb_cfg.supplied_to = ntxec_usb_supplied_to;
		usb_cfg.num_supplicants = ARRAY_SIZE(ntxec_usb_supplied_to);
		bat->usb_psy = devm_power_supply_register(&pdev->dev,
							  &ntxec_usb_desc,
							  &usb_cfg);
		if (IS_ERR(bat->usb_psy))
			return dev_err_probe(&pdev->dev, PTR_ERR(bat->usb_psy),
					     "failed to register usb supply\n");
	}

	if (bat->phy) {
		int ret;

		bat->last_status = POWER_SUPPLY_STATUS_UNKNOWN;
		ret = devm_delayed_work_autocancel(&pdev->dev, &bat->poll_work,
						   ntxec_battery_poll);
		if (ret)
			return ret;
		queue_delayed_work(system_freezable_wq, &bat->poll_work,
				   msecs_to_jiffies(1000));
	}

	dev_info(&pdev->dev, "registered c851 battery%s\n",
		 bat->phy ? " with charge status" : "");

	return 0;
}

static struct platform_driver ntxec_battery_driver = {
	.probe = ntxec_battery_probe,
	.driver = {
		.name = "ntxec-battery",
		.pm = pm_sleep_ptr(&ntxec_battery_pm_ops),
	},
};
module_platform_driver(ntxec_battery_driver);

MODULE_AUTHOR("VBound and contributors");
MODULE_DESCRIPTION("Minimal battery driver for Tolino Shine NTXEC c851");
MODULE_LICENSE("GPL");
MODULE_ALIAS("platform:ntxec-battery");
