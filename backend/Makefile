# airsvc: the monitor's local back end (sensors, settings, Wi-Fi, Bluetooth, MQTT, phone,
# updates), one static aarch64 binary. Build with ./build.sh (Docker) or, on Debian with the
# packages from the Dockerfile, plain `make`.
CROSS   ?= aarch64-linux-gnu-
CC       = $(CROSS)gcc
CFLAGS  ?= -O2 -Wall
SRC      = src/airsvc.c common/airdata.c common/sensors_i2c.c \
           common/third_party/sensirion_gas_index/sensirion_gas_index_algorithm.c
DEPS     = $(wildcard src/*.inc.c common/*.h common/*.inc.c common/third_party/*/*.h)

airsvc: $(SRC) $(DEPS)
	$(CC) $(CFLAGS) -static -Icommon -o $@ $(SRC) -lsqlite3 -lm -lpthread -ldl

# the Bluetooth proxy for Home Assistant, a separate program (built-in: /opt/qpam/btproxy)
btproxy/btproxy: btproxy/btproxy.c btproxy/mdns.inc.c
	$(CC) $(CFLAGS) -static -o $@ $<

# the HomeKit accessory, a separate program (built-in: /opt/qpam/homekit)
homekit/homekit: homekit/homekit.c homekit/srp.inc.c btproxy/mdns.inc.c $(wildcard common/third_party/monocypher/*)
	$(CC) $(CFLAGS) -static -Icommon -o $@ $< common/third_party/monocypher/*.c -lm

clean:
	rm -f airsvc btproxy/btproxy homekit/homekit

.PHONY: clean
