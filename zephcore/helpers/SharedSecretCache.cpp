#include "SharedSecretCache.h"

#include <string.h>

/* Beside the contacts table: in PSRAM on a WiFi companion that has it. */
#if defined(CONFIG_ZEPHCORE_COMPANION_WIFI) && defined(CONFIG_ESP_SPIRAM)
#define SECRET_CACHE_SECTION __attribute__((section(".ext_ram.bss.secret_cache")))
#else
#define SECRET_CACHE_SECTION
#endif

namespace {

struct Entry {
	uint8_t pub_key[PUB_KEY_SIZE];
	uint8_t secret[PUB_KEY_SIZE];
	uint32_t used;  /* 0 = empty */
};

Entry entries[CONFIG_ZEPHCORE_SECRET_CACHE_SIZE] SECRET_CACHE_SECTION;
uint8_t owner_pub_key[PUB_KEY_SIZE] SECRET_CACHE_SECTION;
uint32_t clock;
#ifndef __ZEPHYR__
uint32_t computations;
#endif

}  // namespace

const uint8_t *sharedSecretFor(const mesh::LocalIdentity &self_id, const uint8_t *peer_pub_key)
{
	if (memcmp(owner_pub_key, self_id.pub_key, PUB_KEY_SIZE) != 0) {
		memset(entries, 0, sizeof(entries));
		memcpy(owner_pub_key, self_id.pub_key, PUB_KEY_SIZE);
	}

	Entry *victim = &entries[0];
	for (Entry &e : entries) {
		if (e.used != 0 && memcmp(e.pub_key, peer_pub_key, PUB_KEY_SIZE) == 0) {
			e.used = ++clock;
			return e.secret;
		}
		if (e.used < victim->used) {
			victim = &e;
		}
	}

	self_id.calcSharedSecret(victim->secret, peer_pub_key);
#ifndef __ZEPHYR__
	computations++;
#endif
	memcpy(victim->pub_key, peer_pub_key, PUB_KEY_SIZE);
	victim->used = ++clock;
	return victim->secret;
}

#ifndef __ZEPHYR__
uint32_t sharedSecretComputations()
{
	return computations;
}
#endif
