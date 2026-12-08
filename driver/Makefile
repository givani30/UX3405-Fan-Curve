# Build products stay outside this source directory.
KDIR ?= /lib/modules/$(shell uname -r)/build
BUILD_DIR := $(abspath ../build)
SOURCES := ux3405_fan_curve.c ec_read_protocol.h ec_curve_protocol.h ec_curve_config.h
.PHONY: all
all:
	mkdir -p "$(BUILD_DIR)"
	@for source in $(SOURCES); do \
		cmp -s "$$source" "$(BUILD_DIR)/$$source" || cp "$$source" "$(BUILD_DIR)/$$source"; \
	done
	@printf '%s\n' 'obj-m += ux3405_fan_curve.o' > "$(BUILD_DIR)/Makefile"
	$(MAKE) -C "$(KDIR)" M="$(BUILD_DIR)" modules
