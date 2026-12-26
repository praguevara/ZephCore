#pragma once
#include <stdbool.h>
extern int ext_holders;
bool zephcore_fs_ext_begin(void);
void zephcore_fs_ext_end(void);
void zephcore_fs_ext_idle(void);
