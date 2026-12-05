/* openlsc_npu for the LSC 3225730 solar camera (AK3918AV100N): person detection with the NPU.
 *
 * The AV100's NPU runtime (Anyka SVP v1, libmpi_svp V1.2.19) exists only statically linked into the stock
 * /bin/app_media; no SDK for this chip is available. app_media is a static, non-PIE uClibc program, so this
 * helper maps it at its link addresses, lets its own C library start (with npu_main() patched in as main), and
 * calls its ak_svp_* functions directly. Addresses and structures: docs/av100/npu.md.
 *
 * The helper itself is freestanding (no C library of its own; it is linked far above app_media and talks to the
 * kernel with raw system calls), so nothing of ours competes with app_media's uClibc.
 *
 * Protocol with ak_rtsp (firmware/core/npu.h, the indoor camera's with a larger picture), on descriptor 3:
 *   request   uint32 magic "NPU2", uint32 flags, then 640x360 NV12 (345600 bytes, ak_rtsp's sub channel)
 *   response  int32 count (negative = failed), then 16 boxes of six int32: label, left, top, right, bottom, score
 * The stock model is RES_360P, so the picture goes in as it is and the boxes come back on 640x360.
 *
 * Progress and errors go to /tmp/openlsc_npu.status (one line), which ak_rtsp's md.npu_probe shows. */
#include <stdint.h>

/* ---- app_media (stock, md5 of the file is checked by the layout probes below) ---------------------------- */
#define AM_TEXT_VA      0x00010000u
#define AM_TEXT_FILESZ  0x001303b8u
#define AM_DATA_VA      0x00150fb4u
#define AM_DATA_OFF     0x00130fb4u
#define AM_DATA_FILESZ  0x00009e5cu
#define AM_DATA_MEMSZ   0x0009dce4u
#define AM_ENTRY        0x00010258u
#define AM_PHDR         0x00010034u
#define AM_PHNUM        6
#define AM_MAIN_LITERAL 0x0001028cu   /* _start loads main from here */
#define AM_MAIN         0x00010bb8u

#define F_SDK_INIT      0x000c623cu   /* int ak_sdk_init(cfg[16 bytes]) */
#define F_DMA_ALLOC     0x000c767cu   /* void *dma_alloc(module, size, tag, line) */
#define F_VADDR2PADDR   0x000c8864u   /* int ak_mem_dma_vaddr2paddr(void *, unsigned long *) */
#define F_SVP_INIT      0x000b38c4u   /* int ak_svp_init(void) */
#define F_SVP_CREATE    0x000b4b4cu   /* int ak_svp_create_chn(handle, attr *, read_func, model path) */
#define F_SVP_PROCESS   0x000b5600u   /* int ak_svp_process(handle, img *, out *) */
#define F_SVP_RELEASE   0x000b62d0u   /* int ak_svp_release(out *) */

#define AM_FLASH        "/usr/lib/openlsc_npu/app_media"
#define AM_RAM          "/tmp/openlsc_npu/app_media"
#define MODEL_FLASH     "/usr/lib/openlsc_npu/svp_param.bin"
#define MODEL_RAM       "/tmp/openlsc_npu/svp_param.bin"
#define STATUS          "/tmp/openlsc_npu.status"

#define SOCK        3
#define DW          640
#define DH          360
#define DFRAME      (DW * DH * 3 / 2)
#define MAX_BOXES   16
#define MAGIC       0x3255504eu   /* "NPU2" */
#define THRESHOLD   400           /* the model's floor (0..1000): ak_rtsp's md.person_threshold decides what counts */
#define DMA_MODULE  5             /* the module id stock app_media used for its own DMA buffers */

/* ---- system calls (ARM EABI) ----------------------------------------------------------------------------- */
static long sc6(long n, long a, long b, long c, long d, long e, long f)
{
    register long r0 __asm__("r0") = a;
    register long r1 __asm__("r1") = b;
    register long r2 __asm__("r2") = c;
    register long r3 __asm__("r3") = d;
    register long r4 __asm__("r4") = e;
    register long r5 __asm__("r5") = f;
    register long r7 __asm__("r7") = n;
    __asm__ volatile("svc 0" : "+r"(r0) : "r"(r1), "r"(r2), "r"(r3), "r"(r4), "r"(r5), "r"(r7) : "memory");
    return r0;
}
#define sys_read(fd, b, n)      sc6(3, (fd), (long)(b), (n), 0, 0, 0)
#define sys_write(fd, b, n)     sc6(4, (fd), (long)(b), (n), 0, 0, 0)
#define sys_open(p, fl, m)      sc6(5, (long)(p), (fl), (m), 0, 0, 0)
#define sys_close(fd)           sc6(6, (fd), 0, 0, 0, 0, 0)
#define sys_mmap2(a, l, p, f, fd, pg) sc6(192, (long)(a), (l), (p), (f), (fd), (pg))
#define sys_lseek(fd, o, w)     sc6(19, (fd), (o), (w), 0, 0, 0)
#define sys_exit_group(c)       sc6(248, (c), 0, 0, 0, 0, 0)
#define sys_clock_gettime(c, t) sc6(263, (c), (long)(t), 0, 0, 0, 0)

