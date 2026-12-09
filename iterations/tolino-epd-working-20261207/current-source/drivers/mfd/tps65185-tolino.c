// SPDX-License-Identifier: GPL-2.0-only
/*
 * Tolino TPS65185 E Ink PMIC backend.
 *
 * Owns the panel power GPIOs (master-power, wakeup, pwrup, pwrgood, vcom,
 * interrupt) and exposes two regulators to the EPDC fb driver via DT
 * supplies:
 *
 *   - DISPLAY: master_power -> wakeup -> pwrup GPIO sequence with PWRGOOD
 *     monitoring (sequence proven in milestones 5/7).
 *   - VCOM: programs the PMIC VCOM registers (0x03/0x04) with the retained
 *     power-on defaults observed on the live device (0xf8/0x00).
 *
 * The i2c probe itself performs no power change: it reads REVID and the
 * VCOM registers for the log and leaves all outputs in the safe off state.
 */

#include <linux/delay.h>
#include <linux/err.h>
#include <linux/gpio/consumer.h>
#include <linux/i2c.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/of_platform.h>
#include <linux/platform_device.h>
#include <linux/regulator/driver.h>
#include <linux/regulator/machine.h>
#include <linux/regulator/of_regulator.h>

#define TPS65185_REG_VCOM_A	0x03
#define TPS65185_REG_VCOM_B	0x04
#define TPS65185_REG_INT1	0x07
#define TPS65185_REG_INT2	0x08
#define TPS65185_REG_REVID	0x10

/* retained power-on defaults observed on the live PMIC (m4 snapshot) */
#define TPS65185_VCOM_A_DEFAULT	0xf8
#define TPS65185_VCOM_B_DEFAULT	0x00

#define PWRGOOD_ASSERT_TIMEOUT_MS	500
#define PWRGOOD_DEASSERT_TIMEOUT_MS	1000
#define POLL_INTERVAL_MS		5

struct tps65185_tolino {
	struct i2c_client *client;
	struct gpio_desc *master_power;
	struct gpio_desc *wakeup;
	struct gpio_desc *pwrup;
	struct gpio_desc *vcom;
	struct gpio_desc *pwrgood;
	struct gpio_desc *interrupt;
	bool vcom_enabled;
};

static void tps65185_tolino_safe_off(struct tps65185_tolino *priv)
{
	gpiod_set_value_cansleep(priv->vcom, 0);
	gpiod_set_value_cansleep(priv->pwrup, 0);
}

static int wait_gpio_value(struct gpio_desc *gpio, int wanted,
			   unsigned int timeout_ms)
{
	unsigned int elapsed = 0;
	int value;

	while (elapsed <= timeout_ms) {
		value = gpiod_get_value_cansleep(gpio);
		if (value < 0)
			return value;
		if (value == wanted)
			return elapsed;
		msleep(POLL_INTERVAL_MS);
		elapsed += POLL_INTERVAL_MS;
	}

	return -ETIMEDOUT;
}

/* ---------------- DISPLAY regulator ---------------- */

static int tps_display_enable(struct regulator_dev *rdev)
{
	struct tps65185_tolino *priv = rdev_get_drvdata(rdev);
	struct device *dev = rdev_get_dev(rdev);
	int assert_ms;

	gpiod_set_value_cansleep(priv->master_power, 1);
	usleep_range(5000, 7000);
	gpiod_set_value_cansleep(priv->wakeup, 1);
	usleep_range(5000, 7000);
	gpiod_set_value_cansleep(priv->pwrup, 1);

	assert_ms = wait_gpio_value(priv->pwrgood, 1, PWRGOOD_ASSERT_TIMEOUT_MS);
	if (assert_ms < 0) {
		dev_err(dev, "DISPLAY enable: PWRGOOD did not assert, rolling back\n");
		gpiod_set_value_cansleep(priv->pwrup, 0);
		wait_gpio_value(priv->pwrgood, 0, PWRGOOD_DEASSERT_TIMEOUT_MS);
		gpiod_set_value_cansleep(priv->wakeup, 0);
		gpiod_set_value_cansleep(priv->master_power, 0);
		return -EIO;
	}

	dev_dbg(dev, "DISPLAY enable: PWRGOOD asserted after %d ms\n", assert_ms);
	return 0;
}

