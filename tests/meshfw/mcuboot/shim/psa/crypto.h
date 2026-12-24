#pragma once
#include <stddef.h>
#include <stdint.h>
#include <zota.h>
/* As much of PSA as the adapter uses, on the small SHA-256 of the core */
typedef int psa_status_t;
typedef zota_sha256_ctx psa_hash_operation_t;
#define PSA_HASH_OPERATION_INIT {0}
#define PSA_SUCCESS 0
#define PSA_ERROR_STORAGE_FAILURE (-146)
#define PSA_ALG_SHA_256 0
static inline int psa_hash_setup(psa_hash_operation_t *o, int a) { (void)a; zota_sha256_init(o); return 0; }
static inline int psa_hash_update(psa_hash_operation_t *o, const uint8_t *b, size_t n) { zota_sha256_update(o, b, n); return 0; }
static inline int psa_hash_finish(psa_hash_operation_t *o, uint8_t *h, size_t z, size_t *n) { (void)z; zota_sha256_final(o, h); *n = 32; return 0; }
static inline int psa_hash_abort(psa_hash_operation_t *o) { (void)o; return 0; }
static inline int psa_hash_compute(int a, const uint8_t *b, size_t n, uint8_t *h, size_t z, size_t *hn)
{
	psa_hash_operation_t o;

	psa_hash_setup(&o, a);
	psa_hash_update(&o, b, n);
	return psa_hash_finish(&o, h, z, hn);
}
