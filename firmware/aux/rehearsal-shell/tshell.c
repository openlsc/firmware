/* SPDX-License-Identifier: MIT
 * tshell: a root shell on a TCP port, for a rehearsal card only (firmware/board/av100/card/go.rehearsal.in, started
 * while the card holds .telnet). The AV100 vendor kernel registers no pty driver (/dev/ptmx gives ENXIO), so BusyBox
 * telnetd exits with "can't find free pty" at its first client. Each client here gets /bin/sh -i on pipes; what it
 * sends is relayed without CR, NUL and telnet IAC sequences, so a plain telnet or nc client works (no line editing).
 * No password: whoever reaches the port is root. Usage: tshell PORT */
#include <arpa/inet.h>
#include <netinet/in.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

/* Copies the client's bytes to the shell without CR, NUL and telnet IAC sequences, until either side ends. */
static void relay(int c, int to_sh)
{
    unsigned char buf[512], out[512];
    int iac = 0;
    ssize_t n;
    while ((n = read(c, buf, sizeof(buf))) > 0) {
        size_t o = 0;
        for (ssize_t i = 0; i < n; i++) {
            unsigned char b = buf[i];
            if (iac == 1) {                        /* after IAC: an option verb takes one more byte, IAC IAC is 255 */
                iac = (b >= 251 && b <= 254) ? 2 : 0;
                if (b == 255) out[o++] = b;
                continue;
            }
            if (iac == 2) { iac = 0; continue; }
            if (b == 255) { iac = 1; continue; }
            if (b == '\r' || b == 0) continue;
            out[o++] = b;
        }
        if (o && write(to_sh, out, o) < 0) break;
    }
}

/* One client: the shell on pipes, a relay process for its input, and the connection closed as soon as the shell ends. */
static void serve(int c)
{
    int in[2];
    if (pipe(in) != 0) return;
    pid_t sh = fork();
    if (sh == 0) {
        dup2(in[0], 0); dup2(c, 1); dup2(c, 2);
        close(in[0]); close(in[1]); close(c);
        execl("/bin/sh", "sh", "-i", (char *)NULL);
        _exit(127);
    }
    close(in[0]);
    if (sh < 0) { close(in[1]); return; }
    pid_t rl = fork();
    if (rl == 0) { relay(c, in[1]); _exit(0); }
    close(in[1]);
    waitpid(sh, NULL, 0);
    if (rl > 0) { kill(rl, SIGKILL); waitpid(rl, NULL, 0); }
    shutdown(c, SHUT_RDWR);
}

int main(int argc, char **argv)
{
    int port = argc > 1 ? atoi(argv[1]) : 24;
    int s = socket(AF_INET, SOCK_STREAM, 0), one = 1;
    struct sockaddr_in a;
    if (s < 0) { perror("socket"); return 1; }
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    memset(&a, 0, sizeof(a));
    a.sin_family = AF_INET;
    a.sin_port = htons((unsigned short)port);
    a.sin_addr.s_addr = htonl(INADDR_ANY);
    if (bind(s, (struct sockaddr *)&a, sizeof(a)) != 0 || listen(s, 4) != 0) { perror("bind/listen"); return 1; }
    signal(SIGCHLD, SIG_IGN);
    for (;;) {
        int c = accept(s, NULL, NULL);
        if (c < 0) continue;
        if (fork() == 0) {
            close(s);
            signal(SIGCHLD, SIG_DFL);
            serve(c);
            _exit(0);
        }
        close(c);
    }
}
