#include "test.h"
#include "SettingsStore.h"
#include "ZephyrFsFormat.h"

#include <zephyr/settings/settings.h>

#include <cerrno>

namespace {

/* What the region holds decides whether the backend starts, as nvs_mount() does. */
enum class Region { Ours, Foreign, Dead };
Region region;
int inits, erases;

}  // namespace

extern "C" int settings_subsys_init(void)
{
	inits++;
	return region == Region::Ours ? 0 : -EDEADLK;
}

extern "C" void zephcore_fs_erase_settings(void)
{
	erases++;
	if (region == Region::Foreign) {
		region = Region::Ours;
	}
}

TEST(settings_region_kept, "ZTC-SETTINGS-001", "A settings region that starts is never erased: pairings and the rescue copy stay") {
	region = Region::Ours;
	CHECK(zephcore_settings_open() == 0);
	CHECK(inits == 1 && erases == 0);
}

TEST(settings_region_foreign, "ZTC-SETTINGS-002", "A region holding another firmware's code is erased once and then starts") {
	region = Region::Foreign;
	CHECK(zephcore_settings_open() == 0);
	CHECK(inits == 2 && erases == 1);
	CHECK(zephcore_settings_open() == 0);
	CHECK(erases == 1);
}

TEST(settings_region_dead, "ZTC-SETTINGS-003", "A region that does not start after the erase is reported, not erased again") {
	region = Region::Dead;
	CHECK(zephcore_settings_open() == -EDEADLK);
	CHECK(inits == 2 && erases == 1);
}