#define O_RDONLY 0
#define O_WRONLY 1
#define O_CREAT  0100
#define O_TRUNC  01000
#define PROT_R 1
#define PROT_W 2
#define PROT_X 4
#define MAP_PRIVATE 0x02
#define MAP_FIXED   0x10
#define MAP_ANON    0x20

/* The compiler may emit these for struct copies and clears. */
void *memset(void *d, int c, unsigned n) { unsigned char *p = d; while (n--) *p++ = (unsigned char)c; return d; }
void *memcpy(void *d, const void *s, unsigned n)
{
    unsigned char *p = d; const unsigned char *q = s; while (n--) *p++ = *q++; return d;
}

/* libgcc's division-by-zero path calls raise(). */
int raise(int sig) { (void)sig; sys_exit_group(3); for (;;) {} }

static char *put_s(char *p, const char *s) { while (*s) *p++ = *s++; return p; }
static char *put_d(char *p, long v)
{
    char t[12]; int n = 0; unsigned long u = v < 0 ? -(unsigned long)v : (unsigned long)v;
    if (v < 0) *p++ = '-';
    do { t[n++] = (char)('0' + u % 10); u /= 10; } while (u);
    while (n) *p++ = t[--n];
    return p;
}

/* One line: "<stage> <value>" (value 0 = fine). Kept tiny: ak_rtsp shows it in md.npu_probe. */
static void status(const char *stage, long value)
{
    char line[96], *p = line;
    p = put_s(p, stage); *p++ = ' '; p = put_d(p, value); *p++ = '\n';
    long fd = sys_open(STATUS, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd >= 0) { sys_write(fd, line, p - line); sys_close(fd); }
}

static void die(const char *stage, long value)
{
    status(stage, value);
    sys_exit_group(2);
    for (;;) {}
}

static int exists(const char *path)
{
    long fd = sys_open(path, O_RDONLY, 0);
    if (fd < 0) return 0;
    sys_close(fd);
    return 1;
}

static int io_all(int writing, void *buf, unsigned n)
{
    unsigned char *p = buf;
    while (n > 0) {
        long k = writing ? sys_write(SOCK, p, n) : sys_read(SOCK, p, n);
        if (k == -4) continue; /* EINTR */
        if (k <= 0) return -1;
        p += k;
        n -= (unsigned)k;
    }
    return 0;
}

/* Physical page number of a virtual address from /proc/self/pagemap (bit 63 present, bits 0-54 PFN); 0 if unknown. */
static uint32_t pagemap_pfn(const void *va)
{
    long fd = sys_open("/proc/self/pagemap", O_RDONLY, 0);
    if (fd < 0) return 0;
    uint32_t e[2] = {0, 0};
    long ok = sys_lseek(fd, (long)(((uintptr_t)va >> 12) * 8), 0) >= 0 && sys_read(fd, e, 8) == 8;
    sys_close(fd);
    return ok && (e[1] & 0x80000000u) ? e[0] : 0;
}

#define W32(a) (*(volatile uint32_t *)(uintptr_t)(a))

int npu_main(int argc, char **argv, char **envp);

