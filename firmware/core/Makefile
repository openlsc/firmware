ZIG    ?= zig
CC      = $(ZIG) cc -target arm-linux-musleabi -mcpu=arm926ej_s
CFLAGS  = -std=gnu99 -mfloat-abi=soft -O2 -Wall -Wformat -Wformat-security -g \
          -ffunction-sections -fdata-sections \
          -I. \
          -I../smolrtsp/include \
          -I../smolrtsp/build/_deps/slice99-src \
          -I../smolrtsp/build/_deps/datatype99-src \
          -I../smolrtsp/build/_deps/interface99-src \
          -I../smolrtsp/build/_deps/metalang99-src/include \
          -DSMOLRTSP_WITH_H264
# Reproducible builds: the debug info names firmware/ as "openlsc", not the absolute build directory.
CFLAGS += -ffile-prefix-map=$(abspath ..)=openlsc
LDFLAGS = -pthread -static -Wl,--gc-sections
# make EXTRA_CFLAGS=-DMQTT_NO_DNS: the MQTT broker must then be an IPv4 address (saves about 14 KB, see mqtt_svc.c)
CFLAGS += $(EXTRA_CFLAGS)
# BOARD picks the camera: av130 (LSC 3215672 indoor, the default) or av100 (LSC 3225730 solar). Objects differ per
# board: run "make clean" when switching (the av100 target does).
BOARD ?= av130
ifeq ($(BOARD),av100)
CFLAGS += -DAK_BOARD_AV100
else ifeq ($(BOARD),av130o)
# LSC 3225728 outdoor 2K: the indoor AV130 board with a SmartSens SC3332 (2304x1296)
CFLAGS += -DAK_SENSOR_SC3332
else ifneq ($(BOARD),av130)
$(error BOARD must be av130, av130o or av100, not "$(BOARD)")
endif

# The small HTTP server and the credential store are off the video path: size over speed for their files only.
HTTP_OBJS = http_srv.o cred.o
$(HTTP_OBJS): CFLAGS += -Os

# MQTT is off the video path and opt-in as well: size over speed, and stack canaries (it parses broker input).
MQTT_OBJS = mqtt.o mqtt_ha.o mqtt_svc.o mqtt_ops.o
$(MQTT_OBJS): CFLAGS += -Os

# G17: stack canaries only on the parsers that read untrusted network input (HTTP, MQTT, RTSP auth,
# the 8091 line parser). Everywhere would cost about 3 % of the stripped binary and a canary check on the
# video/audio hot paths; here it costs under 1 %. Static non-PIE musl: no RELRO or PIE to turn on, and
# musl ignores _FORTIFY_SOURCE, so those are deliberately not set.
HARDENED_OBJS = $(HTTP_OBJS) $(MQTT_OBJS) rtsp_auth.o control.o rtsp_in.o rtsp_busy.o rtp_in.o ctl_gate.o
$(HARDENED_OBJS): CFLAGS += -fstack-protector-strong

TARGET     = ak_rtsp
TARGET_DBG = isp_dump
TARGET_HOOK = isp_hook.so
TARGET_STOCK = stock_hook.so
TARGET_TOOL = flash_tool
TARGET_DIV0 = patch_div0
.DEFAULT_GOAL := all

# -----------------------------------------------------------------------
# Build versioning
#
# version.o has a FORCE dependency so gen_version.sh always runs. It writes version_info.h with BUILD_NUMBER,
# BUILD_TIMESTAMP and GIT_HASH, taken from git and SOURCE_DATE_EPOCH only (never the clock or a counter), so the same
# commit always builds the same binary. See docs/manual/reproducible-builds.md.
# -----------------------------------------------------------------------
FORCE:
.PHONY: FORCE all clean firmware

# time32_shim.o replaces musl's clock_gettime()/timerfd_*(), which use time64
# syscalls the camera's kernel acknowledges without executing. EVERY static
# binary below must link it (see ../common/time32_shim.c).
SHIM    = ../common/time32_shim.o

