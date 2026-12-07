#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <mtd/mtd-user.h>
#include <errno.h>

void print_progress(const char *label, long long current, long long total) {
    int width = 40;
    int progress = (int)((double)current / total * width);
    printf("\r%s: [", label);
    for (int i = 0; i < width; ++i) {
        if (i < progress) printf("=");
        else if (i == progress) printf(">");
        else printf(" ");
    }
    printf("] %3d%% (%lld/%lld)", (int)((double)current / total * 100), current, total);
    fflush(stdout);
}

/* --- diff mode (OTA) -------------------------------------------------------------------------------------------
 * flash_tool --diff IMAGE MTD     write only the erase blocks that differ, block 0 erased first and written last
 * flash_tool --compare IMAGE MTD  read only: exit 0 when the partition already holds IMAGE, 3 when it differs
 *
 * IMAGE must be exactly the partition's size. --diff:
 *   1. reads every erase block of the partition and compares it with the image (from the character device: the
 *      flash itself, not the page cache);
 *   2. if nothing differs: prints "IDENTICAL" and exits 0 without writing;
 *   3. erases block 0 first, so from here on the partition holds no valid squashfs superblock: a write that is
 *      interrupted leaves an APP that does not mount at all, never an old superblock over half-new data;
 *   4. erases, writes and reads back every other block that differs (3 tries per block);
 *   5. writes block 0 last (3 tries);
 *   6. reads the whole partition back and compares it with the image: exit 0 only when every byte matches.
 * Unchanged blocks are never erased, so the window in which /usr (mounted from this partition) reads back
 * garbage covers only the blocks that really change.
 * Lines on stdout: "diff: changed K of N blocks", "progress I/K" after each written block, then "DIFF RESULT: OK"
 * or "DIFF RESULT: FAILED ...". Exit 1 on any failure, 2 on usage or a size mismatch (nothing written then).
 * Test hooks (host tests only): OPENLSC_FLASH_FAKE_ERASESIZE=N treats a regular file as a flash of N-byte blocks
 * (erase = fill with 0xFF); OPENLSC_FLASH_FAIL_AFTER=K fails after K written blocks (an interrupted write). */
static int g_fake;          /* the target is a regular file standing in for a flash */
static unsigned g_fake_es;

static int dev_erase(int fd, long long off, unsigned len)
{
    if (g_fake) {
        static char ff[65536];
        if (len > sizeof(ff)) return -1;
        memset(ff, 0xff, len);
        return pwrite(fd, ff, len, off) == (ssize_t)len ? 0 : -1;
    }
    struct erase_info_user e;
    e.start = (unsigned)off;
    e.length = len;
    return ioctl(fd, MEMERASE, &e);
}

static int dev_read(int fd, long long off, char *buf, unsigned len)
{
    if (lseek(fd, off, SEEK_SET) < 0) return -1;
    unsigned got = 0;
    while (got < len) {
        ssize_t n = read(fd, buf + got, len - got);
        if (n <= 0) return -1;
        got += (unsigned)n;
    }
    return 0;
}

static int dev_write(int fd, long long off, const char *buf, unsigned len)
{
    if (lseek(fd, off, SEEK_SET) < 0) return -1;
    return write(fd, buf, len) == (ssize_t)len ? 0 : -1;
}

/* erase (unless already erased), write and read back one block, up to 3 times */
static int write_block(int fd, long long off, const char *want, char *tmp, unsigned es, int erased)
{
    for (int attempt = 1; attempt <= 3; attempt++) {
        if (!(erased && attempt == 1) && dev_erase(fd, off, es) < 0) {
            fprintf(stderr, "diff: erase failed at 0x%llx: %s\n", off, strerror(errno));
            continue;
        }
        if (dev_write(fd, off, want, es) < 0) {
            fprintf(stderr, "diff: write failed at 0x%llx: %s\n", off, strerror(errno));
            continue;
        }
        if (dev_read(fd, off, tmp, es) == 0 && memcmp(tmp, want, es) == 0) return 0;
        fprintf(stderr, "diff: block at 0x%llx did not verify (try %d/3)\n", off, attempt);
    }
    return -1;
}

