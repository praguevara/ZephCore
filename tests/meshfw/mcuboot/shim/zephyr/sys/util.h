#pragma once
#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>
#define KB(x) ((x) * 1024)
#define MB(x) ((x) * 1024 * 1024)
#define MIN(a, b) ((a) < (b) ? (a) : (b))
#define MAX(a, b) ((a) > (b) ? (a) : (b))
#define DIV_ROUND_UP(n, d) (((n) + (d) - 1) / (d))
#define ROUND_DOWN(x, a) ((x) / (a) * (a))
#define ARG_UNUSED(x) (void)(x)
#define BUILD_ASSERT(c, ...) _Static_assert(c, "" __VA_ARGS__)
