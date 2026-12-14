# Vigil - QNX 8.0 safety loop
#
#   source ~/qnx800/qnxsdp-env.sh
#   make
#
# Everything here is cross-compiled with the QNX toolchain for the x86_64
# QEMU target. Nothing QNX-specific is vendored in this repository.

CC      = qcc -Vgcc_ntox86_64
CFLAGS  ?= -O2 -g -Wall -Wextra -std=gnu11 -Iinclude
LDLIBS  ?= -lsocket -lm

PROGS := plant supervisor watchdog vision loadgen telemetry uiserver launch vigilctl

all: $(PROGS)

$(PROGS): %: src/%.c src/names.c
	$(CC) $(CFLAGS) -o $@ $^ $(LDLIBS)

clean:
	rm -f $(PROGS)

.PHONY: all clean
