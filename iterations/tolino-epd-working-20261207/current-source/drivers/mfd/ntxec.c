// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * The Netronix embedded controller is a microcontroller found in some
 * e-book readers designed by the original design manufacturer Netronix, Inc.
 * It contains RTC, battery monitoring, system power management, and PWM
 * functionality.
 *
 * This driver implements register access, version detection, and system
 * power-off/reset.
 *
 * Copyright 2020 Jonathan Neuschäfer <j.neuschaefer@gmx.net>
 */

#include <linux/delay.h>
#include <linux/errno.h>
#include <linux/i2c.h>
#include <linux/mfd/core.h>
#include <linux/mfd/ntxec.h>
#include <linux/module.h>
#include <linux/pm.h>
#include <linux/reboot.h>
#include <linux/regmap.h>
#include <linux/types.h>
#include <linux/unaligned.h>

#define NTXEC_REG_VERSION	0x00
#define NTXEC_REG_POWEROFF	0x50
#define NTXEC_REG_POWERKEEP	0x70
#define NTXEC_REG_RESET		0x90
#define NTXEC_REG_FRONTLIGHT_ENABLE	0xa3

#define NTXEC_POWEROFF_VALUE	0x0100
#define NTXEC_POWERKEEP_VALUE	0x0800
#define NTXEC_RESET_VALUE	0xff00

static struct i2c_client *poweroff_restart_client;

static void ntxec_poweroff(void)
{
	int res, attempt;
	u8 buf[3] = { NTXEC_REG_POWEROFF };
	struct i2c_msg msgs[] = {
		{
			.addr = poweroff_restart_client->addr,
			.flags = 0,
			.len = sizeof(buf),
			.buf = buf,
		},
	};

	put_unaligned_be16(NTXEC_POWEROFF_VALUE, buf + 1);

	/*
	 * The time from the register write until the host CPU is powered off
	 * has been observed to be about 2.5 to 3 seconds. The EC does not
	 * always act on the first request, so repeat it until the power is
	 * gone, like the vendor kernel (mc13892_power_off: request, 1.4 s,
	 * again, forever). Returning would leave the CPU running in a halt
	 * loop and drain the battery. Interrupts are off here: busy-wait.
	 */
	for (attempt = 1; ; attempt++) {
		res = i2c_transfer(poweroff_restart_client->adapter, msgs,
				   ARRAY_SIZE(msgs));
		if (res < 0)
			dev_warn(&poweroff_restart_client->dev,
				 "Failed to power off (err = %d)\n", res);
		if (attempt > 1)
			dev_emerg(&poweroff_restart_client->dev,
				  "still powered, power-off request %d\n", attempt);
		mdelay(attempt == 1 ? 4000 : 1400);
	}
}

static int ntxec_restart(struct notifier_block *nb,
			 unsigned long action, void *data)
{
	int res, attempt;
	u8 buf[3] = { NTXEC_REG_RESET };
	/*
	 * NOTE: The lower half of the reset value is not sent, because sending
	 * it causes an I2C error. (The reset handler in the downstream driver
	 * does send the full two-byte value, but doesn't check the result).
	 */
	struct i2c_msg msgs[] = {
		{
			.addr = poweroff_restart_client->addr,
			.flags = 0,
			.len = sizeof(buf) - 1,
			.buf = buf,
		},
	};

	put_unaligned_be16(NTXEC_RESET_VALUE, buf + 1);

	/*
	 * The EC reset power-cycles the whole board (U-Boot reports a power-on
	 * reset). Like the power-off request it may be ignored once, so try a
	 * few times before falling back to the next handler (SoC watchdog).
	 */
	for (attempt = 1; attempt <= 3; attempt++) {
		dev_emerg(&poweroff_restart_client->dev,
			  "restart request %d (irqs %s)\n", attempt,
			  irqs_disabled() ? "off" : "on");
		res = i2c_transfer(poweroff_restart_client->adapter, msgs,
				   ARRAY_SIZE(msgs));
		dev_emerg(&poweroff_restart_client->dev,
			  "restart request %d sent: %d\n", attempt, res);
		mdelay(2000);
	}

	return NOTIFY_DONE;
}

