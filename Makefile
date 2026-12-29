# Copyright (C) 2026 Robert Amstadt
# SPDX-License-Identifier: GPL-3.0-only

# Native (host) build of the Stereo Bass Fuzz Wah, for testing on the development machine.
# The build that ships to the MOD device is ./build-mod.sh - it cross-compiles
# with the LoopPad rootfs toolchain and packages a tarball.
#
#   make            native bundle in stereo_bass_fuzz_wah.lv2/
#   make test       build native and run the offline DSP checks
#   make verify     load the native bundle with lilv and check it
#   make install    copy the bundle to ~/.lv2
#   make images     regenerate the modgui screenshot and thumbnail
#   make clean

CC = gcc
CFLAGS = -Wall -Wextra -std=gnu99 -fPIC -DPIC -O3 -fvisibility=hidden -I/usr/include
LDFLAGS = -shared -Wl,-z,nodelete -Wl,--no-undefined

BUNDLE = stereo_bass_fuzz_wah.lv2
PLUGIN = stereo_bass_fuzz_wah.so
TTL = manifest.ttl stereo_bass_fuzz_wah.ttl modgui.ttl
TEST_BIN = build-test/test-dsp

all: $(BUNDLE)

$(BUNDLE): $(PLUGIN) $(TTL) $(wildcard modgui/*)
	mkdir -p $(BUNDLE)
	cp $(PLUGIN) $(TTL) $(BUNDLE)
	cp -r modgui $(BUNDLE)/
	touch $(BUNDLE)

$(PLUGIN): stereo_bass_fuzz_wah.c
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $< -lm

# The rates and the five parts do not share anything: run them side by side, one per core.
test: $(TEST_BIN)
	@for r in 44100 48000 96000; do for part in 0 1 2 3 4; do echo $$r $$part; done; done | \
	    xargs -P $$(nproc) -L 1 sh -c './$(TEST_BIN) $$0 $$1 > build-test/$$0-$$1.log 2>&1'; \
	status=$$?; cat build-test/*-[0-4].log; exit $$status

$(TEST_BIN): tools/test-dsp.c stereo_bass_fuzz_wah.c
	@mkdir -p build-test
	$(CC) -Wall -Wextra -std=gnu99 -O3 -I/usr/include -o $@ $< -lm

images:
	python3 tools/make-modgui-images.py

# build-mod.sh runs the same check against the cross-built bundle.
verify: $(BUNDLE)
	python3 tools/verify-bundle.py $(BUNDLE)

install: $(BUNDLE)
	mkdir -p $(HOME)/.lv2
	cp -r $(BUNDLE) $(HOME)/.lv2/

clean:
	rm -f $(PLUGIN)
	rm -rf $(BUNDLE) build-test

.PHONY: all test images verify install clean
