#pragma once
/* The flash controller and the external flash, enough for meshfw_flash.c */
struct device { int ext; };
extern const struct device dev_internal, dev_external;
#define DEVICE_DT_GET(x) (&dev_internal)