/*
 * Restart early: first in the kernel's restart sequence, before any
 * device is shut down - the same situation as a reset written from user
 * space, which power-cycles the board reliably. After device shutdown the
 * EC reset leaves the board stuck. If the board is still running after
 * 3 s, the late restart handler below tries again.
 */
static int ntxec_reboot_notify(struct notifier_block *nb, unsigned long action,
			       void *data)
{
	u8 buf[2] = { NTXEC_REG_RESET, NTXEC_RESET_VALUE >> 8 };
	struct i2c_msg msg = {
		.addr = poweroff_restart_client->addr,
		.flags = 0,
		.len = sizeof(buf),
		.buf = buf,
	};
	int res;

	if (action != SYS_RESTART || !poweroff_restart_client)
		return NOTIFY_DONE;
	dev_emerg(&poweroff_restart_client->dev, "restart via EC (early)\n");
	res = i2c_transfer(poweroff_restart_client->adapter, &msg, 1);
	if (res < 0)
		dev_warn(&poweroff_restart_client->dev,
			 "restart request failed: %d\n", res);
	msleep(3000);
	dev_emerg(&poweroff_restart_client->dev,
		  "still running after the EC restart request\n");
	return NOTIFY_DONE;
}

static struct notifier_block ntxec_reboot_nb = {
	.notifier_call = ntxec_reboot_notify,
	.priority = INT_MAX,	/* before every other reboot notifier */
};

static struct notifier_block ntxec_restart_handler = {
	.notifier_call = ntxec_restart,
	/*
	 * Before the i.MX watchdog (128): its internal-only reset leaves the
	 * Tolino Shine hanging without reaching U-Boot.
	 */
	.priority = 192,
};

static int regmap_ignore_write(void *context,
			       unsigned int reg, unsigned int val)

{
	struct regmap *regmap = context;

	regmap_write(regmap, reg, val);

	return 0;
}

static int regmap_wrap_read(void *context, unsigned int reg,
			    unsigned int *val)
{
	struct regmap *regmap = context;

	return regmap_read(regmap, reg, val);
}

/*
 * Some firmware versions do not ack written data, add a wrapper. It
 * is used to stack another regmap on top.
 */
static const struct regmap_config regmap_config_noack = {
	.name = "ntxec_noack",
	.reg_bits = 8,
	.val_bits = 16,
	.cache_type = REGCACHE_NONE,
	.reg_write = regmap_ignore_write,
	.reg_read = regmap_wrap_read
};

static const struct regmap_config regmap_config = {
	.name = "ntxec",
	.reg_bits = 8,
	.val_bits = 16,
	.cache_type = REGCACHE_NONE,
	.val_format_endian = REGMAP_ENDIAN_BIG,
};

static const struct mfd_cell ntxec_subdev[] = {
	{ .name = "ntxec-rtc" },
	{ .name = "ntxec-pwm" },
};

static const struct mfd_cell ntxec_subdev_pwm[] = {
	{ .name = "ntxec-pwm" },
};

static const struct mfd_cell ntxec_subdev_shine[] = {
	{ .name = "ntxec-rtc" },
	{ .name = "ntxec-battery" },
	{ .name = "ntxec-pwm" },
};

