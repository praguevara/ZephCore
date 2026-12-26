# SPDX-License-Identifier: MIT
# `make -f tests.mk` (or ./run.sh) builds everything with ASan and UBSan and runs the tests, a short fuzz and a short campaign.
# Images: three real releases and the patches between them, see images.sh. Needs gcc, xz and, for `prove`, cbmc.
L = ../../zephcore/lib/meshfw
B ?= build
IMG ?= $(B)/images
CC = gcc
CORE ?= $(wildcard $(L)/meshfw*.c)
W = -std=gnu11 -Wall -Wextra -Wshadow -I. -I$(L)
SAN = -g -O1 -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer
SRC = world.c $(CORE) $(L)/zota.c $(L)/zota_sha256.c $(L)/mdz.c $(L)/mdz2.c $(L)/zcboot.c
DEP = $(SRC) world.h $(wildcard $(L)/*.h)
CBMC = -I$(L) --unwind 210 --bounds-check --pointer-check --pointer-overflow-check --signed-overflow-check \
	--undefined-shift-check --unwinding-assertions --slice-formula --drop-unused-functions --verbosity 4
FUZZ_S ?= 20
SEEDS ?= 20
RUNS ?= 150
EXT_RUNS ?= 40

all: test release encoder threads fuzz sim pc
$(B)/unpack: unpack.c $(L)/mdz.c $(L)/mdz2.c $(L)/mdz.h $(L)/mdz2.h
	mkdir -p $(B)
	$(CC) $(W) $(SAN) -o $@ unpack.c $(L)/mdz.c $(L)/mdz2.c
$(B)/mdz2enc: ../../zephcore/tools/meshfw/mdz2enc.c $(L)/mdz2.c $(L)/mdz.h $(L)/mdz2.h
	mkdir -p $(B)
	$(CC) $(W) -g -O2 -fsanitize=address,undefined -fno-sanitize-recover=all -o $@ $< -lm
$(B)/fuzz_mdz: fuzz_mdz.c $(L)/mdz.c $(L)/mdz2.c $(L)/mdz.h $(L)/mdz2.h
	mkdir -p $(B)
	$(CC) $(W) $(SAN) -O2 -o $@ fuzz_mdz.c $(L)/mdz.c $(L)/mdz2.c
$(B)/images/ok: images.sh $(B)/unpack $(wildcard data/*)
	./images.sh $(B)/images && touch $@
$(B)/rules: rules.c $(DEP)
	$(CC) $(W) $(SAN) -DZC_CRC_EXTERN -o $@ rules.c $(SRC) -lm
$(B)/fuzz: fuzz.c $(DEP)
	$(CC) $(W) $(SAN) -DZC_CRC_EXTERN -o $@ fuzz.c $(SRC) -lm
$(B)/sim: sim.c $(DEP)
	$(CC) $(W) -O2 -DZC_CRC_EXTERN -o $@ sim.c $(SRC) -lm
$(B)/sim_san: sim.c $(DEP)
	$(CC) $(W) $(SAN) -DZC_CRC_EXTERN -o $@ sim.c $(SRC) -lm
test: $(B)/images/ok $(B)/rules
	$(B)/rules $(IMG)
# The tool that makes packages; needs bsdiff4 and pyelftools
release: $(B)/images/ok
	python3 release_test.py $(IMG)
fuzz: $(B)/images/ok $(B)/fuzz $(B)/fuzz_mdz
	$(B)/fuzz $(IMG) $(FUZZ_S)
	$(B)/fuzz_mdz $(FUZZ_S) 1 $(IMG)/xtensa-old.bin $(IMG)/xtensa.mdz $(IMG)/riscv-old.bin $(IMG)/riscv.mdz \
		$(IMG)/1.19.0.bin $(IMG)/b.mdz
# The encoder of format 2, checked with the decoder of the node
encoder: $(B)/images/ok $(B)/mdz2enc
	for c in xtensa riscv; do ASAN_OPTIONS=detect_leaks=0 $(B)/mdz2enc $(IMG)/$$c-old.bin $(IMG)/$$c-new.bin $(B)/$$c.mdz && \
		$(B)/unpack $(IMG)/$$c-old.bin $(B)/$$c.mdz $(B)/$$c.bin && cmp $(B)/$$c.bin $(IMG)/$$c-new.bin || exit 1; done
	echo "PASS encoder: patches for Xtensa and RISC-V"
sim: $(B)/images/ok $(B)/sim_san
	$(B)/sim_san $(IMG) all $(SEEDS)
campaign: $(B)/images/ok $(B)/sim
	$(B)/sim $(IMG) all $(SEEDS)
# The two firmware threads as real threads. Only the core is instrumented: the virtual node underneath is not thread-safe.
T = $(B)/tsan
$(B)/threads: threads.c $(DEP)
	mkdir -p $(T)
	for f in $(CORE) $(L)/zota.c $(L)/zota_sha256.c $(L)/mdz.c $(L)/mdz2.c; do \
		$(CC) $(W) -g -O1 -fsanitize=thread -c $$f -o $(T)/`basename $$f .c`.o || exit 1; done
	for f in threads.c world.c $(L)/zcboot.c; do \
		$(CC) $(W) -O1 -DZC_CRC_EXTERN -c $$f -o $(T)/`basename $$f .c`.o || exit 1; done
	$(CC) -fsanitize=thread -o $@ $(T)/*.o -lm -lpthread
threads: $(B)/images/ok $(B)/threads
	$(B)/threads $(IMG)
# Proofs over every possible input; needs cbmc
prove:
	cbmc prove.c $(L)/zota.c --function parse $(CBMC)
	cbmc prove.c $(L)/zota.c --function geometry $(CBMC)
	for f in header numbers contexts slots fields targets; do cbmc prove_mdz2.c --function $$f $(CBMC) || exit 1; done
# The PC program against real node code
$(B)/bench: bench.c $(DEP)
	$(CC) $(W) $(SAN) -DZC_CRC_EXTERN -o $@ bench.c $(SRC) -lm
pc: $(B)/images/ok $(B)/bench
	python3 test_pc.py $(B)/bench $(IMG)
# The real MCUboot under the flash layer, with the flash of every chip in mcuboot/chips.txt (slot, page, write unit); needs the west workspace
mcuboot:
	mkdir -p $(B)/mcuboot
	mcuboot/build.sh ../$(B)/mcuboot
	for s in `cut -d' ' -f1 mcuboot/chips.txt`; do echo $$s; $(B)/mcuboot/swap-$$s $(RUNS) || exit 1; done
# A whole P1 with its loader and its external flash; needs ext/builds.sh, a 32-bit gcc and unicorn
P1 = $(abspath $(B))/p1
ext:
	rm -rf $(B)/ext && mkdir -p $(B)/ext
	ext/build.sh $(abspath $(B))/ext $(P1)/old/zephyr/zephyr.bin $(P1)/new/zephyr/zephyr.bin
	python3 ../../zephcore/tools/meshfw/release.py $(P1)/old/zephyr/zephyr.elf $(P1)/new/zephyr/zephyr.elf --out $(B)/ext/patch
	$(B)/ext/node $(P1)/old/zephyr/zephyr.bin $(P1)/new/zephyr/zephyr.bin $(B)/ext/patch/*.mfw $(EXT_RUNS)
	python3 ext/loader_arm.py $(P1)/new/zephyr/meshfw-loader.bin
mutants: $(B)/images/ok
	python3 mutants.py
clean:
	rm -rf $(B)
.PHONY: all test release encoder threads prove fuzz sim campaign pc mcuboot ext mutants clean