ASM_SRCS = arm_atomics.S
SRCS    = main.c \
          isp.c \
          isp_blocks.c \
          imgq.c md.c md_logic.c preroll.c orient.c npu.c rec.c rec_logic.c \
          vi.c \
          venc.c \
          oslink.c aic_mqtt.c power.c power_logic.c ota.c wifi_change.c timesync.c ptz.c ptz_logic.c \
          audio.c \
          audio_out.c \
          rtsp.c \
          h264_params.c \
          rtp_clock.c \
          net_tx.c \
          tx_pace.c \
          rtsp_in.c \
          rtsp_idle.c \
          rtsp_busy.c \
          rtsp_sdp.c \
          rtp_in.c \
          audio_vad.c \
          talk.c \
          md5.c \
          rtsp_auth.c \
          cred.c \
          http_srv.c \
          hostname.c \
          mqtt.c \
          mqtt_ha.c \
          mqtt_svc.c \
          mqtt_ops.c \
          ircut.c \
          leds.c \
          ledsys.c \
          ae.c \
          aec_custom.c \
          night.c \
          night_logic.c \
          cfg_file.c \
          g711.c \
          audio_jitter.c \
          control.c \
          swdog.c \
          klog.c \
          klog_run.c \
          isp_tune.c \
          video_cfg.c \
          video_ctl.c \
          ctl_gate.c \
          ctl_sys.c \
          version.c \
          $(wildcard ../smolrtsp/src/*.c) \
          $(wildcard ../smolrtsp/src/types/*.c) \
          $(wildcard ../smolrtsp/src/writer/*.c) \
          $(wildcard ../smolrtsp/src/transport/*.c) \
          ../smolrtsp/src/nal/h264.c
OBJS    = $(SRCS:.c=.o) $(ASM_SRCS:.S=.o) $(SHIM)

all: $(TARGET) $(TARGET_DBG) $(TARGET_HOOK) $(TARGET_STOCK) $(TARGET_TOOL) $(TARGET_DIV0)

# -----------------------------------------------------------------------
# debug-dump — builds ak_rtsp with DEBUG_IOCTL_DUMP defined, so venc.c logs
# our own CREATE_ENC payload to /tmp/ak_rtsp_ioctl_dump.log in the same
# format isp_hook.c uses for stock's capture (see venc_dump.h). Not part of
# `all`/`$(TARGET)` — the normal build never defines DEBUG_IOCTL_DUMP.
# Forces a full object rebuild first (the macro changes venc.o's contents
# but make has no way to know that from timestamps alone).
# -----------------------------------------------------------------------
.PHONY: debug-dump
debug-dump:
	"$(MAKE)" clean
	"$(MAKE)" $(TARGET) $(TARGET_DBG) $(TARGET_HOOK) CFLAGS="$(CFLAGS) -DDEBUG_IOCTL_DUMP"

# -----------------------------------------------------------------------
# av100 — ak_rtsp for the LSC 3225730 solar PTZ (AK3918AV100N, SC431AI 2560x1440, kernel 4.4.282):
# 92-byte VENC requests, CROPCAP RW form, 1440p, RTSP on 8554, IR-cut GPIO and speaker ioctl disabled.
# Builds ak_rtsp only, written as ak_rtsp-av100: the other tools are indoor-only (patch_div0 patches a
# fixed address of the AV130 kernel and must never run on the AV100).
# -----------------------------------------------------------------------
.PHONY: av100
av100:
	"$(MAKE)" clean
	"$(MAKE)" $(TARGET) BOARD=av100
	cp $(TARGET) $(TARGET)-av100

# -----------------------------------------------------------------------
# aec-custom — builds ak_rtsp with AEC_CUSTOM defined, swapping ae.c's
# on-chip-tick-only AE loop for aec_custom.c's software AEC loop.
# Compile-time only, not a runtime toggle. Not part of `all`/the normal build.
# -----------------------------------------------------------------------
.PHONY: aec-custom
aec-custom:
	"$(MAKE)" clean
	"$(MAKE)" $(TARGET) $(TARGET_DBG) $(TARGET_HOOK) $(TARGET_TOOL) $(TARGET_DIV0) CFLAGS="$(CFLAGS) -DAEC_CUSTOM"

# -----------------------------------------------------------------------
# aec-custom-nosuspend — DIAGNOSTIC ONLY, not for shipping. Same as
# aec-custom but skips the ISP_INNER_AE_SUSPEND call, to isolate whether
# AE_SUSPEND itself (vs. our own control loop) is responsible for the much
# heavier div0 flood observed with aec-custom.
# -----------------------------------------------------------------------
.PHONY: aec-custom-nosuspend
aec-custom-nosuspend:
	"$(MAKE)" clean
	"$(MAKE)" $(TARGET) $(TARGET_DBG) $(TARGET_HOOK) $(TARGET_TOOL) $(TARGET_DIV0) CFLAGS="$(CFLAGS) -DAEC_CUSTOM -DAEC_SKIP_SUSPEND"

$(TARGET_HOOK): isp_hook.c
	$(CC) -std=gnu99 -mfloat-abi=soft -O1 -fPIC -shared -nostdlib -ffreestanding \
	      -mcpu=arm926ej_s -o $@ $<

# stock_hook.so: capture of the stock anyka_ipc (speaker, GPIO, ISP), see docs/manual/stock-capture.md.
# Includes isp_hook.c, needs no libc and no compiler-rt (no division by a variable,
# no memcpy), exports only the hooked libc symbols, so the only undefined symbol left
# is the weak __errno_location (checked by tests/stock_hook_test.sh).
STOCK_FLAGS = -std=gnu99 -mfloat-abi=soft -O1 -Wall -Wextra -fPIC -shared -nostdlib \
              -ffreestanding -fno-builtin -fno-stack-protector -fvisibility=hidden \
              -fno-unwind-tables -fno-asynchronous-unwind-tables -rtlib=none -g0 \
              -mcpu=arm926ej_s
$(TARGET_STOCK): stock_hook.c isp_hook.c
	$(CC) $(STOCK_FLAGS) -o $@ stock_hook.c

$(TARGET_DBG): isp_dump.c isp_blocks.c $(SHIM)
	$(CC) $(CFLAGS) -o $@ $^ $(LDFLAGS)

$(TARGET_TOOL): flash_tool.c arm_atomics.S $(SHIM)
	$(CC) $(CFLAGS) -o $@ $^ $(LDFLAGS)

$(TARGET_DIV0): patch_div0.c $(SHIM)
	$(CC) $(CFLAGS) -o $@ $^ $(LDFLAGS)

$(TARGET): $(OBJS)
	$(CC) $(CFLAGS) -o $@ $^ $(LDFLAGS)

%.o: %.S
	$(CC) $(CFLAGS) -c -o $@ $<

%.o: %.c
	$(CC) $(CFLAGS) -c -o $@ $<

# version.o — always rebuilt (FORCE). Calls gen_version.sh first to
# refresh version_info.h from git, then compiles.
version.o: version.c FORCE
	./gen_version.sh
	$(CC) $(CFLAGS) -c -o $@ $<

clean:
	rm -f *.o ../common/*.o ../smolrtsp/src/*.o ../smolrtsp/src/*/*.o
	rm -f $(TARGET) $(TARGET_DBG) $(TARGET_HOOK) $(TARGET_STOCK) $(TARGET_TOOL) $(TARGET_DIV0) version_info.h

# -----------------------------------------------------------------------
# firmware — builds the flashable APP squashfs image
# (ak_rtsp_firmware_YYYYMMDD_HHMMSS.squashfs, named after the commit time in UTC, written next to firmware/board/av130/build_firmware.sh
# unless FW_DIR is overridden). Rebuilds ak_rtsp first, then runs
# build_firmware.sh (needs mksquashfs/unsquashfs on the host). Requires an
# app_extracted/ dump of your own camera's APP partition — see
# docs/manual/build.md for the full walkthrough and what
# PATCHED/FW_DIR should point at.
# -----------------------------------------------------------------------
firmware: $(TARGET)
	bash ../board/av130/build_firmware.sh