static int diff_main(int compare_only, const char *image_path, const char *mtd_path)
{
    int in = open(image_path, O_RDONLY);
    if (in < 0) { fprintf(stderr, "diff: cannot open %s: %s\n", image_path, strerror(errno)); return 2; }
    struct stat st;
    if (fstat(in, &st) < 0) { close(in); return 2; }
    long long size = st.st_size;
    int fd = open(mtd_path, compare_only ? O_RDONLY : O_RDWR);
    if (fd < 0) { fprintf(stderr, "diff: cannot open %s: %s\n", mtd_path, strerror(errno)); close(in); return 2; }
    unsigned es;
    long long dsize;
    struct mtd_info_user mi;
    const char *fake = getenv("OPENLSC_FLASH_FAKE_ERASESIZE");
    struct stat dst;
    if (fake && fstat(fd, &dst) == 0 && S_ISREG(dst.st_mode)) {
        g_fake = 1;
        g_fake_es = (unsigned)strtoul(fake, NULL, 10);
        es = g_fake_es;
        dsize = dst.st_size;
    } else if (ioctl(fd, MEMGETINFO, &mi) == 0) {
        es = mi.erasesize;
        dsize = mi.size;
    } else {
        fprintf(stderr, "diff: %s is not an MTD device: %s\n", mtd_path, strerror(errno));
        close(in); close(fd); return 2;
    }
    if (es == 0 || es > 65536 || size != dsize || size % es) {
        fprintf(stderr, "diff: image is %lld bytes, the partition %lld (erase block %u): refused, nothing written\n",
                size, dsize, es);
        close(in); close(fd); return 2;
    }
    char *img = malloc((size_t)size), *tmp = malloc(es);
    long long n = size / es;
    unsigned char *changed = calloc((size_t)n, 1);
    if (!img || !tmp || !changed || dev_read(in, 0, img, (unsigned)size) < 0) {
        fprintf(stderr, "diff: cannot read the image into RAM\n");
        close(in); close(fd); return 1;
    }
    close(in);
    long long k = 0;
    for (long long i = 0; i < n; i++) {
        if (dev_read(fd, i * es, tmp, es) < 0) {
            fprintf(stderr, "diff: read failed at 0x%llx: %s\n", i * es, strerror(errno));
            close(fd); return 1;
        }
        if (memcmp(tmp, img + i * es, es)) { changed[i] = 1; k++; }
    }
    printf("diff: changed %lld of %lld blocks (%u bytes each)\n", k, n, es);
    fflush(stdout);
    if (k == 0) { printf("IDENTICAL\n"); close(fd); return 0; }
    if (compare_only) { close(fd); return 3; }

    long long fail_after = getenv("OPENLSC_FLASH_FAIL_AFTER") ? atoll(getenv("OPENLSC_FLASH_FAIL_AFTER")) : -1;
    long long done = 0;
    /* 3. block 0 first: from now on the old superblock is gone */
    if (dev_erase(fd, 0, es) < 0 && dev_erase(fd, 0, es) < 0) {
        printf("DIFF RESULT: FAILED cannot erase block 0 (%s); the rest of the partition is unchanged\n", strerror(errno));
        close(fd); return 1;
    }
    /* 4. every other changed block */
    for (long long i = 1; i < n; i++) {
        if (!changed[i]) continue;
        if (fail_after >= 0 && done >= fail_after) {
            printf("DIFF RESULT: FAILED interrupted (test) after %lld blocks\n", done);
            close(fd); return 1;
        }
        if (write_block(fd, i * es, img + i * es, tmp, es, 0) < 0) {
            printf("DIFF RESULT: FAILED block at 0x%llx did not verify after 3 tries; block 0 is erased: the APP "
                   "will not boot until a write succeeds\n", i * es);
            close(fd); return 1;
        }
        printf("progress %lld/%lld\n", ++done, k);
        fflush(stdout);
    }
    /* 5. block 0 last (already erased: its first try writes without erasing again) */
    if (write_block(fd, 0, img, tmp, es, 1) < 0) {
        printf("DIFF RESULT: FAILED block 0 did not verify after 3 tries\n");
        close(fd); return 1;
    }
    printf("progress %lld/%lld\n", ++done, k);
    /* 6. the whole partition, read back */
    for (long long i = 0; i < n; i++) {
        if (dev_read(fd, i * es, tmp, es) < 0 || memcmp(tmp, img + i * es, es)) {
            printf("DIFF RESULT: FAILED read-back differs at block %lld\n", i);
            close(fd); return 1;
        }
    }
    printf("DIFF RESULT: OK %lld blocks written, whole partition read back and equal to the image\n", k);
    free(img); free(tmp); free(changed);
    close(fd);
    return 0;
}