static int tps_display_disable(struct regulator_dev *rdev)
{
	struct tps65185_tolino *priv = rdev_get_drvdata(rdev);
	struct device *dev = rdev_get_dev(rdev);
	int deassert_ms;

	gpiod_set_value_cansleep(priv->pwrup, 0);
	deassert_ms = wait_gpio_value(priv->pwrgood, 0, PWRGOOD_DEASSERT_TIMEOUT_MS);
	if (deassert_ms < 0)
		dev_warn(dev, "DISPLAY disable: PWRGOOD stayed high\n");
	else
		dev_dbg(dev, "DISPLAY disable: PWRGOOD deasserted after %d ms (PMIC stays awake)\n", deassert_ms);
	return 0;
}

static int tps_display_is_enabled(struct regulator_dev *rdev)
{
	struct tps65185_tolino *priv = rdev_get_drvdata(rdev);

	return gpiod_get_value_cansleep(priv->pwrgood);
}

static const struct regulator_ops tps_display_ops = {
	.enable = tps_display_enable,
	.disable = tps_display_disable,
	.is_enabled = tps_display_is_enabled,
};

static const struct regulator_desc tps_display_desc = {
	.name = "DISPLAY",
	.ops = &tps_display_ops,
	.type = REGULATOR_VOLTAGE,
	.owner = THIS_MODULE,
};

/* ---------------- VCOM regulator ---------------- */

static int tps_vcom_enable(struct regulator_dev *rdev)
{
	struct tps65185_tolino *priv = rdev_get_drvdata(rdev);
	struct device *dev = rdev_get_dev(rdev);
	int a, b, ret;

	/* Program the retained power-on defaults (panel-calibrated). */
	ret = i2c_smbus_write_byte_data(priv->client, TPS65185_REG_VCOM_A,
				       TPS65185_VCOM_A_DEFAULT);
	if (ret < 0)
		return ret;
	ret = i2c_smbus_write_byte_data(priv->client, TPS65185_REG_VCOM_B,
				       TPS65185_VCOM_B_DEFAULT);
	if (ret < 0)
		return ret;

	a = i2c_smbus_read_byte_data(priv->client, TPS65185_REG_VCOM_A);
	b = i2c_smbus_read_byte_data(priv->client, TPS65185_REG_VCOM_B);
	/*
	 * Drive the panel common electrode: without VCOM_CTRL high the
	 * TPS65185 leaves VCOM undriven, blacks stay gray and every update
	 * disturbs the pixels outside its region. The EPDC enables VCOM
	 * after DISPLAY (rails up, PWRGOOD) and disables it first.
	 */
	gpiod_set_value_cansleep(priv->vcom, 1);
	usleep_range(1000, 2000);
	dev_dbg(dev, "VCOM enable: reg 0x03=0x%02x 0x04=0x%02x\n", a, b);

	priv->vcom_enabled = true;
	return 0;
}

static int tps_vcom_disable(struct regulator_dev *rdev)
{
	struct tps65185_tolino *priv = rdev_get_drvdata(rdev);

	/* VCOM off before the HV rails go down; registers keep their value */
	gpiod_set_value_cansleep(priv->vcom, 0);
	priv->vcom_enabled = false;
	return 0;
}

static int tps_vcom_is_enabled(struct regulator_dev *rdev)
{
	struct tps65185_tolino *priv = rdev_get_drvdata(rdev);

	return priv->vcom_enabled;
}

static const struct regulator_ops tps_vcom_ops = {
	.enable = tps_vcom_enable,
	.disable = tps_vcom_disable,
	.is_enabled = tps_vcom_is_enabled,
};

static const struct regulator_desc tps_vcom_desc = {
	.name = "VCOM",
	.ops = &tps_vcom_ops,
	.type = REGULATOR_VOLTAGE,
	.owner = THIS_MODULE,
};

/* ---------------- regulator child platform drivers ---------------- */

