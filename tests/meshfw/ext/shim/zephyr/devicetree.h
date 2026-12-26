#pragma once
#define DT_NODELABEL(x) x
#define DT_CHOSEN(x) x
#define DT_NODE_EXISTS(x) DT_EXISTS_(x)
#define DT_EXISTS_(x) DT_HAS_##x
#define DT_HAS_meshfw_store 1
