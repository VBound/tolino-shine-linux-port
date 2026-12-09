CROSS_COMPILE ?= arm-linux-gnueabihf-
CC      = $(CROSS_COMPILE)gcc
CFLAGS  ?= -O2 -Wall -Wextra -std=gnu11
LDFLAGS ?= -static

all: tolino-ui tolino-carlink

tolino-ui: tolino-ui.c home.c home.h ui.c ui.h ui_image.c ui_font.c ui_font.h stb_truetype.h lang.c lang.h drive.c drive.h status.c status.h font_ter16x32.h stb_image.h
	$(CC) $(CFLAGS) -o $@ tolino-ui.c home.c ui.c ui_font.c lang.c drive.c status.c ui_image.c -lm $(LDFLAGS)

tolino-carlink: tolino-carlink.c lang.c lang.h
	$(CC) $(CFLAGS) -o $@ tolino-carlink.c lang.c $(LDFLAGS)

calib: calib.c ui.c ui_font.c ui_image.c ui.h
	$(CC) $(CFLAGS) -o $@ calib.c ui.c ui_font.c ui_image.c -lm $(LDFLAGS)

wavetest: wavetest.c ui.c ui_font.c ui_image.c ui.h
	$(CC) $(CFLAGS) -o $@ wavetest.c ui.c ui_font.c ui_image.c -lm $(LDFLAGS)

# ---- PC build (X11 window, paths below $TOLINO_SIM), see host/README.md ----
HOSTCC     ?= gcc
HOSTCFLAGS ?= -O2 -g -Wall -Wextra -std=gnu11 -DTOLINO_HOST
UI_SRC      = tolino-ui.c home.c ui.c ui_font.c lang.c drive.c status.c ui_image.c ui_host.c hostpath.c

host: host/tolino-ui host/tolino-carlink

host/tolino-ui: $(UI_SRC) ui.h home.h ui_font.h ui_host.h lang.h drive.h status.h hostpath.h font_ter16x32.h stb_image.h stb_truetype.h
	$(HOSTCC) $(HOSTCFLAGS) -o $@ $(UI_SRC) -lX11 -lm

host/tolino-carlink: tolino-carlink.c lang.c lang.h hostpath.c hostpath.h
	$(HOSTCC) $(HOSTCFLAGS) -o $@ tolino-carlink.c lang.c hostpath.c

clean:
	rm -f tolino-ui tolino-carlink calib wavetest host/tolino-ui host/tolino-carlink

.PHONY: all clean host
