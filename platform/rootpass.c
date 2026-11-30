/* LiteKern X on Debian — see platform/rootpass.h. The record is a line of hex:
 * a salt of 16 bytes, a space, and the hash, made as LiteKern X makes its
 * users' (kernel/users.h), so that guessing is slow. */
#ifdef LKX_ROOT_PROGRAM

#define _GNU_SOURCE
#include "platform/rootpass.h"
#include "kernel/sha256.h"
#include "kernel/users.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/random.h>
#include <sys/stat.h>
#include <unistd.h>

#define RECORD_LEN (32 + 1 + 64 + 1)

static void hash(const uint8_t salt[16], const char *pw, uint8_t out[32])
{
    size_t n = strlen(pw);
    struct sha256 c;
    sha256_init(&c);
    sha256_add(&c, salt, 16);
    sha256_add(&c, pw, n);
    sha256_done(&c, out);
    for (int r = 1; r < PASS_ROUNDS; r++) {
        sha256_init(&c);
        sha256_add(&c, out, 32);
        sha256_add(&c, salt, 16);
        sha256_add(&c, pw, n);
        sha256_done(&c, out);
    }
}

static int unhex(const char *s, uint8_t *out, int n)
{
    for (int i = 0; i < 2 * n; i++) {
        char c = s[i];
        int v = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
        if (v < 0)
            return -1;
        out[i / 2] = (uint8_t)((i & 1) ? out[i / 2] | v : v << 4);
    }
    return 0;
}

/* 1 read, 0 there is none, -1 not to be trusted. */
static int load(const char *dir, uint8_t salt[16], uint8_t sum[32])
{
    char path[300], text[RECORD_LEN + 2];
    snprintf(path, sizeof(path), "%s/password", dir);
    int fd = open(path, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0)
        return errno == ENOENT ? 0 : -1;
    struct stat st;
    ssize_t n = !fstat(fd, &st) && S_ISREG(st.st_mode) && !st.st_uid && !(st.st_mode & 077)
                    ? read(fd, text, sizeof(text)) : -1;
    close(fd);
    if (n != RECORD_LEN || text[32] != ' ' || text[RECORD_LEN - 1] != '\n' || unhex(text, salt, 16) ||
        unhex(text + 33, sum, 32))
        return -1;
    return 1;
}

int rootpass_state(const char *dir)
{
    uint8_t salt[16], sum[32];
    return load(dir, salt, sum);
}

int rootpass_set(const char *dir, const char *password)
{
    uint8_t salt[16], sum[32];
    if (load(dir, salt, sum) || strlen(password) < ROOTPASS_MIN || getrandom(salt, 16, 0) != 16)
        return -1;
    hash(salt, password, sum);
    char text[RECORD_LEN + 1], path[300], fresh[310];
    int at = 0;
    for (int i = 0; i < 16; i++)
        at += snprintf(text + at, sizeof(text) - (size_t)at, "%02x", salt[i]);
    text[at++] = ' ';
    for (int i = 0; i < 32; i++)
        at += snprintf(text + at, sizeof(text) - (size_t)at, "%02x", sum[i]);
    text[at++] = '\n';
    snprintf(path, sizeof(path), "%s/password", dir);
    snprintf(fresh, sizeof(fresh), "%s.new", path);
    unlink(fresh);
    int fd = open(fresh, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (fd < 0)
        return -1;
    int bad = write(fd, text, (size_t)at) != at || fsync(fd);
    bad |= close(fd) != 0;
    /* link, not rename: never over one chosen meanwhile. */
    bad |= bad || link(fresh, path);
    unlink(fresh);
    return bad ? -1 : 0;
}

int rootpass_check(const char *dir, const char *password)
{
    uint8_t salt[16], sum[32], tried[32];
    if (load(dir, salt, sum) != 1)
        return 0;
    hash(salt, password, tried);
    uint8_t different = 0;
    for (int i = 0; i < 32; i++)
        different |= (uint8_t)(sum[i] ^ tried[i]);
    return !different;
}

#endif
