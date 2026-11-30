/* LiteKern X on Debian — the shell's side of platform/rootlink.h. */
#ifdef LKX_WAYLAND

#define _GNU_SOURCE
#include "platform/rootlink.h"
#include "kernel/printk.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <unistd.h>

#define ANSWER_S    30                  /* making an account takes a few seconds at most */
#define SPAWNED     16                  /* more than the apps that can be open */

static struct { pid_t pid; int fd; } spawned[SPAWNED];  /* fd: where its end is told */

static int channel(void)
{
    const char *s = getenv(ROOTLINK_ENV);
    return s && s[0] >= '0' && s[0] <= '9' ? atoi(s) : -1;
}

int rootlink_active(void)
{
    return channel() >= 0;
}

void rootlink_close_in_child(void)
{
    if (channel() >= 0)
        close(channel());
}

static int send_request(const struct rootlink_request *q, const int *fds, int nfds)
{
    union { char space[CMSG_SPACE(ROOTLINK_FDS * sizeof(int))]; struct cmsghdr align; } control;
    memset(&control, 0, sizeof(control));
    struct iovec iov = { (void *)q, sizeof(*q) };
    struct msghdr m = { .msg_iov = &iov, .msg_iovlen = 1, .msg_control = control.space,
                        .msg_controllen = CMSG_SPACE((size_t)nfds * sizeof(int)) };
    struct cmsghdr *c = CMSG_FIRSTHDR(&m);
    c->cmsg_level = SOL_SOCKET;
    c->cmsg_type = SCM_RIGHTS;
    c->cmsg_len = CMSG_LEN((size_t)nfds * sizeof(int));
    memcpy(CMSG_DATA(c), fds, (size_t)nfds * sizeof(int));
    ssize_t n;
    while ((n = sendmsg(channel(), &m, MSG_NOSIGNAL)) < 0 && errno == EINTR)
        ;
    return n == (ssize_t)sizeof(*q) ? 0 : -1;
}

static int receive_answer(int fd, struct rootlink_answer *a, int flags)
{
    ssize_t n;
    while ((n = recv(fd, a, sizeof(*a), flags)) < 0 && errno == EINTR)
        ;
    return n == (ssize_t)sizeof(*a) ? 0 : -1;
}

int rootlink_ask(const struct rootlink_request *q, const int *fds, int nfds, struct rootlink_answer *a, int *keep)
{
    int pair[2], send[ROOTLINK_FDS];
    if (!rootlink_active() || nfds < 0 || nfds >= ROOTLINK_FDS ||
        socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, pair))
        return -1;
    send[0] = pair[1];
    if (nfds)
        memcpy(send + 1, fds, (size_t)nfds * sizeof(int));
    int err = send_request(q, send, nfds + 1);
    close(pair[1]);
    /* An Xwayland's answer comes when it's ready: as long as it takes. */
    if (!err && q->op != ROOT_XWAYLAND) {
        struct timeval t = { .tv_sec = ANSWER_S };
        setsockopt(pair[0], SOL_SOCKET, SO_RCVTIMEO, &t, sizeof(t));
    }
    if (!err)
        err = receive_answer(pair[0], a, 0);
    if (err)
        kprintf("rootlink: no answer to request %d\n", q->op);
    if (!err && keep)
        *keep = pair[0];
    else
        close(pair[0]);
    return err;
}

/* A request whose data doesn't fit in it: `size` bytes of `out` wait on the
 * answer socket for lkx-root, and `in_size` come back into `in`. 0, or -1. */
static int exchange(const struct rootlink_request *q, const void *out, size_t size, void *in, size_t in_size)
{
    int pair[2];
    if (!rootlink_active() || socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, pair))
        return -1;
    /* Opening a package copies it first, which can take a while. */
    struct timeval t = { .tv_sec = ANSWER_S };
    setsockopt(pair[0], SOL_SOCKET, SO_RCVTIMEO, &t, sizeof(t));
    ssize_t n = -1;
    if (send(pair[0], out, size, MSG_NOSIGNAL) == (ssize_t)size && !send_request(q, &pair[1], 1)) {
        close(pair[1]);
        pair[1] = -1;
        while ((n = recv(pair[0], in, in_size, 0)) < 0 && errno == EINTR)
            ;
    }
    close(pair[0]);
    if (pair[1] >= 0)
        close(pair[1]);
    if (n != (ssize_t)in_size)
        kprintf("rootlink: no answer to request %d\n", q->op);
    return n == (ssize_t)in_size ? 0 : -1;
}