static int tps65185_reg_probe(struct platform_device *pdev)
{
	struct i2c_client *client = to_i2c_client(pdev->dev.parent);
	struct tps65185_tolino *priv = i2c_get_clientdata(client);
	const struct regulator_desc *desc = of_device_get_match_data(&pdev->dev);
	struct regulator_init_data *init_data;
	struct regulator_config config = {
		.dev = &pdev->dev,
		.of_node = pdev->dev.of_node,
		.driver_data = priv,
	};
	struct regulator_dev *rdev;

	if (!priv)
		return -EPROBE_DEFER;

	/*
	 * The DT child node names (display-regulator/vcom-regulator) do not
	 * match desc->name, so the OF core finds no regulator constraints and
	 * valid_ops_mask stays 0 -> regulator_enable() fails with -EPERM
	 * before our enable op is ever called. Provide explicit constraints.
	 */
	init_data = devm_kzalloc(&pdev->dev, sizeof(*init_data), GFP_KERNEL);
	if (!init_data)
		return -ENOMEM;
	init_data->constraints.valid_ops_mask = REGULATOR_CHANGE_STATUS;
	config.init_data = init_data;

	rdev = devm_regulator_register(&pdev->dev, desc, &config);
	if (IS_ERR(rdev))
		return dev_err_probe(&pdev->dev, PTR_ERR(rdev),
				     "failed to register regulator %s\n", desc->name);

	dev_info(&pdev->dev, "registered regulator %s\n", desc->name);
	return 0;
}

static const struct of_device_id tps65185_display_of_match[] = {
	{ .compatible = "tolino,tps65185-display", .data = &tps_display_desc },
	{ }
};
MODULE_DEVICE_TABLE(of, tps65185_display_of_match);

static const struct of_device_id tps65185_vcom_of_match[] = {
	{ .compatible = "tolino,tps65185-vcom", .data = &tps_vcom_desc },
	{ }
};
MODULE_DEVICE_TABLE(of, tps65185_vcom_of_match);

static struct platform_driver tps65185_display_driver = {
	.driver = {
		.name = "tps65185-display",
		.of_match_table = tps65185_display_of_match,
	},
	.probe = tps65185_reg_probe,
};

static struct platform_driver tps65185_vcom_driver = {
	.driver = {
		.name = "tps65185-vcom",
		.of_match_table = tps65185_vcom_of_match,
	},
	.probe = tps65185_reg_probe,
};

/* ---------------- i2c parent driver ---------------- */