int main(int argc, char *argv[]) {
    if (argc == 4 && (!strcmp(argv[1], "--diff") || !strcmp(argv[1], "--compare")))
        return diff_main(!strcmp(argv[1], "--compare"), argv[2], argv[3]);
    if (argc < 3) {
        fprintf(stderr, "Usage: %s <input_file> <mtd_device>\n"
                        "       %s --diff|--compare <image> <mtd_device>\n", argv[0], argv[0]);
        return 1;
    }

    const char *input_path = argv[1];
    const char *mtd_path = argv[2];

    int input_fd = open(input_path, O_RDONLY);
    if (input_fd < 0) {
        fprintf(stderr, "Error: Cannot open input file %s: %s\n", input_path, strerror(errno));
        return 1;
    }

    struct stat input_stat;
    if (fstat(input_fd, &input_stat) < 0) {
        fprintf(stderr, "Error: Cannot stat input file: %s\n", strerror(errno));
        close(input_fd);
        return 1;
    }
    long long file_size = input_stat.st_size;

    int mtd_fd = open(mtd_path, O_RDWR);
    if (mtd_fd < 0) {
        fprintf(stderr, "Error: Cannot open MTD device %s: %s\n", mtd_path, strerror(errno));
        close(input_fd);
        return 1;
    }

    struct mtd_info_user mtd_info;
    if (ioctl(mtd_fd, MEMGETINFO, &mtd_info) < 0) {
        fprintf(stderr, "Error: MEMGETINFO ioctl failed on %s: %s\n", mtd_path, strerror(errno));
        close(input_fd);
        close(mtd_fd);
        return 1;
    }

    printf("MTD Device: %s\n", mtd_path);
    printf("  Total Size: %u bytes (%u KiB)\n", mtd_info.size, mtd_info.size / 1024);
    printf("  Erase Size: %u bytes (%u KiB)\n", mtd_info.erasesize, mtd_info.erasesize / 1024);
    printf("Input File: %s\n", input_path);
    printf("  Size:       %lld bytes (%lld KiB)\n", file_size, file_size / 1024);

    if (file_size > mtd_info.size) {
        fprintf(stderr, "Error: Input file size (%lld) exceeds MTD device size (%u)\n", file_size, mtd_info.size);
        close(input_fd);
        close(mtd_fd);
        return 1;
    }

    // Determine how much to erase (align up to erase size)
    long long erase_length = ((file_size + mtd_info.erasesize - 1) / mtd_info.erasesize) * mtd_info.erasesize;
    if (erase_length > mtd_info.size) {
        erase_length = mtd_info.size;
    }

    printf("Erasing %lld bytes (%lld KiB) in units of %u KiB...\n", erase_length, erase_length / 1024, mtd_info.erasesize / 1024);

    // Erase loop
    for (long long offset = 0; offset < erase_length; offset += mtd_info.erasesize) {
        struct erase_info_user erase;
        erase.start = offset;
        erase.length = mtd_info.erasesize;

        print_progress("Erasing", offset, erase_length);

        if (ioctl(mtd_fd, MEMERASE, &erase) < 0) {
            printf("\n");
            fprintf(stderr, "Error: Erase failed at offset 0x%llx: %s\n", offset, strerror(errno));
            close(input_fd);
            close(mtd_fd);
            return 1;
        }
    }
    print_progress("Erasing", erase_length, erase_length);
    printf("\nErase completed successfully.\n");

    // Write + immediately verify each erase block, retrying (erase + rewrite) on mismatch.
    // Chunk size MUST equal the real erase granularity: on NOR flash a program op can only
    // clear bits (1->0), so a corrupted chunk can't be "fixed" by writing over it again —
    // the exact erase block(s) it lives in must be MEMERASE'd again first. Chunk-per-erase-block
    // keeps a retry's erase from ever touching already-good neighboring data.
    #define MAX_CHUNK_RETRIES 3
    unsigned int chunk_size = mtd_info.erasesize;
    long long total_chunks = (file_size + chunk_size - 1) / chunk_size;
    long long chunks_with_faults = 0;   // chunks that needed >=1 retry to verify correctly
    long long total_fault_events = 0;   // every individual failed verify attempt, across all chunks

    printf("Writing + verifying input file to MTD device (chunk=%u bytes, retry=%d)...\n",
           chunk_size, MAX_CHUNK_RETRIES);

    char *buf = malloc(chunk_size);
    char *verify_buf = malloc(chunk_size);
    if (!buf || !verify_buf) {
        fprintf(stderr, "Error: Out of memory\n");
        free(buf); free(verify_buf);
        close(input_fd);
        close(mtd_fd);
        return 1;
    }

    long long offset = 0;
    while (offset < file_size) {
        long long to_read = file_size - offset;
        if (to_read > chunk_size) to_read = chunk_size;

        if (lseek(input_fd, offset, SEEK_SET) < 0) {
            printf("\n");
            fprintf(stderr, "Error: Cannot seek input file to 0x%llx: %s\n", offset, strerror(errno));
            free(buf); free(verify_buf); close(input_fd); close(mtd_fd);
            return 1;
        }
        ssize_t read_bytes = read(input_fd, buf, to_read);
        if (read_bytes != to_read) {
            printf("\n");
            fprintf(stderr, "Error: Read from input file failed at 0x%llx: %s\n", offset, strerror(errno));
            free(buf); free(verify_buf); close(input_fd); close(mtd_fd);
            return 1;
        }

        print_progress("Writing", offset, file_size);

        int attempt;
        int ok = 0;
        for (attempt = 1; attempt <= MAX_CHUNK_RETRIES; ++attempt) {
            if (attempt > 1) {
                // Re-erase exactly this erase block before retrying the write — required,
                // NOR flash can't un-program a bit back to 1 without a real erase cycle.
                struct erase_info_user erase;
                erase.start = offset;
                erase.length = chunk_size;
                if (ioctl(mtd_fd, MEMERASE, &erase) < 0) {
                    printf("\n");
                    fprintf(stderr, "Error: Re-erase failed at offset 0x%llx (retry %d): %s\n",
                            offset, attempt, strerror(errno));
                    free(buf); free(verify_buf); close(input_fd); close(mtd_fd);
                    return 1;
                }
            }

            if (lseek(mtd_fd, offset, SEEK_SET) < 0) {
                printf("\n");
                fprintf(stderr, "Error: Cannot seek MTD device to 0x%llx: %s\n", offset, strerror(errno));
                free(buf); free(verify_buf); close(input_fd); close(mtd_fd);
                return 1;
            }
            ssize_t written_bytes = write(mtd_fd, buf, read_bytes);
            if (written_bytes != read_bytes) {
                printf("\n");
                fprintf(stderr, "Error: Write to MTD device failed at offset 0x%llx (retry %d): %s\n",
                        offset, attempt, written_bytes < 0 ? strerror(errno) : "short write");
                free(buf); free(verify_buf); close(input_fd); close(mtd_fd);
                return 1;
            }

            // Read back straight from the MTD character device — unlike /dev/mtdblockN this
            // path is NOT served from the page/buffer cache, so this is a real, physical
            // same-session verification, not a mirage.
            if (lseek(mtd_fd, offset, SEEK_SET) < 0) {
                printf("\n");
                fprintf(stderr, "Error: Cannot seek MTD device for verify at 0x%llx: %s\n", offset, strerror(errno));
                free(buf); free(verify_buf); close(input_fd); close(mtd_fd);
                return 1;
            }
            ssize_t read_mtd = read(mtd_fd, verify_buf, read_bytes);
            if (read_mtd != read_bytes) {
                printf("\n");
                fprintf(stderr, "Error: Read-back from MTD device failed at 0x%llx (retry %d): %s\n",
                        offset, attempt, read_mtd < 0 ? strerror(errno) : "short read");
                free(buf); free(verify_buf); close(input_fd); close(mtd_fd);
                return 1;
            }

            if (memcmp(buf, verify_buf, read_bytes) == 0) {
                ok = 1;
                break;
            }

            total_fault_events++;
            printf("\n");
            fprintf(stderr, "WARNING: chunk at offset 0x%llx failed verification (attempt %d/%d, fault #%lld so far)",
                    offset, attempt, MAX_CHUNK_RETRIES, total_fault_events);
            for (int i = 0; i < read_bytes; ++i) {
                if (buf[i] != verify_buf[i]) {
                    fprintf(stderr, " — first mismatch at +0x%x (expected 0x%02x, got 0x%02x)",
                            i, (unsigned char)buf[i], (unsigned char)verify_buf[i]);
                    break;
                }
            }
            fprintf(stderr, "\n");
        }

        if (attempt > 1 && ok) {
            chunks_with_faults++;
        }

        if (!ok) {
            fprintf(stderr, "ERROR: chunk at offset 0x%llx still corrupt after %d attempts — aborting.\n",
                    offset, MAX_CHUNK_RETRIES);
            fprintf(stderr, "Partition is now in a PARTIALLY WRITTEN state. DO NOT reboot: write it again now.\n");
            fprintf(stderr, "If the camera has restarted: restore card or UART (docs/manual/flash-and-restore.md).\n");
            fprintf(stderr, "Fault summary before abort: %lld/%lld chunks needed at least one retry, "
                            "%lld total failed verify attempts.\n",
                    chunks_with_faults, total_chunks, total_fault_events);
            free(buf); free(verify_buf); close(input_fd); close(mtd_fd);
            return 1;
        }

        offset += read_bytes;
    }
    print_progress("Writing", file_size, file_size);
    printf("\nWrite + per-chunk verification completed successfully.\n");
    printf("VERIFICATION SUCCESSFUL: every chunk matched the source file on first read-back or after retry.\n");
    printf("FAULT SUMMARY: %lld/%lld chunks needed at least one retry (%lld total failed verify attempts, "
           "%lld successful chunks first-try).\n",
           chunks_with_faults, total_chunks, total_fault_events, total_chunks - chunks_with_faults);

    free(buf);
    free(verify_buf);
    close(input_fd);
    close(mtd_fd);
    return 0;
}
