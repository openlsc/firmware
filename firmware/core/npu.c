#include "npu.h"

#include <errno.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define NPU_IO_MS       2000
#define NPU_FIRST_IO_MS 8000 /* the first request also covers starting the helper and loading the model */
#define NPU_RETRY_MS    60000

static int     g_fd = -1;
static pid_t   g_pid = -1;
static int64_t g_retry_at_ms;
static int     g_answered;   /* the current helper has answered once */
static pthread_mutex_t g_npu_lock = PTHREAD_MUTEX_INITIALIZER; /* md's thread and md.npu_probe */

static int64_t mono_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static int ram_copy(void) { return access(NPU_RAM_DIR "/openlsc_npu", X_OK) == 0; }

int npu_available(void) { return ram_copy() || access(NPU_HELPER, X_OK) == 0; }

static void stop_helper(const char *why)
{
    if (g_fd >= 0) close(g_fd);
    g_fd = -1;
    if (g_pid > 0) {
        kill(g_pid, SIGKILL);
        waitpid(g_pid, NULL, 0);
    }
    g_pid = -1;
    g_retry_at_ms = mono_ms() + NPU_RETRY_MS;
    printf("[npu] helper stopped: %s; next try in %d s\n", why, NPU_RETRY_MS / 1000);
}

static int start_helper(void)
{
    if (!npu_available()) return -1;
    int ram = ram_copy(); /* decided before the fork: the child may only call async-signal-safe functions */
    int sv[2];
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) < 0) return -1;
    pid_t pid = fork();
    if (pid < 0) {
        close(sv[0]);
        close(sv[1]);
        return -1;
    }
    if (pid == 0) {
        /* Child: only async-signal-safe calls until the exec. The helper talks on descriptor 3. */
        if (sv[1] != 3) dup2(sv[1], 3);
        for (int fd = 4; fd < 256; fd++) close(fd);
        char *const argv[] = { (char *)"openlsc_npu", NULL };
        char *const envp[] = { (char *)(ram ? "LD_LIBRARY_PATH=" NPU_RAM_DIR : "LD_LIBRARY_PATH=" NPU_LIB_DIR), NULL };
        execve(ram ? NPU_RAM_DIR "/openlsc_npu" : NPU_HELPER, argv, envp);
        _exit(127);
    }
    close(sv[1]);
    g_answered = 0;
    g_fd = sv[0];
    g_pid = pid;
    printf("[npu] helper started (pid %d)\n", (int)pid);
    return 0;
}

/* Reads or writes exactly n bytes within the time left; 0 or -1. */
static int io_all(int fd, void *buf, size_t n, int writing, int64_t deadline_ms)
{
    uint8_t *p = buf;
    while (n > 0) {
        int64_t left = deadline_ms - mono_ms();
        if (left <= 0) return -1;
        struct pollfd pfd = { .fd = fd, .events = writing ? POLLOUT : POLLIN, .revents = 0 };
        int pr = poll(&pfd, 1, (int)left);
        if (pr < 0 && errno == EINTR) continue;
        if (pr <= 0) return -1;
        ssize_t k = writing ? send(fd, p, n, MSG_NOSIGNAL | MSG_DONTWAIT) : recv(fd, p, n, MSG_DONTWAIT);
        if (k < 0 && (errno == EAGAIN || errno == EINTR)) continue;
        if (k <= 0) return -1;
        p += k;
        n -= (size_t)k;
    }
    return 0;
}

static int detect_locked(const uint8_t *nv12, uint32_t flags, npu_box_t boxes[NPU_MAX_BOXES])
{
    if (g_fd < 0) {
        if (mono_ms() < g_retry_at_ms) return -1;
        if (start_helper() != 0) {
            g_retry_at_ms = mono_ms() + NPU_RETRY_MS;
            return -1;
        }
    }
    /* The first request also waits for the helper to load the model. */
    int64_t deadline = mono_ms() + (g_answered ? NPU_IO_MS : NPU_FIRST_IO_MS);
    uint32_t head[2] = { NPU_MAGIC, flags };
    int32_t count = -1;
    if (io_all(g_fd, head, sizeof(head), 1, deadline) != 0 ||
        io_all(g_fd, (void *)nv12, NPU_FRAME_BYTES, 1, deadline) != 0 ||
        io_all(g_fd, &count, sizeof(count), 0, deadline) != 0 ||
        io_all(g_fd, boxes, NPU_MAX_BOXES * sizeof(npu_box_t), 0, deadline) != 0) {
        stop_helper("no answer");
        return -1;
    }
    if (count < 0 || count > NPU_MAX_BOXES) {
        stop_helper("it reported a failure");
        return -1;
    }
    g_answered = 1;
    return count;
}

int npu_detect(const uint8_t *nv12, npu_box_t boxes[NPU_MAX_BOXES])
{
    pthread_mutex_lock(&g_npu_lock);
    int n = detect_locked(nv12, 0, boxes);
    pthread_mutex_unlock(&g_npu_lock);
    return n;
}

void npu_probe(const uint8_t *nv12, uint32_t phys, char *out, size_t cap)
{
    npu_box_t boxes[NPU_MAX_BOXES];
    pthread_mutex_lock(&g_npu_lock);
    int64_t t0 = mono_ms();
    int retry_s = g_fd < 0 && mono_ms() < g_retry_at_ms ? (int)((g_retry_at_ms - mono_ms()) / 1000) : 0;
    int n = retry_s ? -1 : detect_locked(nv12, phys, boxes);
    int ms = (int)(mono_ms() - t0);
    pthread_mutex_unlock(&g_npu_lock);

    char st[64] = "";
    FILE *f = fopen(NPU_STATUS_FILE, "r");
    if (f) {
        if (!fgets(st, sizeof(st), f)) st[0] = 0;
        fclose(f);
        st[strcspn(st, "\r\n")] = 0;
    }
    int len = snprintf(out, cap, "md.npu_probe%s=n=%d ms=%d%s helper=%s", phys ? "_phys" : "", n, ms, retry_s ? " (waiting to retry)" : "",
                       st[0] ? st : "-");
    for (int i = 0; i < n && len > 0 && (size_t)len < cap; i++)
        len += snprintf(out + len, cap - (size_t)len, " [%d:%d %d,%d-%d,%d]", (int)boxes[i].label, (int)boxes[i].score,
                        (int)boxes[i].left, (int)boxes[i].top, (int)boxes[i].right, (int)boxes[i].bottom);
}