static int tps65185_tolino_probe(struct i2c_client *client)
{
	struct device *dev = &client->dev;
	struct tps65185_tolino *priv;
	int revid, vcom_a, vcom_b;

	priv = devm_kzalloc(dev, sizeof(*priv), GFP_KERNEL);
	if (!priv)
		return -ENOMEM;
	priv->client = client;

	priv->master_power = devm_gpiod_get(dev, "master-power", GPIOD_OUT_LOW);
	if (IS_ERR(priv->master_power))
		return dev_err_probe(dev, PTR_ERR(priv->master_power), "master-power GPIO\n");
	priv->wakeup = devm_gpiod_get(dev, "wakeup", GPIOD_OUT_LOW);
	if (IS_ERR(priv->wakeup))
		return dev_err_probe(dev, PTR_ERR(priv->wakeup), "wakeup GPIO\n");
	priv->pwrup = devm_gpiod_get(dev, "pwrup", GPIOD_OUT_LOW);
	if (IS_ERR(priv->pwrup))
		return dev_err_probe(dev, PTR_ERR(priv->pwrup), "pwrup GPIO\n");
	priv->vcom = devm_gpiod_get(dev, "vcom", GPIOD_OUT_LOW);
	if (IS_ERR(priv->vcom))
		return dev_err_probe(dev, PTR_ERR(priv->vcom), "vcom GPIO\n");
	priv->pwrgood = devm_gpiod_get(dev, "pwrgood", GPIOD_IN);
	if (IS_ERR(priv->pwrgood))
		return dev_err_probe(dev, PTR_ERR(priv->pwrgood), "pwrgood GPIO\n");
	priv->interrupt = devm_gpiod_get(dev, "interrupt", GPIOD_IN);
	if (IS_ERR(priv->interrupt))
		return dev_err_probe(dev, PTR_ERR(priv->interrupt), "interrupt GPIO\n");

	i2c_set_clientdata(client, priv);

	/* safe off: HV rails disabled */
	tps65185_tolino_safe_off(priv);

	/*
	 * The PMIC only answers on I2C when awake: raise master_power and
	 * wakeup (same levels the milestone probes left behind). PWRUP stays
	 * low, so no high-voltage rail is enabled.
	 */
	gpiod_set_value_cansleep(priv->master_power, 1);
	usleep_range(5000, 7000);
	gpiod_set_value_cansleep(priv->wakeup, 1);
	usleep_range(5000, 7000);

	if (!i2c_check_functionality(client->adapter, I2C_FUNC_SMBUS_BYTE_DATA))
		return -EOPNOTSUPP;

	revid = i2c_smbus_read_byte_data(client, TPS65185_REG_REVID);
	vcom_a = i2c_smbus_read_byte_data(client, TPS65185_REG_VCOM_A);
	vcom_b = i2c_smbus_read_byte_data(client, TPS65185_REG_VCOM_B);
	if (revid != 0x65) {
		dev_err(dev, "preflight failed: REVID=%02x\n", revid);
		return -EIO;
	}
	dev_info(dev, "TPS65185 awake: REVID=%02x VCOM regs 0x03=0x%02x 0x04=0x%02x PWRGOOD=%d (HV off)\n",
		 revid, vcom_a, vcom_b, gpiod_get_value_cansleep(priv->pwrgood));

	/* instantiate the DISPLAY/VCOM regulator child devices */
	return devm_of_platform_populate(dev);
}

static void tps65185_tolino_remove(struct i2c_client *client)
{
	struct tps65185_tolino *priv = i2c_get_clientdata(client);

	tps65185_tolino_safe_off(priv);
	gpiod_set_value_cansleep(priv->wakeup, 0);
	usleep_range(1000, 2000);
	gpiod_set_value_cansleep(priv->master_power, 0);
}

static void tps65185_tolino_shutdown(struct i2c_client *client)
{
	tps65185_tolino_remove(client);
}

static const struct i2c_device_id tps65185_tolino_id[] = {
	{ "tps65185-tolino" },
	{ }
};
MODULE_DEVICE_TABLE(i2c, tps65185_tolino_id);

static const struct of_device_id tps65185_tolino_of_match[] = {
	{ .compatible = "tolino,tps65185-staging" },
	{ }
};
MODULE_DEVICE_TABLE(of, tps65185_tolino_of_match);

static struct i2c_driver tps65185_tolino_driver = {
	.driver = {
		.name = "tps65185-tolino",
		.of_match_table = tps65185_tolino_of_match,
	},
	.probe = tps65185_tolino_probe,
	.remove = tps65185_tolino_remove,
	.shutdown = tps65185_tolino_shutdown,
	.id_table = tps65185_tolino_id,
};

static int __init tps65185_tolino_init(void)
{
	int ret;

	ret = i2c_add_driver(&tps65185_tolino_driver);
	if (ret)
		return ret;
	ret = platform_driver_register(&tps65185_display_driver);
	if (ret)
		goto err_display;
	ret = platform_driver_register(&tps65185_vcom_driver);
	if (ret)
		goto err_vcom;
	return 0;
err_vcom:
	platform_driver_unregister(&tps65185_display_driver);
err_display:
	i2c_del_driver(&tps65185_tolino_driver);
	return ret;
}
module_init(tps65185_tolino_init);

static void __exit tps65185_tolino_exit(void)
{
	platform_driver_unregister(&tps65185_vcom_driver);
	platform_driver_unregister(&tps65185_display_driver);
	i2c_del_driver(&tps65185_tolino_driver);
}
module_exit(tps65185_tolino_exit);

MODULE_AUTHOR("Tolino Linux port contributors");
MODULE_DESCRIPTION("TPS65185 E Ink PMIC backend (DISPLAY/VCOM regulators)");
MODULE_LICENSE("GPL");