int rootlink_deb(const char *name, int admin, struct k86_deb *d)
{
    struct rootlink_request q = { .op = ROOT_DEB, .arg = admin };
    if (strlen(name) >= sizeof(q.name))
        return -EPERM;
    strcpy(q.name, name);
    static struct rootlink_deb_answer a;
    int err = exchange(&q, d, sizeof(*d), &a, sizeof(a));
    explicit_bzero(d->password, sizeof(d->password));
    if (err)
        return -EIO;
    *d = a.deb;
    return a.result;
}

int rootlink_net(struct rootlink_net *m)
{
    struct rootlink_request q = { .op = ROOT_NET };
    static struct rootlink_net back;
    int err = exchange(&q, m, sizeof(*m), &back, sizeof(back));
    explicit_bzero(m->password, sizeof(m->password));
    if (!err)
        *m = back;
    return err;
}

int rootlink_simple(int op, int arg)
{
    struct rootlink_request q = { .op = op, .arg = arg };
    struct rootlink_answer a;
    return rootlink_ask(&q, 0, 0, &a, 0) || a.result ? -1 : 0;
}

int rootlink_installing(void)
{
    struct rootlink_request q = { .op = ROOT_INSTALLING };
    struct rootlink_answer a;
    return !rootlink_ask(&q, 0, 0, &a, 0) && a.result == 1;
}

static int slot_of(pid_t pid)
{
    for (int i = 0; i < SPAWNED; i++)
        if (pid > 0 && spawned[i].pid == pid)
            return i;
    return -1;
}

int rootlink_spawn(const char *name, const char *command, const char *display, int wayland_fd)
{
    struct rootlink_request q = { .op = ROOT_SPAWN };
    if (strlen(name) >= sizeof(q.name) || strlen(command) >= sizeof(q.text))
        return -1;
    strcpy(q.name, name);
    strcpy(q.text, command);
    snprintf(q.more, sizeof(q.more), "%s", display ? display : "");
    int i = 0;
    while (i < SPAWNED && spawned[i].pid)
        i++;
    struct rootlink_answer a;
    int fd;
    if (i == SPAWNED || rootlink_ask(&q, &wayland_fd, 1, &a, &fd))
        return -1;
    if (a.result <= 0) {
        close(fd);
        return -1;
    }
    spawned[i].pid = a.result;
    spawned[i].fd = fd;
    return a.result;
}

void linuxapp_kill(pid_t pid, int sig)
{
    if (pid <= 0)                       /* never: kill(-1) would stop everything */
        return;
    if (slot_of(pid) < 0) {
        kill(pid, sig);                 /* a child of this process */
        return;
    }
    struct rootlink_request q = { .op = ROOT_KILL, .pid = pid, .arg = sig };
    int pair[2];
    if (socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, pair))
        return;
    send_request(&q, &pair[1], 1);
    close(pair[0]);
    close(pair[1]);
}

int linuxapp_exited(pid_t pid)
{
    int i = slot_of(pid);
    if (i >= 0) {
        /* Its status waiting, or lkx-root gone (then so is any word of it). */
        struct rootlink_answer a;
        ssize_t n = recv(spawned[i].fd, &a, sizeof(a), MSG_PEEK | MSG_DONTWAIT);
        return n >= 0;
    }
    siginfo_t info = { 0 };
    return !waitid(P_PID, (id_t)pid, &info, WEXITED | WNOHANG | WNOWAIT) && info.si_pid == pid;
}

pid_t linuxapp_wait(pid_t pid, int *status)
{
    int i = slot_of(pid);
    if (i < 0)
        return waitpid(pid, status, 0);
    struct rootlink_answer a;
    struct timeval t = { .tv_sec = 5 };
    setsockopt(spawned[i].fd, SOL_SOCKET, SO_RCVTIMEO, &t, sizeof(t));
    int err = receive_answer(spawned[i].fd, &a, 0);
    if (status)
        *status = err ? SIGKILL : a.result;
    close(spawned[i].fd);
    spawned[i].pid = 0;
    return pid;
}

#endif
