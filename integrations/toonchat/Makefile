# Build standalone freetoon-app-toonchat and toonchat_ui.so for Toon 1 and Toon 2
TC_ROOT ?= $(HOME)/toolchains

TARGET ?= toon2

ifeq ($(TARGET),toon1)
  CROSS       := $(TC_ROOT)/toon1-toolchain/bin/arm-linux-
  SYSROOTFLAG := --sysroot=$(TC_ROOT)/toon1-toolchain/arm-buildroot-linux-gnueabi/sysroot
  ARCHFLAGS   := -march=armv5te -marm -mfloat-abi=soft -DTOON1
  OUT         ?= freetoon-app-toonchat.toon1
  SO_OUT      := toonchat_ui.toon1.so
else ifeq ($(TARGET),host)
  CROSS       :=
  SYSROOTFLAG :=
  ARCHFLAGS   := -DHOST_TEST
  OUT         ?= freetoon-app-toonchat-host
  SO_OUT      :=
else
  CROSS       := $(TC_ROOT)/linaro/bin/arm-linux-gnueabihf-
  SYSROOTFLAG := --sysroot=$(TC_ROOT)/linaro/arm-linux-gnueabihf/libc
  ARCHFLAGS   :=
  OUT         ?= freetoon-app-toonchat.toon2
  SO_OUT      := toonchat_ui.toon2.so
endif

CC      := $(CROSS)gcc
STRIP   := $(CROSS)strip
CFLAGS  := $(SYSROOTFLAG) $(ARCHFLAGS) -O2 -Wall -Wextra -pthread -I.
SO_INC  := -I. -I../../../freetoon-lvgl/lvgl_ui_recovered/src -I../../../freetoon-lvgl/lvgl_ui_recovered/src/lvgl -DLV_CONF_INCLUDE_SIMPLE -DLV_LVGL_H_INCLUDE_SIMPLE

DAEMON_SRCS := toonchat_daemon.c monocypher.c monocypher-ed25519.c

all: $(OUT) $(SO_OUT)

$(OUT): $(DAEMON_SRCS)
	$(CC) $(CFLAGS) $(DAEMON_SRCS) -o $(OUT) -lm
ifneq ($(TARGET),host)
	$(STRIP) $(OUT)
endif

ifneq ($(SO_OUT),)
$(SO_OUT): screen_toonchat.c
	$(CC) $(CFLAGS) -shared -fPIC $(SO_INC) screen_toonchat.c -o $(SO_OUT) -lm
	$(STRIP) $(SO_OUT)
endif

test:
	$(MAKE) TARGET=host
	./freetoon-app-toonchat-host --bench

clean:
	rm -f freetoon-app-toonchat.toon1 freetoon-app-toonchat.toon2 freetoon-app-toonchat-host toonchat_ui.toon1.so toonchat_ui.toon2.so