/* Called from _start with the initial stack; returns the address to jump to (app_media's _start). */
uint32_t loader(uint32_t *sp)
{
    status("load", 0);
    const char *path = exists(AM_RAM) ? AM_RAM : AM_FLASH;
    long fd = sys_open(path, O_RDONLY, 0);
    if (fd < 0) die("open-app_media", fd);

    /* The file must be the stock build these addresses belong to: check the ELF header and program headers. */
    uint32_t hdr[64];
    if (sys_read(fd, hdr, sizeof(hdr)) != sizeof(hdr)) die("read-header", -1);
    const unsigned char *h = (const unsigned char *)hdr;
    if (hdr[0] != 0x464c457fu || hdr[6] != AM_ENTRY || h[44] != AM_PHNUM) die("not-stock-app_media", 1);
    const uint32_t *ph = hdr + 52 / 4; /* six 32-byte headers: EXIDX, LOAD, LOAD, TLS, GNU_STACK, GNU_RELRO */
    if (ph[8] != 1 || ph[8 + 1] != 0 || ph[8 + 2] != AM_TEXT_VA || ph[8 + 4] != AM_TEXT_FILESZ ||
        ph[16] != 1 || ph[16 + 1] != AM_DATA_OFF || ph[16 + 2] != AM_DATA_VA ||
        ph[16 + 4] != AM_DATA_FILESZ || ph[16 + 5] != AM_DATA_MEMSZ)
        die("not-stock-app_media", 2);

    /* Text: private and writable, so the main pointer can be patched. */
    long r = sys_mmap2(AM_TEXT_VA, AM_TEXT_FILESZ, PROT_R | PROT_W | PROT_X, MAP_PRIVATE | MAP_FIXED, fd, 0);
    if (r != (long)AM_TEXT_VA) die("map-text", r);
    /* Data: from the page that holds its start; then clear what follows the file bytes, and map the rest of .bss. */
    uint32_t dpage = AM_DATA_VA & ~0xfffu, dfile_end = AM_DATA_VA + AM_DATA_FILESZ;
    uint32_t dmem_end = (AM_DATA_VA + AM_DATA_MEMSZ + 0xfffu) & ~0xfffu;
    uint32_t dfile_page_end = (dfile_end + 0xfffu) & ~0xfffu;
    r = sys_mmap2(dpage, dfile_end - dpage, PROT_R | PROT_W, MAP_PRIVATE | MAP_FIXED, fd, (AM_DATA_OFF & ~0xfffu) >> 12);
    if (r != (long)dpage) die("map-data", r);
    memset((void *)(uintptr_t)dfile_end, 0, dfile_page_end - dfile_end);
    if (dmem_end > dfile_page_end) {
        r = sys_mmap2(dfile_page_end, dmem_end - dfile_page_end, PROT_R | PROT_W, MAP_PRIVATE | MAP_FIXED | MAP_ANON, -1, 0);
        if (r != (long)dfile_page_end) die("map-bss", r);
    }
    sys_close(fd);

    /* Code probes: the functions used here must start as in the analysed build. */
    if (W32(AM_MAIN_LITERAL) != AM_MAIN) die("not-stock-app_media", 3);
    if (W32(F_SVP_CREATE) != 0xe3500003u /* cmp r0, #3 */ || W32(F_SVP_PROCESS) != 0xe3510000u /* cmp r1, #0 */ ||
        W32(F_DMA_ALLOC) != 0xe35000ffu /* cmp r0, #255 */ || W32(F_SDK_INIT) != 0xe92d4070u /* push {r4-r6,lr} */)
        die("not-stock-app_media", 4);

    W32(AM_MAIN_LITERAL) = (uint32_t)(uintptr_t)npu_main;

    /* auxv: app_media's uClibc finds its TLS segment through AT_PHDR. */
    uint32_t argc = sp[0], *p = sp + 1 + argc + 1;
    while (*p) p++;
    for (p++; p[0] != 0; p += 2) {
        if (p[0] == 3) p[1] = AM_PHDR;       /* AT_PHDR */
        else if (p[0] == 5) p[1] = AM_PHNUM; /* AT_PHNUM */
        else if (p[0] == 9) p[1] = AM_ENTRY; /* AT_ENTRY */
    }
    __asm__ volatile("" ::: "memory");
    /* The patched literal and the freshly mapped text must be what the instruction side sees (ARM926: separate
     * caches). Linux's cacheflush call: __ARM_NR_cacheflush = 0xf0002. */
    sc6(0xf0002, AM_TEXT_VA, AM_TEXT_VA + AM_TEXT_FILESZ, 0, 0, 0, 0);
    status("start", 0);
    return AM_ENTRY;
}

/* ---- the detector, running inside app_media's C library -------------------------------------------------- */
typedef int (*sdk_init_f)(void *cfg);
typedef void *(*dma_alloc_f)(int module, unsigned size, const char *tag, int line);
typedef int (*vaddr2paddr_f)(void *va, unsigned long *pa);
typedef int (*svp_init_f)(void);
typedef int (*svp_create_f)(int handle, const int32_t attr[5], void *read_func, const char *model);
typedef int (*svp_process_f)(int handle, void *img, void *out);
typedef int (*svp_release_f)(void *out);

struct svp_img {          /* 36 bytes, as stock sub_25650 fills it */
    int32_t type;         /* 0 = YUV420SP (NV12), 1 = RGB_LI (ak_svp_process's check; stock fed RGB from its filter) */
    int32_t width, height;
    int32_t left, top, pos_width, pos_height;
    uint32_t phy_addr;
    void *vir_addr;
};
struct svp_box { int32_t label, left, top, right, bottom, score; };
struct svp_out { int32_t count; struct svp_box *boxes; };

