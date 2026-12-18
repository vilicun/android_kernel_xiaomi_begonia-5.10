// SPDX-License-Identifier: GPL-2.0
/*
 * Stub provider for the "mediatek,extcon-usb" node of the MT6785 device tree.
 *
 * The MTU3 controller asks for this extcon device and defers its probe until it
 * exists. Real cable and role detection comes from the charger and USB-C
 * drivers, which are not ported yet. Until then the cable is reported as a
 * connected USB device cable, which is enough to get adb over USB. The state can
 * be changed at run time:
 *   echo 0 > /sys/module/extcon_mtk_usb_stub/parameters/usb_device   (cable out)
 *   echo 1 > /sys/module/extcon_mtk_usb_stub/parameters/usb_host     (host mode)
 */
#include <linux/extcon-provider.h>
#include <linux/init.h>
#include <linux/module.h>
#include <linux/moduleparam.h>
#include <linux/of.h>
#include <linux/platform_device.h>

static const unsigned int cables[] = {
	EXTCON_USB,
	EXTCON_USB_HOST,
	EXTCON_NONE,
};

static struct extcon_dev *edev;
static bool ready;
static bool usb_device = true;
static bool usb_host;

static int apply(void)
{
	int ret;

	if (!ready)
		return 0;
	ret = extcon_set_state_sync(edev, EXTCON_USB_HOST, usb_host);
	if (ret)
		return ret;
	return extcon_set_state_sync(edev, EXTCON_USB, usb_device && !usb_host);
}

static int set_usb_device(const char *val, const struct kernel_param *kp)
{
	int ret = param_set_bool(val, kp);

	return ret ? ret : apply();
}

static int set_usb_host(const char *val, const struct kernel_param *kp)
{
	int ret = param_set_bool(val, kp);

	return ret ? ret : apply();
}

static const struct kernel_param_ops dev_ops = { .set = set_usb_device, .get = param_get_bool };
static const struct kernel_param_ops host_ops = { .set = set_usb_host, .get = param_get_bool };
module_param_cb(usb_device, &dev_ops, &usb_device, 0644);
module_param_cb(usb_host, &host_ops, &usb_host, 0644);

static int mtk_usb_stub_probe(struct platform_device *pdev)
{
	int ret;

	edev = devm_extcon_dev_allocate(&pdev->dev, cables);
	if (IS_ERR(edev))
		return PTR_ERR(edev);
	ret = devm_extcon_dev_register(&pdev->dev, edev);
	if (ret)
		return ret;
	ready = true;
	dev_info(&pdev->dev, "stub extcon: reporting a connected USB device cable\n");
	return apply();
}

static const struct of_device_id mtk_usb_stub_of_match[] = {
	{ .compatible = "mediatek,extcon-usb" },
	{ }
};
MODULE_DEVICE_TABLE(of, mtk_usb_stub_of_match);

static struct platform_driver mtk_usb_stub_driver = {
	.probe = mtk_usb_stub_probe,
	.driver = {
		.name = "extcon-mtk-usb-stub",
		.of_match_table = mtk_usb_stub_of_match,
	},
};
module_platform_driver(mtk_usb_stub_driver);

MODULE_DESCRIPTION("MT6785 USB extcon stub");
MODULE_LICENSE("GPL");
