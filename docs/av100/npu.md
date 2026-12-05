# Person detection on the AV100 NPU

The AK3918AV100N has a small CNN accelerator. OpenLSC uses it for person detection, so that motion events can be
limited to people. Because no AV100 SDK with the NPU libraries is available, the detector reuses the stock
`app_media` from the owner's own flash: OpenLSC ships a tiny helper, never the vendor code.

## Hardware and driver

- IRQ 27 "cnn", misc device `/dev/npu` (10,61). On stock, `app_media` holds it open.
- Driver `ak_npu.ko` 1.0.01 (`AV100_release`, vermagic `4.4.282 mod_unload ARMv5`). It is an APP2 payload, loaded
  by the kernel's fast start, so it stays loaded on OpenLSC images (APP2 modules are unchanged). It is a thin
  driver: `write()` of register groups plus an interrupt. All network logic runs in user space.
- User-space libraries, statically linked into stock `bin/app_media` (stripped, static, non-PIE): `libmpi_svp`
  V1.2.19 (the older SVP v1 API), `libakv_cnn_fas` V1.4.06 and `libakv_cnn_re` V1.3.06.
- Model: `/sbin/svp_param.bin` (659,800 bytes).

The indoor camera's recipe (AV130 SDK SVP2 libraries) does not port: SVP2 exists only for the newer NNE driver,
whose `ak_npu.ko` 2.0.25 is built for kernel 4.4.302.

## How stock app_media uses it

Addresses are virtual addresses in the stock `app_media`.

| Function | Address | Notes |
|---|---|---|
| `ak_svp_init()` | `0xb38c4` | no arguments |
| `ak_svp_create_chn(handle, attr*, read_func, model_path)` | `0xb4b4c` | handle 0–3; stock passes `read_func` 0 and `/sbin/svp_param.bin` |
| `svp_attr_check` / `svp_create_chn` | `0xb3f34` | limits below |
| `ak_svp_process(handle, img*, out*)` | `0xb5600` | |
| `ak_svp_release(out*)` | `0xb62d0` | |
| `ak_svp_destroy_chn(handle)` | `0xb4bc8` | |
| `ak_svp_deinit()` | `0xb3c74` | |
| `ak_svp_set_threshold(handle, classify, iou)` | `0xb65b0` | |
| `ak_sdk_init(config*)` (probable) | `0xc623c` | |
| DMA allocation | `0xc767c`, `0xc791c` | two variants, 4 arguments |
| `ak_mem_dma_vaddr2paddr(vaddr, &paddr)` | `0xc8864` | |
| `main` / `_start` | `0x10bb8` / `0x10258` | the pointer to `main` is the literal at `0x1028c` |

Structures:

- **attr** (20 bytes, `int32` each): `env_mode` 0 (day; ≤ 1), `target_type` 2 (shape and face; ≤ 2), `model_type` 2
  (`AK_SVP_MODEL_RES_360P`; ≤ 7), `classify_threshold` (≤ 1000), `IoU_threshold` 3 (≤ 10).
- **img** (36 bytes): `img_type` (**0 = YUV420SP/NV12**, 1 = RGB), `width`, `height`, `pos.left`, `pos.top`,
  `pos.width`, `pos.height`, `phy_addr`, `vir_addr`. Stock passes 1 because its frames go through a filter
  library first; raw VI frames are NV12 and need 0. With 1 on NV12 data the network runs but finds nothing.
- **Input** is 640 × 360, the VI sub channel.
- **out**: `{int32 count; box *boxes}`; a box is 24 bytes: label, left, top, right, bottom, score. Body and face
  boxes carry different labels; stock counts label 1 only in some modes.

## The helper

`firmware/aux/npu-av100` is a freestanding helper of a few kilobytes (`-nostdlib`, linked well above
`app_media` and its heap). `app_media` is static and non-PIE (text `0x10000–0x1403b8`, data/bss
`0x150fb4–0x1eec98`, 12 bytes of TLS), so the helper can run its library code in place:

1. map `app_media`'s two `PT_LOAD` segments `MAP_FIXED|MAP_PRIVATE` and zero the bss; check the ELF headers and a
   few code words so that a different `app_media` is refused;
2. point `AT_PHDR`/`AT_PHNUM`/`AT_ENTRY` in its own auxiliary vector at `app_media`'s program headers, so that
   `app_media`'s uClibc sets up its own TLS (`errno`) and stdio;
3. overwrite the `main` literal with its own entry function and jump to `app_media`'s `_start` with the original
   stack, so uClibc initialises itself and calls the helper instead of `main`;
4. call `ak_sdk_init` → `ak_svp_init` → `ak_svp_create_chn` (day, shape and face, 360P model, IoU 3), allocate
   one 640 × 360 DMA buffer, and serve detection requests from the main program over an inherited file
   descriptor. It writes back the D-cache over the frame before each run and reports progress in
   `/tmp/openlsc_npu.status`.

`compose.py --npu <helper>` keeps `app_media` and `svp_param.bin` from the stock APP2 as data in
`usr/lib/openlsc_npu/` and adds the helper. Without the option they are removed and person detection is reported
unavailable. Both vendor files stay proprietary and never enter the source tree.

In the main program (`firmware/core/npu.c`) the frames come from the 640 × 360 sub channel. Boxes are scaled onto
the motion detector's 320 × 180 block grid for the "did the person move" gate.

## Results and thresholds

Measured on one camera. A detection run takes 85–105 ms (about 140 ms for the first after a boot).

| Person in the 640 × 360 picture | Found | Body score |
|---|---|---|
| close (2–3 m, backlit in a doorway) | 9 of 9 | 955–987 (face 798–987 when facing the camera) |
| mid (120–165 px tall) | 6 of 7 | 798–981 |
| far (about 80–90 px tall) | 6 of 15 | 727–827 |
| empty scene | 0 in 56 runs | – |

Far people score just above 700, so the cut is made in the main program rather than in the helper:

- The helper asks the model for everything from **400** (`THRESHOLD` in the helper source) and reports all boxes.
  The empty scene still gives no boxes at 400.
- `md.person_threshold` (default **600**, range 400–1000) decides what counts as a person. It is saved in the
  motion detector's settings (`person_threshold=`), readable and settable on the control port
  (`SET md.person_threshold 650`; out-of-range values get `ERR md.person_threshold range [400,1000]`), and
  published over MQTT discovery as a number entity.
- `md.person_detect=1` enables person detection.

Bench keys: `GET md.npu_probe` runs one detection now and returns the count, the time, the helper status and the
raw boxes from 400 up (without the threshold, useful for choosing one); `GET md.npu_thumb` returns an 80 × 45 luma
thumbnail of the detector's input as hex.

## Open

How 600 performs on far people and on false alarms over days, at night (IR), and with pets.
