/* LiteKern X on Debian — the logged-in user's Linux files, for Files
 * (docs/DEBIAN-PLAN.md, stage 3; built with WAYLAND=1). Read only: the home
 * folder of their Linux account (platform/linuxuser.h), as a disk after
 * LiteKern X's own (kernel/sys_app.c). */
#ifndef LKX_LINUXFILES_H
#define LKX_LINUXFILES_H

#include "kernel/kern86_abi.h"

#define LINUXFILES_NAME "Linux files"      /* the disk's name: Files knows it by this */

/* The folder at `path` ("/", "/Documents") in their home: up to `max` of its
 * entries into `out`. Returns how many there are, or a negative error.
 * Hidden names (".config"), links and anything but files and folders are left
 * out. */
int linuxfiles_list(const char *path, struct k86_dirent *out, uint32_t max);

/* The start of the file `name` in that folder, up to `len` bytes. Returns how
 * many were read, or a negative error. */
int linuxfiles_read(const char *path, const char *name, void *buf, uint32_t len);

/* All of that file into `fd`, up to `max` bytes. 0, -EFBIG if it's bigger,
 * or another negative error. */
int linuxfiles_copy(const char *path, const char *name, int fd, uint32_t max);

#define LINUXFILES_REPLY_FD 3

/* What a reading process sends on `from`, a file being read, written to `fd`:
 * 0, -EFBIG past `max` bytes, or another negative error. */
int linuxfiles_collect(int from, int fd, uint32_t max);

/* The reading process, once it has become the user: lists `path` under `home`
 * (up to `len` entries) or reads `name` there (up to `len` bytes), writes what
 * it finds to LINUXFILES_REPLY_FD and exits. For lkx-root too. */
void linuxfiles_serve(int list, const char *home, const char *path, const char *name, uint32_t len)
    __attribute__((noreturn));

#endif
