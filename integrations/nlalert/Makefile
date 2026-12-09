# Build standalone freetoon-app-nlalert and nlalert_ui.so for Toon 1 and Toon 2
TC_ROOT ?= $(HOME)/toolchains

TARGET ?= toon2

ifeq ($(TARGET),toon1)
  CROSS       := $(TC_ROOT)/toon1-toolchain/bin/arm-linux-
  SYSROOTFLAG := --sysroot=$(TC_ROOT)/toon1-toolchain/arm-buildroot-linux-gnueabi/sysroot
  ARCHFLAGS   := -march=armv5te -marm -mfloat-abi=soft -DTOON1
  OUT         ?= freetoon-app-nlalert.toon1
  SO_OUT      := nlalert_ui.toon1.so
else ifeq ($(TARGET),host)
  CROSS       :=
  SYSROOTFLAG :=
  ARCHFLAGS   := -DHOST_TEST
  OUT         ?= freetoon-app-nlalert-host
  SO_OUT      :=
else
  CROSS       := $(TC_ROOT)/linaro/bin/arm-linux-gnueabihf-
  SYSROOTFLAG := --sysroot=$(TC_ROOT)/linaro/arm-linux-gnueabihf/libc
  ARCHFLAGS   :=
  OUT         ?= freetoon-app-nlalert.toon2
  SO_OUT      := nlalert_ui.toon2.so
endif

CC      := $(CROSS)gcc
STRIP   := $(CROSS)strip
CFLAGS  := $(SYSROOTFLAG) $(ARCHFLAGS) -O2 -Wall -Wextra -pthread
SO_INC  := -I. -I../../../freetoon-lvgl/lvgl_ui_recovered/src -I../../../freetoon-lvgl/lvgl_ui_recovered/src/lvgl -DLV_CONF_INCLUDE_SIMPLE -DLV_LVGL_H_INCLUDE_SIMPLE

all: $(OUT) $(SO_OUT)

$(OUT): nlalert_daemon.c
	$(CC) $(CFLAGS) nlalert_daemon.c -o $(OUT) -lm
ifneq ($(TARGET),host)
	$(STRIP) $(OUT)
endif

ifneq ($(SO_OUT),)
$(SO_OUT): screen_nlalert.c
	$(CC) $(CFLAGS) -shared -fPIC $(SO_INC) screen_nlalert.c -o $(SO_OUT) -lm
	$(STRIP) $(SO_OUT)
endif

test:
	$(MAKE) TARGET=host
	./freetoon-app-nlalert-host --bench

clean:
	rm -f freetoon-app-nlalert freetoon-app-nlalert.toon1 freetoon-app-nlalert.toon2 freetoon-app-nlalert-host nlalert_ui.toon1.so nlalert_ui.toon2.so
