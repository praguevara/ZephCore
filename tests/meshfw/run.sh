#!/bin/sh
# SPDX-License-Identifier: MIT
# Everything: rules, fuzz, short campaign. ./run.sh [target] [FUZZ_S=seconds] [SEEDS=n]
cd "$(dirname "$0")" && exec make -s -f tests.mk "$@"
