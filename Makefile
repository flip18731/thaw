# Thaw - build with the QNX SDP 8.0 toolchain (qcc must be on PATH: source qnxsdp-env.sh,
# or ". scripts/env.sh" in Git Bash on Windows).
#
#   make                  build/x86_64/thaw plus the demo and the test programs
#   make ARCH=x86_64      (the only supported target so far)

ARCH    ?= x86_64
QCC     ?= qcc
VARIANT  = gcc_nto$(ARCH)
OUT      = build/$(ARCH)
CFLAGS  ?= -O2 -g -Wall -Wextra -Wno-unused-parameter
CXXFLAGS ?= -O2 -g -Wall

SRC      = src/main.c src/freeze.c src/restore.c src/image.c src/util.c
HDR      = src/thaw.h src/image.h src/arch.h
VICTIMS  = $(patsubst tests/victims/%.c,$(OUT)/%,$(wildcard tests/victims/*.c)) \
           $(patsubst tests/victims/%.cc,$(OUT)/%,$(wildcard tests/victims/*.cc))
DEMO     = $(patsubst demo/%.c,$(OUT)/%,$(wildcard demo/*.c))

all: $(OUT)/thaw $(VICTIMS) $(DEMO)

$(OUT)/thaw: $(SRC) $(HDR) | $(OUT)
	$(QCC) -V$(VARIANT) $(CFLAGS) -Wl,-z,now -o $@ $(SRC)

$(OUT)/%: tests/victims/%.c | $(OUT)
	$(QCC) -V$(VARIANT) $(CFLAGS) -o $@ $<

$(OUT)/%: tests/victims/%.cc | $(OUT)
	$(QCC) -V$(VARIANT)_cxx $(CXXFLAGS) -o $@ $<

$(OUT)/%: demo/%.c | $(OUT)
	$(QCC) -V$(VARIANT) $(CFLAGS) -o $@ $< -lm

$(OUT):
	mkdir -p $(OUT)

clean:
	rm -rf build

.PHONY: all clean
