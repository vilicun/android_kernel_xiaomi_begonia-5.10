// SPDX-License-Identifier: GPL-2.0
/*
 * Copyright (C) 2019 MediaTek Inc.
 */

#include <linux/module.h>
#include <linux/platform_device.h>
#include <linux/hw_random.h>
#include <linux/of.h>
#include <linux/arm-smccc.h>
#include <mt-plat/mtk_secure_api.h>

#define MT67XX_RNG_MAGIC	0x74726e67

static int mt67xx_rng_read(struct hwrng *rng, void *buf, size_t max, bool wait)
{
	struct arm_smccc_res res;
	u32 words[4];
	size_t n;

	if (!max)
		return 0;

	arm_smccc_smc(MTK_SIP_KERNEL_GET_RND, MT67XX_RNG_MAGIC,
		      0, 0, 0, 0, 0, 0, &res);
	words[0] = res.a0;
	words[1] = res.a1;
	words[2] = res.a2;
	words[3] = res.a3;

	/* Never supply an unsupported-call response or an empty block. */
	if (IS_ERR_VALUE(res.a0) || words[0] == U32_MAX ||
	    !(words[0] | words[1] | words[2] | words[3]))
		return -EIO;

	n = min(max, sizeof(words));
	memcpy(buf, words, n);
	memzero_explicit(words, sizeof(words));
	return n;
}

static int mt67xx_rng_probe(struct platform_device *pdev)
{
	struct hwrng *rng;

	rng = devm_kzalloc(&pdev->dev, sizeof(*rng), GFP_KERNEL);
	if (!rng)
		return -ENOMEM;

	rng->name = KBUILD_MODNAME;
	rng->read = mt67xx_rng_read;
	rng->quality = 900;

	return devm_hwrng_register(&pdev->dev, rng);
}

static const struct of_device_id mt67xx_rng_match[] = {
	{ .compatible = "mediatek,mt67xx-rng", },
	{}
};
MODULE_DEVICE_TABLE(of, mt67xx_rng_match);

static struct platform_driver mt67xx_rng_driver = {
	.probe = mt67xx_rng_probe,
	.driver = {
		.name = KBUILD_MODNAME,
		.of_match_table = mt67xx_rng_match,
	},
};

module_platform_driver(mt67xx_rng_driver);

MODULE_DESCRIPTION("Mediatek MT67XX Random Number Generator Driver");
MODULE_AUTHOR("Neal Liu <neal.liu@mediatek.com>");
MODULE_LICENSE("GPL");
