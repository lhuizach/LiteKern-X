/* LiteKern X on Debian — the logged-in user's Linux files (see
 * platform/linuxfiles.h).
 *
 * The shell runs as root, and what's in a home folder is whatever its apps put
 * there: links to anywhere, pipes that never answer. So the shell doesn't look
 * in it. A short-lived process of its own becomes the user's account first,
 * then reads, and sends back what it found; Linux's own permissions hold. It
 * follows no links either: only what is really in the home folder is shown. */
#ifdef LKX_WAYLAND

#define _GNU_SOURCE
#include "platform/linuxfiles.h"
#include "platform/linuxuser.h"
#include "platform/platform.h"
#include "platform/rootlink.h"
#include "kernel/printk.h"
#include "kernel/users.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define WAIT_MS 3000            /* the desktop waits: longer than this and it gives up */
#define LIST_MAX 4096
#define REPLY_FD LINUXFILES_REPLY_FD

/* --- the process that reads (as the user) ----------------------------------------------------------- */

static int send_all(const void *data, size_t n)
{
    for (const char *p = data; n;) {
        ssize_t w = write(REPLY_FD, p, n);
        if (w <= 0) {
            if (w < 0 && errno == EINTR)
                continue;
            return -1;
        }
        p += w;
        n -= (size_t)w;
    }
    return 0;
}

static void answer(int result)          /* an error, or the count before the data */
{
    if (send_all(&result, sizeof(result)))
        _exit(1);
}

static int plain_name(const char *name)
{
    return name[0] && name[0] != '.' && !strchr(name, '/');
}

/* The folder at `path` under `home`, one real folder at a time: or -errno. */
static int open_folder(const char *home, const char *path)
{
    int dir = open(home, O_RDONLY | O_DIRECTORY | O_NOFOLLOW);
    if (dir < 0)
        return -errno;
    while (*path) {
        while (*path == '/')
            path++;
        size_t n = strcspn(path, "/");
        if (!n)
            break;
        char name[K86_NAME_MAX];
        if (n >= sizeof(name))
            return -EINVAL;
        memcpy(name, path, n);
        name[n] = 0;
        path += n;
        if (!plain_name(name))                  /* "..", too */
            return -EINVAL;
        int next = openat(dir, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW);
        if (next < 0)
            return -errno;
        close(dir);
        dir = next;
    }
    return dir;
}

static void do_list(int dir, uint32_t max)
{
    static struct k86_dirent found[LIST_MAX];
    uint32_t total = 0, kept = 0;
    DIR *d = fdopendir(dir);
    if (!d) {
        answer(-errno);
        return;
    }
    for (struct dirent *e; (e = readdir(d));) {
        struct stat st;
        if (!plain_name(e->d_name) || strlen(e->d_name) >= K86_NAME_MAX ||
            fstatat(dir, e->d_name, &st, AT_SYMLINK_NOFOLLOW) ||
            (!S_ISREG(st.st_mode) && !S_ISDIR(st.st_mode)))
            continue;
        total++;
        if (kept < max) {
            struct k86_dirent *out = &found[kept++];
            strcpy(out->name, e->d_name);
            out->is_dir = S_ISDIR(st.st_mode);
            out->size = out->is_dir ? 0 : st.st_size > 0x7fffffff ? 0x7fffffff : (uint32_t)st.st_size;
        }
    }
    answer((int)total);
    if (send_all(found, kept * sizeof(found[0])))
        _exit(1);
}

static void do_read(int dir, const char *name, uint32_t len)
{
    if (!plain_name(name)) {
        answer(-EINVAL);
        return;
    }
    /* O_NONBLOCK: opening a pipe someone left there mustn't wait for a writer. */
    int fd = openat(dir, name, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_NOCTTY);
    struct stat st;
    if (fd < 0 || fstat(fd, &st)) {
        answer(-errno);
        return;
    }
    if (!S_ISREG(st.st_mode)) {
        answer(-EINVAL);
        return;
    }
    uint32_t want = st.st_size < (off_t)len ? (uint32_t)st.st_size : len;
    static char chunk[16384];
    while (want) {
        ssize_t n = read(fd, chunk, want < sizeof(chunk) ? want : sizeof(chunk));
        if (n <= 0)
            break;
        int count = (int)n;                     /* each piece with its length; 0 ends */
        if (send_all(&count, sizeof(count)) || send_all(chunk, (size_t)n))
            _exit(1);
        want -= (uint32_t)n;
    }
    answer(0);
}

void linuxfiles_serve(int list, const char *home, const char *path, const char *name, uint32_t len)
{
    int dir = open_folder(home, path);
    if (dir < 0)
        answer(dir);
    else if (list)
        do_list(dir, len < LIST_MAX ? len : LIST_MAX);
    else
        do_read(dir, name, len);
    _exit(0);
}

/* --- hearing the reading process --------------------------------------------------------------------- */

#define COPY_MS 20000

static long long now_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (long long)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

static int receive(int fd, void *data, size_t n, long long until)
{
    for (char *p = data; n;) {
        long long left = until - now_ms();
        struct pollfd pf = { .fd = fd, .events = POLLIN };
        int ready = left > 0 ? poll(&pf, 1, (int)left) : 0;
        if (ready < 0 && errno == EINTR)
            continue;
        if (ready <= 0)
            return -1;
        ssize_t r = read(fd, p, n);
        if (r <= 0) {
            if (r < 0 && errno == EINTR)
                continue;
            return -1;
        }
        p += r;
        n -= (size_t)r;
    }
    return 0;
}

