// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * Copyright (c) 2026 Red Hat.
 *
 * Cryptographic API.
 *
 * RHEL10 s390 shash compatibility shim for SHA-3 224 and SHA-3 256,
 * delegating to the CPACF-accelerated lib/crypto/sha3 implementation.
 */

#include <crypto/internal/hash.h>
#include <crypto/sha3.h>
#include <linux/cpufeature.h>
#include <linux/module.h>
#include <asm/cpacf.h>

static int s390_sha3_224_init(struct shash_desc *desc)
{
	sha3_224_init(shash_desc_ctx(desc));
	return 0;
}

static int s390_sha3_256_init(struct shash_desc *desc)
{
	sha3_256_init(shash_desc_ctx(desc));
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

static int s390_sha3_224_digest(struct shash_desc *desc,
				const u8 *data, unsigned int len, u8 *out)
{
	sha3_224(data, len, out);
	return 0;
}

static int s390_sha3_256_digest(struct shash_desc *desc,
				const u8 *data, unsigned int len, u8 *out)
{
	sha3_256(data, len, out);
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

static struct shash_alg sha3_256_algs[] = {
	{
		.digestsize	= SHA3_224_DIGEST_SIZE,
		.init		= s390_sha3_224_init,
		.update		= s390_sha3_update,
		.final		= s390_sha3_final,
		.digest		= s390_sha3_224_digest,
		.export		= s390_sha3_export,
		.import		= s390_sha3_import,
		.descsize	= sizeof(struct sha3_ctx),
		.statesize	= sizeof(struct sha3_ctx),
		.base		= {
			.cra_name	 = "sha3-224",
			.cra_driver_name = "sha3-224-s390",
			.cra_priority	 = 300,
			.cra_blocksize	 = SHA3_224_BLOCK_SIZE,
			.cra_module	 = THIS_MODULE,
		},
	},
	{
		.digestsize	= SHA3_256_DIGEST_SIZE,
		.init		= s390_sha3_256_init,
		.update		= s390_sha3_update,
		.final		= s390_sha3_final,
		.digest		= s390_sha3_256_digest,
		.export		= s390_sha3_export,
		.import		= s390_sha3_import,
		.descsize	= sizeof(struct sha3_ctx),
		.statesize	= sizeof(struct sha3_ctx),
		.base		= {
			.cra_name	 = "sha3-256",
			.cra_driver_name = "sha3-256-s390",
			.cra_priority	 = 300,
			.cra_blocksize	 = SHA3_256_BLOCK_SIZE,
			.cra_module	 = THIS_MODULE,
		},
	},
};

static int __init sha3_256_s390_init(void)
{
	if (!cpacf_query_func(CPACF_KIMD, CPACF_KIMD_SHA3_256))
		return -ENODEV;

	return crypto_register_shashes(sha3_256_algs,
				       ARRAY_SIZE(sha3_256_algs));
}

static void __exit sha3_256_s390_fini(void)
{
	crypto_unregister_shashes(sha3_256_algs,
				  ARRAY_SIZE(sha3_256_algs));
}

module_cpu_feature_match(S390_CPU_FEATURE_MSA, sha3_256_s390_init);
module_exit(sha3_256_s390_fini);

MODULE_ALIAS_CRYPTO("sha3-224");
MODULE_ALIAS_CRYPTO("sha3-256");
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("SHA3-224 and SHA3-256 Secure Hash Algorithm (s390 shim)");