int npu_main(int argc, char **argv, char **envp)
{
    (void)argc; (void)argv; (void)envp;
    status("sdk", 0);
    uint32_t cfg[4] = {0, 0, 0, 0};
    int rc = ((sdk_init_f)F_SDK_INIT)(cfg);
    if (rc != 0) die("ak_sdk_init", rc);

    status("svp_init", 0);
    rc = ((svp_init_f)F_SVP_INIT)();
    if (rc != 0) die("ak_svp_init", rc);

    /* env_mode day, target shape and face, model RES_360P, classify threshold, IoU 3 (stock sub_251ec) */
    static const int32_t attr[5] = {0, 2, 2, THRESHOLD, 3};
    const char *model = exists(MODEL_RAM) ? MODEL_RAM : MODEL_FLASH;
    status("create", 0);
    rc = ((svp_create_f)F_SVP_CREATE)(0, attr, 0, model);
    if (rc != 0) die("ak_svp_create_chn", rc);

    unsigned char *frame = ((dma_alloc_f)F_DMA_ALLOC)(DMA_MODULE, DFRAME, "openlsc_npu", __LINE__);
    if (!frame) die("dma_alloc", -1);
    unsigned long pa = 0;
    rc = ((vaddr2paddr_f)F_VADDR2PADDR)(frame, &pa);
    if (rc != 0 || !pa) die("vaddr2paddr", rc);
    /* Check the allocator's answer against the kernel's page tables, and that the buffer is contiguous. */
    frame[0] = 0; frame[DFRAME - 1] = 0; /* fault both ends in */
    uint32_t pm_first = pagemap_pfn(frame), pm_last = pagemap_pfn(frame + DFRAME - 1);
    long pm_ok = pm_first == (pa >> 12) && pm_last == pm_first + (((uintptr_t)frame + DFRAME - 1) >> 12) - ((uintptr_t)frame >> 12);
    status("ready", 0);

    unsigned long runs = 0;
    for (;;) {
        uint32_t head[2];
        if (io_all(0, head, sizeof(head)) != 0) break;
        if (head[0] != MAGIC) die("bad-request", (long)head[0]);
        if (io_all(0, frame, DFRAME) != 0) break;
        /* The NPU reads RAM, and the frame came in through the CPU's data cache: write it back (ARM926, no L2).
         * Stock never needed this: it handed the NPU frames the ISP had written by DMA. */
        sc6(0xf0002, (long)frame, (long)(frame + DFRAME), 0, 0, 0, 0);
        uint32_t ysum = 0, hash = 0;
        for (unsigned i = 0; i < DW * DH; i += 997) { ysum += frame[i]; hash = hash * 31 + frame[i]; }

        /* flags, when set, is the physical address of the same picture in a VI buffer (ak_rtsp's sub channel): the NPU
         * then reads the frame the ISP wrote, as stock did, and our copy only serves the CPU side. */
        uint32_t use_pa = head[1] ? head[1] : (uint32_t)pa;
        struct svp_img img = {0, DW, DH, 0, 0, DW, DH, use_pa, frame};
        struct svp_out out = {0, 0};
        struct { int32_t label, left, top, right, bottom, score; } boxes[MAX_BOXES];
        memset(boxes, 0, sizeof(boxes));
        int32_t count = -1;
        rc = ((svp_process_f)F_SVP_PROCESS)(0, &img, &out);
        if (rc == 0) {
            count = out.count < 0 ? 0 : out.count;
            if (count > MAX_BOXES) count = MAX_BOXES;
            for (int i = 0; i < count; i++) {
                const struct svp_box *b = &out.boxes[i];
                boxes[i].label = b->label;
                boxes[i].left = b->left;
                boxes[i].top = b->top;
                boxes[i].right = b->right;
                boxes[i].bottom = b->bottom;
                boxes[i].score = b->score;
            }
            ((svp_release_f)F_SVP_RELEASE)(&out);
            runs++;
            char line[96], *p = line;
            p = put_s(p, "ran "); p = put_d(p, count); p = put_s(p, " y="); p = put_d(p, (long)(ysum / (DW * DH / 997 + 1)));
            p = put_s(p, " h="); p = put_d(p, (long)(hash & 0x7fffffff));
            p = put_s(p, " pa="); p = put_d(p, (long)(use_pa >> 12));
            p = put_s(p, " pm="); p = put_d(p, (long)pm_first); p = put_s(p, pm_ok ? " ok" : " MISMATCH"); *p = 0;
            status(line, (long)runs);
        } else {
            status("ak_svp_process", rc);
        }
        if (io_all(1, &count, sizeof(count)) != 0 || io_all(1, boxes, sizeof(boxes)) != 0) break;
        if (count < 0) break;
    }
    sys_exit_group(0);
    return 0;
}