int linuxfiles_collect(int from, int fd, uint32_t max)
{
    long long until = now_ms() + COPY_MS;
    static char piece[16384];
    uint32_t got = 0;
    int result = -EIO;
    for (;;) {
        int count;
        if (receive(from, &count, sizeof(count), until))
            break;
        if (count <= 0) {
            result = count;
            break;
        }
        if ((size_t)count > sizeof(piece) || receive(from, piece, (size_t)count, until))
            break;
        got += (uint32_t)count;
        if (got > max) {
            result = -EFBIG;
            break;
        }
        if (write(fd, piece, (size_t)count) != count)
            break;
    }
    return result;
}

#ifndef LKX_ROOT_PROGRAM               /* lkx-root has the reading side only */

/* --- the shell's side ------------------------------------------------------------------------------- */

/* Start the reading process, ours or lkx-root's: the pipe to hear it on, or a
 * negative error. */
static int start(int list, const char *path, const char *name, uint32_t len, pid_t *child)
{
    const struct user *who = users_get(users_current());
    struct linuxuser as;
    if (!plat_disk_private() || !who)
        return -EACCES;
    int by_root = rootlink_active();
    struct rootlink_request q = { .op = ROOT_FILES, .arg = list ? ROOT_FILES_LIST : ROOT_FILES_READ, .len = len };
    if (by_root) {
        if (strlen(who->name) >= sizeof(q.name) || strlen(path) >= sizeof(q.text) || strlen(name) >= sizeof(q.more))
            return -EINVAL;
        strcpy(q.name, who->name);
        strcpy(q.text, path);
        strcpy(q.more, name);
    } else if (linuxuser_prepare(who->name, &as)) {
        return -EACCES;
    }
    int ends[2];
    if (pipe(ends))
        return -EIO;
    if (by_root) {
        struct rootlink_answer a;
        int err = rootlink_ask(&q, &ends[1], 1, &a, 0) || a.result;
        close(ends[1]);
        *child = -1;
        if (err) {
            close(ends[0]);
            return -EACCES;
        }
        return ends[0];
    }
    *child = fork();
    if (*child < 0) {
        close(ends[0]);
        close(ends[1]);
        return -EIO;
    }
    if (*child)
        close(ends[1]);
    else {
        /* Nothing of the shell's stays open (the disk image above all) before
         * it stops being root. */
        if (ends[1] != REPLY_FD && dup2(ends[1], REPLY_FD) != REPLY_FD)
            _exit(1);
        long top = sysconf(_SC_OPEN_MAX);
        for (int fd = 0; fd < (top > 0 && top < 4096 ? top : 4096); fd++)
            if (fd != REPLY_FD)
                close(fd);
        signal(SIGPIPE, SIG_DFL);
        if (linuxuser_become(&as))
            _exit(1);
        linuxfiles_serve(list, as.home, path, name, len);
    }
    return ends[0];
}

static void finish(int fd, pid_t child)
{
    close(fd);
    if (child <= 0)                     /* lkx-root's: it ends and collects it */
        return;
    kill(child, SIGKILL);               /* done, or no use waiting for */
    while (waitpid(child, 0, 0) < 0 && errno == EINTR)
        ;
}

int linuxfiles_list(const char *path, struct k86_dirent *out, uint32_t max)
{
    pid_t child;
    if (max > LIST_MAX)
        max = LIST_MAX;
    int fd = start(1, path, "", max, &child);
    if (fd < 0)
        return fd;
    long long until = now_ms() + WAIT_MS;
    int total = -EIO;
    if (!receive(fd, &total, sizeof(total), until) && total > 0) {
        uint32_t n = (uint32_t)total < max ? (uint32_t)total : max;
        if (receive(fd, out, n * sizeof(*out), until))
            total = -EIO;
        else
            for (uint32_t i = 0; i < n; i++)
                out[i].name[K86_NAME_MAX - 1] = 0;
    }
    finish(fd, child);
    if (total < 0)
        kprintf("linux files: couldn't list %s (%d)\n", path, total);
    return total;
}

int linuxfiles_read(const char *path, const char *name, void *buf, uint32_t len)
{
    pid_t child;
    int fd = start(0, path, name, len, &child);
    if (fd < 0)
        return fd;
    long long until = now_ms() + WAIT_MS;
    uint32_t got = 0;
    int result = -EIO;
    for (;;) {
        int count;
        if (receive(fd, &count, sizeof(count), until))
            break;
        if (count <= 0) {                       /* the end, or an error */
            result = count ? count : (int)got;
            break;
        }
        if ((uint32_t)count > len - got || receive(fd, (char *)buf + got, (size_t)count, until))
            break;
        got += (uint32_t)count;
    }
    finish(fd, child);
    if (result < 0)
        kprintf("linux files: couldn't read a file (%d)\n", result);
    return result;
}

int linuxfiles_copy(const char *path, const char *name, int fd, uint32_t max)
{
    pid_t child;
    int from = start(0, path, name, max + 1, &child);   /* one more, to know it's too big */
    if (from < 0)
        return from;
    int result = linuxfiles_collect(from, fd, max);
    finish(from, child);
    if (result < 0)
        kprintf("linux files: couldn't copy a file (%d)\n", result);
    return result;
}

#endif /* !LKX_ROOT_PROGRAM */
#endif
