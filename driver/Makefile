ifneq ($(KERNELRELEASE),)
obj-m := sbpipe.o sbpipe_buggy.o
else
KDIR ?= /lib/modules/$(shell uname -r)/build
BUILD_LOG := $(HOME)/sbpipe_project/logs/build.log

.PHONY: all clean

all:
        @mkdir -p "$(dir $(BUILD_LOG))"
        @set -euo pipefail; tmp=$$(mktemp -d); trap 'rm -rf "$$tmp"' EXIT; \
        : > "$(BUILD_LOG)"; \
        cp Makefile sbpipe.c sbpipe_buggy.c "$$tmp"; \
        $(MAKE) -C "$(KDIR)" M="$$tmp" W=1 CC=x86_64-linux-gnu-gcc modules 2>&1 | tee "$(BUILD_LOG)"; \
        cp "$$tmp/sbpipe.ko" "$$tmp/sbpipe_buggy.ko" .

clean:
        $(RM) sbpipe.ko sbpipe_buggy.ko
endif