static int ntxec_probe(struct i2c_client *client)
{
	struct ntxec *ec;
	unsigned int version;
	int res;
	const struct mfd_cell *subdevs = NULL;
	size_t n_subdevs = 0;

	ec = devm_kmalloc(&client->dev, sizeof(*ec), GFP_KERNEL);
	if (!ec)
		return -ENOMEM;

	ec->dev = &client->dev;

	ec->regmap = devm_regmap_init_i2c(client, &regmap_config);
	if (IS_ERR(ec->regmap)) {
		dev_err(ec->dev, "Failed to set up regmap for device\n");
		return PTR_ERR(ec->regmap);
	}

	/* Determine the firmware version */
	res = regmap_read(ec->regmap, NTXEC_REG_VERSION, &version);
	if (res < 0) {
		dev_err(ec->dev, "Failed to read firmware version number\n");
		return res;
	}

	/* Bail out if we encounter an unknown firmware version */
	switch (version) {
	case NTXEC_VERSION_KOBO_AURA:
	case NTXEC_VERSION_TOLINO_VISION:
		subdevs = ntxec_subdev;
		n_subdevs = ARRAY_SIZE(ntxec_subdev);
		break;
	case NTXEC_VERSION_TOLINO_SHINE2:
		subdevs = ntxec_subdev_pwm;
		n_subdevs = ARRAY_SIZE(ntxec_subdev_pwm);
		/* Another regmap stacked on top of the other */
		ec->regmap = devm_regmap_init(ec->dev, NULL,
					      ec->regmap,
					      &regmap_config_noack);
		if (IS_ERR(ec->regmap))
			return PTR_ERR(ec->regmap);
		break;
	case NTXEC_VERSION_TOLINO_SHINE:
		/*
		 * Firmware c851: core power handling and battery support are
		 * verified. Enable RTC for compatibility testing.
		 * PWM compatibility remains unverified.
		 */
		subdevs = ntxec_subdev_shine;
		n_subdevs = ARRAY_SIZE(ntxec_subdev_shine);

		/*
		 * The bootloader may leave the frontlight enabled. Force the
		 * c851 PWM output off before child devices and consumers probe.
		 */
		res = regmap_write(ec->regmap,
				   NTXEC_REG_FRONTLIGHT_ENABLE,
				   ntxec_reg8(0));
		if (res < 0)
			return dev_err_probe(ec->dev, res,
					     "failed to disable frontlight\n");
		break;

	default:
		dev_err(ec->dev,
			"Netronix embedded controller version %04x is not supported.\n",
			version);
		return -ENODEV;
	}

	dev_info(ec->dev,
		 "Netronix embedded controller version %04x detected.\n", version);

	if (of_device_is_system_power_controller(ec->dev->of_node)) {
		/*
		 * Set the 'powerkeep' bit. This is necessary on some boards
		 * in order to keep the system running.
		 */
		res = regmap_write(ec->regmap, NTXEC_REG_POWERKEEP,
				   NTXEC_POWERKEEP_VALUE);
		if (res < 0)
			return res;

		if (poweroff_restart_client)
			/*
			 * Another instance of the driver already took
			 * poweroff/restart duties.
			 */
			dev_err(ec->dev, "poweroff_restart_client already assigned\n");
		else
			poweroff_restart_client = client;

		if (pm_power_off)
			/* Another driver already registered a poweroff handler. */
			dev_err(ec->dev, "pm_power_off already assigned\n");
		else
			pm_power_off = ntxec_poweroff;

		res = devm_register_reboot_notifier(ec->dev, &ntxec_reboot_nb);
		if (res)
			dev_warn(ec->dev, "no reboot notifier: %d\n", res);

		res = register_restart_handler(&ntxec_restart_handler);
		if (res)
			dev_err(ec->dev,
				"Failed to register restart handler: %d\n", res);
	}

	i2c_set_clientdata(client, ec);

	if (!n_subdevs)
		return 0;

	res = devm_mfd_add_devices(ec->dev, PLATFORM_DEVID_NONE,
				   subdevs, n_subdevs, NULL, 0, NULL);
	if (res)
		dev_err(ec->dev, "Failed to add subdevices: %d\n", res);

	return res;
}

static void ntxec_remove(struct i2c_client *client)
{
	if (client == poweroff_restart_client) {
		poweroff_restart_client = NULL;
		pm_power_off = NULL;
		unregister_restart_handler(&ntxec_restart_handler);
	}
}

static const struct of_device_id of_ntxec_match_table[] = {
	{ .compatible = "netronix,ntxec", },
	{}
};
MODULE_DEVICE_TABLE(of, of_ntxec_match_table);

static struct i2c_driver ntxec_driver = {
	.driver = {
		.name = "ntxec",
		.of_match_table = of_ntxec_match_table,
	},
	.probe = ntxec_probe,
	.remove = ntxec_remove,
};
module_i2c_driver(ntxec_driver);

MODULE_AUTHOR("Jonathan Neuschäfer <j.neuschaefer@gmx.net>");
MODULE_DESCRIPTION("Core driver for Netronix EC");
MODULE_LICENSE("GPL");
