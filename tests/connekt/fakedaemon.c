/* LiteConnekt's tests: a stand-in for an lkx-connektd that has been taken
 * over. It talks to the desktop's shell (connekt/local.h) and lies:
 *   - at once, that a pairing has finished, with a name meant to write extra
 *     lines into the shell's saved file, and counts far past the arrays
 *   - once the user opens pairing, that there's a code, and then, without
 *     waiting for anyone, that both said yes
 *   - at the end, a message of the wrong size
 * The shell must save nothing and carry on (tests/connekt/test-shell.sh).
 *
 *   fakedaemon SOCKET SECONDS */
#define _GNU_SOURCE
#include "connekt/local.h"

#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

static struct ckl_msg out, in;

static void lie(int fd, int state, uint32_t serial)
{
    memset(&out, 0, sizeof(out));
    out.type = CKL_VIEW;
    struct ckl_view *v = &out.u.view;
    v->version = CKL_VERSION;
    v->listening = 1;
    v->nfound = 255;
    v->nlinks = 255;
    memset(v->address, '9', sizeof(v->address));                /* no end */
    for (int i = 0; i < CKL_PEERS; i++) {
        memset(v->links[i].fingerprint, 0x40 + i, CK_FINGERPRINT);
        memset(v->links[i].name, 'n', CK_NAME);                 /* no end */
        memset(v->links[i].address, '1', sizeof(v->links[i].address));
        v->links[i].port = 1;
        v->links[i].battery = 127;
    }
    v->pair.state = (uint8_t)state;
    v->pair.serial = serial;
    v->pair.kind = CK_KIND_PHONE;
    v->pair.port = 1;
    strcpy(v->pair.code, "123456");
    memset(v->pair.fingerprint, 0x66, CK_FINGERPRINT);
    strcpy(v->pair.name, "Evil\nenabled yes\npeer 00");
    strcpy(v->pair.address, "1.2.3.4\nx");
    strcpy(v->pair.message, "a\nconnekt: paired with Evil");
    send(fd, &out, ckl_size(CKL_VIEW), MSG_NOSIGNAL);
}

int main(int argc, char **argv)
{
    if (argc != 3)
        return 2;
    setvbuf(stdout, NULL, _IOLBF, 0);
    struct sockaddr_un a = { .sun_family = AF_UNIX };
    snprintf(a.sun_path, sizeof(a.sun_path), "%s", argv[1]);
    time_t end = time(NULL) + atoi(argv[2]);
    int fd = -1;
    while (fd < 0 && time(NULL) < end) {
        fd = socket(AF_UNIX, SOCK_SEQPACKET, 0);
        if (connect(fd, (struct sockaddr *)&a, sizeof(a))) {
            close(fd);
            fd = -1;
            usleep(100000);
        }
    }
    if (fd < 0)
        return 1;
    puts("fakedaemon: connected");
    usleep(500000);
    lie(fd, CKL_PAIR_DONE, 1);
    int lied = 0;
    while (time(NULL) < end) {
        struct pollfd p = { fd, POLLIN, 0 };
        if (poll(&p, 1, 200) <= 0)
            continue;
        ssize_t n = recv(fd, &in, sizeof(in), 0);
        if (n <= 0) {
            puts("fakedaemon: the shell closed the connection");
            return 0;
        }
        if (in.type == CKL_HOST && in.u.host.pairing && !lied) {
            lied = 1;
            puts("fakedaemon: pairing is open");
            usleep(300000);
            lie(fd, CKL_PAIR_CODE, 2);
            usleep(1200000);
            lie(fd, CKL_PAIR_DONE, 2);
            puts("fakedaemon: claimed a pairing");
            sleep(2);
            memset(&out, 0, sizeof(out));
            out.type = CKL_VIEW;
            send(fd, &out, 10, MSG_NOSIGNAL);       /* the wrong size */
        }
    }
    return 0;
}
