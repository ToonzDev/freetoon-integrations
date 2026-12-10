# Build freetoon-app-boardgames (the tile) and boardgames_ui.so (the screens)
# for Toon 1 and Toon 2. `make test` runs the host tests (engines, network,
# and with a local relay server a game through it); `make sim` builds the UI
# plugin for the FreeToon simulator (into /tmp, not into the package).
TC_ROOT ?= $(HOME)/toolchains

TARGET ?= toon2

ifeq ($(TARGET),toon1)
  CROSS       := $(TC_ROOT)/toon1-toolchain/bin/arm-linux-
  SYSROOTFLAG := --sysroot=$(TC_ROOT)/toon1-toolchain/arm-buildroot-linux-gnueabi/sysroot
  ARCHFLAGS   := -march=armv5te -marm -mfloat-abi=soft -DTOON1
  OUT         ?= freetoon-app-boardgames.toon1
  SO_OUT      := boardgames_ui.toon1.so
  # drop the toolchain's "for GNU/Linux 4.1.0" note, as toonui does (Toon 1 runs kernel 2.6)
  POST        := $(CROSS)objcopy --remove-section .note.ABI-tag
else
  CROSS       := $(TC_ROOT)/linaro/bin/arm-linux-gnueabihf-
  SYSROOTFLAG := --sysroot=$(TC_ROOT)/linaro/arm-linux-gnueabihf/libc
  ARCHFLAGS   :=
  OUT         ?= freetoon-app-boardgames.toon2
  SO_OUT      := boardgames_ui.toon2.so
endif

CC      := $(CROSS)gcc
STRIP   := $(CROSS)strip
CFLAGS  := $(SYSROOTFLAG) $(ARCHFLAGS) -O2 -Wall -Wextra -pthread
CORE    := ../../../freetoon-lvgl/lvgl_ui_recovered/src
SO_INC  := -I. -I$(CORE) -I$(CORE)/lvgl -DLV_CONF_INCLUDE_SIMPLE -DLV_LVGL_H_INCLUDE_SIMPLE

COMMON  := bg_engine.c bg_net.c minijson.c
UI      := screen_boardgames.c bg_app.c $(COMMON)

all: $(OUT) $(SO_OUT)

$(OUT): boardgames_daemon.c $(COMMON) bg_engine.h bg_net.h
	$(CC) $(CFLAGS) boardgames_daemon.c $(COMMON) -o $(OUT) -lm
	$(if $(POST),$(POST) $(OUT))
	$(STRIP) $(OUT)

# only screen_create and the ABI record are exported: the engine and the
# minijson copy must not clash with toonui's own symbols
$(SO_OUT): $(UI) bg_app.h bg_engine.h bg_net.h
	$(CC) $(CFLAGS) -fvisibility=hidden -shared -fPIC $(SO_INC) $(UI) -o $(SO_OUT) -lm
	$(if $(POST),$(POST) $(SO_OUT))
	$(STRIP) $(SO_OUT)

test:
	gcc -O2 -Wall -Wextra -fsanitize=address,undefined tests/engine_test.c bg_engine.c -o /tmp/bg_engine_test && /tmp/bg_engine_test
	gcc -O1 -g -Wall -Wextra -fsanitize=address,undefined tests/net_test.c $(COMMON) -o /tmp/bg_net_test -lm && /tmp/bg_net_test $(SERVER)

host:
	gcc -O1 -g -Wall -Wextra -fsanitize=address,undefined boardgames_daemon.c $(COMMON) -o /tmp/freetoon-app-boardgames.host -lm

sim:
	gcc -O1 -g -Wall -Wextra -fvisibility=hidden -shared -fPIC $(SO_INC) -DSIM $(UI) -o /tmp/boardgames_ui.sim.so -lm -lpthread

# for toonui-sim1 (Toon 1: 16-bit colour, so a different lv_color_t)
sim1:
	gcc -O1 -g -Wall -Wextra -fvisibility=hidden -shared -fPIC $(SO_INC) -DSIM -DTOON1 $(UI) -o /tmp/boardgames_ui.sim1.so -lm -lpthread

clean:
	rm -f freetoon-app-boardgames.toon1 freetoon-app-boardgames.toon2 boardgames_ui.toon1.so boardgames_ui.toon2.so
