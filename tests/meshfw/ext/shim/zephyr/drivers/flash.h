#pragma once
#include <zephyr/device.h>
#include <zephyr/sys/util.h>
int flash_read(const struct device *d, uint32_t off, void *b, uint32_t n);
int flash_write(const struct device *d, uint32_t off, const void *b, uint32_t n);
int flash_erase(const struct device *d, uint32_t off, uint32_t n);
