// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * Copyright (c) 2026 Red Hat.
 *
 * Cryptographic API.
 *
 * RHEL10 s390 shash compatibility shim for SHA-3 384 and SHA-3 512,
 * delegating to the CPACF-accelerated lib/crypto/sha3 implementation.
 */

#include <crypto/internal/hash.h>
#include <crypto/sha3.h>
#include <linux/cpufeature.h>
#include <linux/module.h>
#include <asm/cpacf.h>

static int s390_sha3_384_init(struct shash_desc *desc)
{
	sha3_384_init(shash_desc_ctx(desc));
	return 0;
}

static int s390_sha3_512_init(struct shash_desc *desc)
{
	sha3_512_init(shash_desc_ctx(desc));
	return 0;
}

static int s390_sha3_update(struct shash_desc *desc, const u8 *data,
			    unsigned int len)
{
	sha3_update(shash_desc_ctx(desc), data, len);
	return 0;
}

static int s390_sha3_final(struct shash_desc *desc, u8 *out)
{
	sha3_final(shash_desc_ctx(desc), out);
	return 0;
}

static int s390_sha3_384_digest(struct shash_desc *desc,
				const u8 *data, unsigned int len, u8 *out)
{
	sha3_384(data, len, out);
	return 0;
}

static int s390_sha3_512_digest(struct shash_desc *desc,
				const u8 *data, unsigned int len, u8 *out)
{
	sha3_512(data, len, out);
	return 0;
}

static int s390_sha3_export(struct shash_desc *desc, void *out)
{
	memcpy(out, shash_desc_ctx(desc), sizeof(struct sha3_ctx));
	return 0;
}

static int s390_sha3_import(struct shash_desc *desc, const void *in)
{
	memcpy(shash_desc_ctx(desc), in, sizeof(struct sha3_ctx));
	return 0;
}

static struct shash_alg sha3_512_algs[] = {
	{
		.digestsize	= SHA3_384_DIGEST_SIZE,
		.init		= s390_sha3_384_init,
		.update		= s390_sha3_update,
		.final		= s390_sha3_final,
		.digest		= s390_sha3_384_digest,
		.export		= s390_sha3_export,
		.import		= s390_sha3_import,
		.descsize	= sizeof(struct sha3_ctx),
		.statesize	= sizeof(struct sha3_ctx),
		.base		= {
			.cra_name	 = "sha3-384",
			.cra_driver_name = "sha3-384-s390",
			.cra_priority	 = 300,
			.cra_blocksize	 = SHA3_384_BLOCK_SIZE,
			.cra_module	 = THIS_MODULE,
		},
	},
	{
		.digestsize	= SHA3_512_DIGEST_SIZE,
		.init		= s390_sha3_512_init,
		.update		= s390_sha3_update,
		.final		= s390_sha3_final,
		.digest		= s390_sha3_512_digest,
		.export		= s390_sha3_export,
		.import		= s390_sha3_import,
		.descsize	= sizeof(struct sha3_ctx),
		.statesize	= sizeof(struct sha3_ctx),
		.base		= {
			.cra_name	 = "sha3-512",
			.cra_driver_name = "sha3-512-s390",
			.cra_priority	 = 300,
			.cra_blocksize	 = SHA3_512_BLOCK_SIZE,
			.cra_module	 = THIS_MODULE,
		},
	},
};

static int __init sha3_512_s390_init(void)
{
	if (!cpacf_query_func(CPACF_KIMD, CPACF_KIMD_SHA3_512))
		return -ENODEV;

	return crypto_register_shashes(sha3_512_algs,
				       ARRAY_SIZE(sha3_512_algs));
}

static void __exit sha3_512_s390_fini(void)
{
	crypto_unregister_shashes(sha3_512_algs,
				  ARRAY_SIZE(sha3_512_algs));
}

module_cpu_feature_match(S390_CPU_FEATURE_MSA, sha3_512_s390_init);
module_exit(sha3_512_s390_fini);

MODULE_ALIAS_CRYPTO("sha3-384");
MODULE_ALIAS_CRYPTO("sha3-512");
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("SHA3-384 and SHA3-512 Secure Hash Algorithm (s390 shim)");
