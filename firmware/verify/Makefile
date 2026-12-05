# openlsc-verify (camera, static ARM926) and openlsc-sign / openlsc-verify-host (build machine).
#   make            openlsc-verify for the cameras (pinned Zig, like ak_rtsp)
#   make host       openlsc-sign and openlsc-verify-host with the host compiler (signing, tests)
ZIG     ?= zig
ARMCC    = $(ZIG) cc -target arm-linux-musleabi -mcpu=arm926ej_s -mfloat-abi=soft
HOSTCC  ?= cc
HOSTOUT ?=
WARN     = -Wall -Wextra -Werror
OPT      = -Os -ffunction-sections -fdata-sections
MONO     = monocypher/monocypher.c monocypher/monocypher-ed25519.c
# time32_shim.c: every static camera binary links it (see ../common/time32_shim.c).
SHIM     = ../common/time32_shim.c

.PHONY: all host clean
all: openlsc-verify
host: $(HOSTOUT)openlsc-sign $(HOSTOUT)openlsc-verify-host

mono-arm.o: $(MONO)
	$(ARMCC) $(OPT) -std=c99 -c monocypher/monocypher.c -o mono-arm.o
mono-ed-arm.o: monocypher/monocypher-ed25519.c
	$(ARMCC) $(OPT) -std=c99 -c $< -o $@

openlsc-verify: openlsc_verify.c trailer.c trailer.h fetch.c fetch.h mono-arm.o mono-ed-arm.o
	$(ARMCC) -std=c99 -D_POSIX_C_SOURCE=200809L $(OPT) $(WARN) -static -Wl,--gc-sections -s -o $@ openlsc_verify.c trailer.c fetch.c mono-arm.o mono-ed-arm.o $(SHIM)

$(HOSTOUT)openlsc-sign: openlsc_sign.c trailer.c trailer.h $(MONO)
	$(HOSTCC) -std=c99 -D_POSIX_C_SOURCE=200809L -O2 $(WARN) -o $@ openlsc_sign.c trailer.c $(MONO)

$(HOSTOUT)openlsc-verify-host: openlsc_verify.c trailer.c trailer.h fetch.c fetch.h $(MONO)
	$(HOSTCC) -std=c99 -D_POSIX_C_SOURCE=200809L -O2 $(WARN) -o $@ openlsc_verify.c trailer.c fetch.c $(MONO)

clean:
	rm -f openlsc-verify openlsc-sign openlsc-verify-host *.o
