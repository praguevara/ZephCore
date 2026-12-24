# SPDX-License-Identifier: MIT
# `make -f tests.mk` (or ./run.sh) builds everything with ASan and UBSan and runs the tests, a short fuzz and a short campaign.
# Images: three real releases and the patches between them, see images.sh. Needs gcc, xz and, for `prove`, cbmc.
L = ../../zephcore/lib/meshfw
MC = ../../zephcore/lib/monocypher
B ?= build
IMG ?= $(B)/images
CC = gcc
CORE ?= $(wildcard $(L)/meshfw*.c)
W = -std=gnu11 -Wall -Wextra -Wshadow -I. -I$(L) -isystem $(MC)
SAN = -g -O1 -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer
SRC = world.c $(CORE) $(L)/zota.c $(L)/zota_sha256.c $(L)/mdz.c $(L)/zcboot.c $(MC)/monocypher.c $(MC)/monocypher-ed25519.c
DEP = $(SRC) world.h $(wildcard $(L)/*.h)
CBMC = -I$(L) -I$(MC) --unwind 210 --bounds-check --pointer-check --pointer-overflow-check --signed-overflow-check \
	--undefined-shift-check --unwinding-assertions --slice-formula --drop-unused-functions --verbosity 4
FUZZ_S ?= 20
SEEDS ?= 20
RUNS ?= 150

all: test release threads fuzz sim pc
$(B)/unpack: unpack.c $(L)/mdz.c $(L)/mdz.h
	mkdir -p $(B)
	$(CC) $(W) $(SAN) -o $@ unpack.c $(L)/mdz.c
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
# The tool that makes packages; needs bsdiff4, pyelftools and cryptography
release: $(B)/images/ok
	python3 release_test.py $(IMG)
fuzz: $(B)/images/ok $(B)/fuzz
	$(B)/fuzz $(IMG) $(FUZZ_S)
sim: $(B)/images/ok $(B)/sim_san
	$(B)/sim_san $(IMG) all $(SEEDS)
campaign: $(B)/images/ok $(B)/sim
	$(B)/sim $(IMG) all $(SEEDS)
# The two firmware threads as real threads. Only the core is instrumented: the virtual node underneath is not thread-safe.
T = $(B)/tsan
$(B)/threads: threads.c $(DEP)
	mkdir -p $(T)
	for f in $(CORE) $(L)/zota.c $(L)/zota_sha256.c $(L)/mdz.c; do \
		$(CC) $(W) -g -O1 -fsanitize=thread -c $$f -o $(T)/`basename $$f .c`.o || exit 1; done
	for f in threads.c world.c $(L)/zcboot.c $(MC)/monocypher.c $(MC)/monocypher-ed25519.c; do \
		$(CC) $(W) -O1 -DZC_CRC_EXTERN -c $$f -o $(T)/`basename $$f .c`.o || exit 1; done
	$(CC) -fsanitize=thread -o $@ $(T)/*.o -lm -lpthread
threads: $(B)/images/ok $(B)/threads
	$(B)/threads $(IMG)
# Proofs over every possible input; needs cbmc
prove:
	cbmc prove.c $(L)/zota.c --function parse $(CBMC)
	cbmc prove.c $(L)/zota.c --function geometry $(CBMC)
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
mutants: $(B)/images/ok
	python3 mutants.py
clean:
	rm -rf $(B)
.PHONY: all test release threads prove fuzz sim campaign pc mcuboot mutants clean
