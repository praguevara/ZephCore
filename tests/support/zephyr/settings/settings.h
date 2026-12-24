#pragma once
// Host-only: the settings entry point, implemented by the test that fakes the backend.
#ifdef __cplusplus
extern "C" {
#endif
int settings_subsys_init(void);
#ifdef __cplusplus
}
#endif
