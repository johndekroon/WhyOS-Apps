# zigbeed, the Zigbee coordinator, and its tests.
#
#   make                 zigbeed and the test tools for this computer (build-host/)
#   make test            the crypto check and the network on a simulated radio
#   make badge CC=...    zigbeed for the badge (build-badge/), with a Buildroot
#                        toolchain: CC=riscv32-buildroot-linux-uclibc-gcc
#
# The badge build is a FLAT binary (elf2flt), as sdapps/build.sh makes them.

SRC = src/main.c src/net.c src/devices.c src/api.c src/traffic.c src/sniff.c src/zframe.c src/zcrypt.c \
      src/zcl.c src/json.c
HDR = $(wildcard src/*.h) esp_zb_proto.h
CFLAGS ?= -O2 -g
CFLAGS += -Wall -Wextra -Wno-unused-parameter -std=gnu11

all: build-host/zigbeed build-host/zbctl build-host/zbcrypt

build-host/zigbeed: $(SRC) $(HDR)
	@mkdir -p build-host
	$(HOSTCC) $(CFLAGS) -o $@ $(SRC)

build-host/zbctl: src/zbctl.c
	@mkdir -p build-host
	$(HOSTCC) $(CFLAGS) -o $@ src/zbctl.c

build-host/zbcrypt: test/zbcrypt.c src/zcrypt.c src/zcrypt.h
	@mkdir -p build-host
	$(HOSTCC) $(CFLAGS) -o $@ test/zbcrypt.c src/zcrypt.c

HOSTCC ?= gcc

test: all
	python3 test/test_crypto.py build-host/zbcrypt
	cd test && python3 -m pytest -q -p no:cacheprovider test_zigbeed.py test_discover.py test_python.py

# A stack of its own size: zigbeed keeps its buffers static.
badge:
	@mkdir -p build-badge
	$(CC) -Os -Wall -std=gnu11 -fPIC -Wl,--gc-sections -Wl,--no-relax "-Wl,-elf2flt=-r -s 32768" \
		-o build-badge/zigbeed $(SRC)
	$(CC) -Os -Wall -std=gnu11 -fPIC -Wl,--gc-sections -Wl,--no-relax "-Wl,-elf2flt=-r -s 16384" \
		-o build-badge/zbctl src/zbctl.c

clean:
	rm -rf build-host build-badge

.PHONY: all test badge clean
