/* LiteConnekt — the shell's side (connekthost.h).
 *
 * Everything lkx-connektd sends is untrusted: it's what the network talks to.
 * Strings are made safe before they're shown or saved, and a device becomes
 * paired only when the user here has said yes to that very device and code.
 *
 * What's kept, /LiteKern/connekt.txt:
 *   enabled yes | no
 *   peer <fingerprint, 64 hex> phone|computer <port> <address, or -> <name>
 *   owner <fingerprint, 64 hex> <the user who paired it> */
#ifdef LKX_CONNEKT

#define _GNU_SOURCE                     /* accept4, struct ucred, memfd_create */
#pragma GCC diagnostic ignored "-Wformat-truncation"   /* names are cut to fit, on purpose */
#include "platform/connekthost.h"
#include "connekt/local.h"
#include "kernel/apps.h"
#include "kernel/desktop.h"
#include "kernel/errno.h"
#include "kernel/fat32.h"
#include "kernel/lockscreen.h"
#include "kernel/machine.h"
#include "kernel/printk.h"
#include "kernel/settings.h"
#include "kernel/storage.h"
#include "kernel/timing.h"
#include "kernel/users.h"
#ifdef LKX_WAYLAND
#include "platform/linuxfiles.h"
#endif

#include <errno.h>          /* Linux's errno; the numbers it shares with the kernel's match */
#include <fcntl.h>
#include <poll.h>
#include <pwd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#define APP_PROGRAM     "apps/connekt/connekt.lkx"  /* the app, and who else may send */
#define FILES_PROGRAM   "apps/files/files.lkx"
#define NO_ANSWER_MS    5000            /* lkx-connektd to take up a file */
#define AGAIN_MS        5000            /* after a no, before that device may ask again */
#define SPARE_BYTES     (1024 * 1024)   /* left free after a file that arrives */
#define SAVED_FILE      "connekt.txt"
#define SAVED_MAX       4096
#define PAIRING_MS      4000            /* the app says "still open" every 2 s at most */
#define UPDATE_MS       1000

static int listener = -1, client = -1;
static uid_t daemon_uid;
static struct ckl_host host;            /* what lkx-connektd should be doing */
static struct ckl_host told;            /* what it was last told */
static int told_any;
static struct ckl_view view;            /* what it last said, made safe */
static uint32_t pairing_seen, updated;
/* Who paired host.peers[i]; "" nobody. */
static char owners[CKL_PEERS][USER_NAME_MAX];
/* 1: files with host.peers[i] are switched off, by their user (the default is on). */
static uint8_t files_off[CKL_PEERS];
/* What the user said yes to: only that may become paired, and theirs. */
static struct { int on; uint32_t serial; uint8_t fp[CK_FINGERPRINT]; char code[8]; char user[USER_NAME_MAX]; }
    approved;
/* The file on its way, or how the last one ended. */
static struct {
    uint32_t serial, size, moved, started;
    int state, incoming;                /* K86_CONNEKT_FILE_* */
    int seen;                           /* lkx-connektd has taken it up */
    uint8_t fp[CK_FINGERPRINT];
    char name[CK_FILE_NAME], device[CK_NAME], user[USER_NAME_MAX], message[96];
    int fd;                             /* what's arriving, once we've said yes; else -1 */
} ft = { .fd = -1 };
static uint32_t sends;
static uint32_t refused;        /* the offer already answered with a no */
static struct { uint8_t fp[CK_FINGERPRINT]; uint32_t until; } said_no;

/* --- strings from outside ------------------------------------------------------------------ */

static void clean_name(char *s, int size)
{
    char out[CK_NAME];
    ck_clean_name(out, s, (size_t)(size < CK_NAME ? size : CK_NAME) - 1);
    memcpy(s, out, strlen(out) + 1);
}

/* Digits and dots only ("" if it's anything else): it goes in the saved file. */
static void clean_address(char *s, int size)
{
    s[size - 1] = '\0';
    if (strspn(s, "0123456789.") != strlen(s) || strlen(s) > 15)
        s[0] = '\0';
}

static void clean_view(struct ckl_view *v)
{
    if (v->nfound > CKL_FOUND)
        v->nfound = CKL_FOUND;
    if (v->nlinks > CKL_PEERS)
        v->nlinks = CKL_PEERS;
    clean_address(v->address, sizeof(v->address));
    for (int i = 0; i < CKL_FOUND; i++) {
        clean_name(v->found[i].name, sizeof(v->found[i].name));
        clean_address(v->found[i].address, sizeof(v->found[i].address));
    }
    for (int i = 0; i < CKL_PEERS; i++) {
        clean_name(v->links[i].name, sizeof(v->links[i].name));
        clean_address(v->links[i].address, sizeof(v->links[i].address));
        if (v->links[i].battery < -1 || v->links[i].battery > 100)
            v->links[i].battery = -1;
    }
    struct ckl_pair *p = &v->pair;
    clean_name(p->name, sizeof(p->name));
    clean_address(p->address, sizeof(p->address));
    struct ckl_transfer *f = &v->file;
    char file_name[CK_FILE_NAME];
    ck_clean_file_name(file_name, f->name, sizeof(f->name) - 1);
    memcpy(f->name, file_name, sizeof(f->name));
    if (f->state > CKL_FILE_FAILED || f->size > CK_FILE_MAX)
        f->state = CKL_FILE_NONE;
    if (f->why >= CK_FILE_WHYS)
        f->why = CK_FILE_CANCELLED;
    if (f->moved > f->size)
        f->moved = f->size;
    p->code[sizeof(p->code) - 1] = '\0';
    if (strlen(p->code) != 6 || strspn(p->code, "0123456789") != 6)
        p->code[0] = '\0';
    p->message[sizeof(p->message) - 1] = '\0';
    for (char *m = p->message; *m; m++)
        if (*m < ' ' || *m > '~')
            *m = '?';
    if (p->state > CKL_PAIR_FAILED || (p->state == CKL_PAIR_CODE && !p->code[0]))
        p->state = CKL_PAIR_NONE;
}

/* --- what's kept ---------------------------------------------------------------------------- */

static int peer_at(const uint8_t *fp)
{
    for (int i = 0; i < host.npeers; i++)
        if (!memcmp(host.peers[i].fingerprint, fp, CK_FINGERPRINT))
            return i;
    return -1;
}

static void save(void)
{
    static char text[SAVED_MAX];
    int n = snprintf(text, sizeof(text), "enabled %s\n", host.enabled ? "yes" : "no");
    for (int i = 0; i < host.npeers; i++) {
        const struct ckl_peer *p = &host.peers[i];
        n += snprintf(text + n, sizeof(text) - (size_t)n, "peer ");
        for (int k = 0; k < CK_FINGERPRINT; k++)
            n += snprintf(text + n, sizeof(text) - (size_t)n, "%02x", p->fingerprint[k]);
        n += snprintf(text + n, sizeof(text) - (size_t)n, " %s %u %s %s\n",
                      p->kind == CK_KIND_PHONE ? "phone" : "computer", p->port,
                      p->address[0] ? p->address : "-", p->name);
        if (files_off[i]) {
            n += snprintf(text + n, sizeof(text) - (size_t)n, "files ");
            for (int k = 0; k < CK_FINGERPRINT; k++)
                n += snprintf(text + n, sizeof(text) - (size_t)n, "%02x", p->fingerprint[k]);
            n += snprintf(text + n, sizeof(text) - (size_t)n, " off\n");
        }
        if (!owners[i][0])
            continue;
        n += snprintf(text + n, sizeof(text) - (size_t)n, "owner ");
        for (int k = 0; k < CK_FINGERPRINT; k++)
            n += snprintf(text + n, sizeof(text) - (size_t)n, "%02x", p->fingerprint[k]);
        n += snprintf(text + n, sizeof(text) - (size_t)n, " %s\n", owners[i]);
    }
    int err = settings_write_file(SAVED_FILE, text, (uint32_t)n);
    if (err)
        kprintf("connekt: not saved (%s)\n", errno_name(err));
}

static int hex_digit(char c)
{
    return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
}

static int fingerprint_of(const char *hex, uint8_t *out)
{
    if (strlen(hex) != 2 * CK_FINGERPRINT)
        return -1;
    for (int i = 0; i < CK_FINGERPRINT; i++) {
        int a = hex_digit(hex[2 * i]), b = hex_digit(hex[2 * i + 1]);
        if (a < 0 || b < 0)
            return -1;
        out[i] = (uint8_t)(a << 4 | b);
    }
    return 0;
}

static void load(void)
{
    static char text[SAVED_MAX + 1];
    int n = settings_read_file(SAVED_FILE, text, SAVED_MAX);
    if (n < 0)
        return;
    text[n] = '\0';
    for (char *line = strtok(text, "\n"); line; line = strtok(NULL, "\n")) {
        if (!strcmp(line, "enabled yes")) {
            host.enabled = 1;
            continue;
        }
        char hex[65], kind[9], address[16];
        unsigned port;
        int name_at = 0;
        if (sscanf(line, "owner %64s %n", hex, &name_at) == 1 && name_at) {
            uint8_t fp[CK_FINGERPRINT];
            int at = fingerprint_of(hex, fp) ? -1 : peer_at(fp);
            if (at >= 0 && strlen(line + name_at) < USER_NAME_MAX)
                strcpy(owners[at], line + name_at);
            continue;
        }
        if (sscanf(line, "files %64s off", hex) == 1 && !strcmp(line + strlen(line) - 4, " off")) {
            uint8_t fp[CK_FINGERPRINT];
            int at = fingerprint_of(hex, fp) ? -1 : peer_at(fp);
            if (at >= 0)
                files_off[at] = 1;
            continue;
        }
        name_at = 0;
        if (sscanf(line, "peer %64s %8s %u %15s %n", hex, kind, &port, address, &name_at) != 4 ||
            !name_at || port > 65535 || host.npeers == CKL_PEERS)
            continue;
        struct ckl_peer p;
        memset(&p, 0, sizeof(p));
        if (fingerprint_of(hex, p.fingerprint) || peer_at(p.fingerprint) >= 0)
            continue;
        p.kind = !strcmp(kind, "phone") ? CK_KIND_PHONE : CK_KIND_COMPUTER;
        p.port = (uint16_t)port;
        if (strcmp(address, "-"))
            memcpy(p.address, address, strlen(address));
        clean_address(p.address, sizeof(p.address));
        ck_clean_name(p.name, line + name_at, strlen(line + name_at));
        host.peers[host.npeers++] = p;
    }
}

/* --- talking to lkx-connektd ------------------------------------------------------------------ */

static int file_active(void);
static void file_over(int state, const char *message);

static void lost(void)
{
    if (client < 0)
        return;
    close(client);
    client = -1;
    told_any = 0;
    memset(&view, 0, sizeof(view));
    approved.on = 0;
    kprintf("connekt: lkx-connektd has gone\n");
    if (file_active())
        file_over(K86_CONNEKT_FILE_FAILED, "The connection was lost.");
    /* Another one numbers what arrives from the start again: its first offer
     * mustn't be taken for one already dealt with. */
    if (ft.incoming)
        ft.serial = 0;
    refused = 0;
}

static void post(const struct ckl_msg *m)
{
    if (client >= 0 && send(client, m, ckl_size(m->type), MSG_DONTWAIT | MSG_NOSIGNAL) !=
                           (ssize_t)ckl_size(m->type))
        lost();
}

/* May files go to and come from host.peers[i] now? Only while the user who
 * paired it is logged in, with the screen unlocked. */
static int may_share(int i)
{
    const struct user *u = users_get(users_current());
    return i >= 0 && u && owners[i][0] && !strcmp(owners[i], u->name) && !files_off[i] && !lockscreen_active();
}

static void update_shares(void)
{
    for (int i = 0; i < host.npeers; i++)
        host.peers[i].files = (uint8_t)may_share(i);
}

/* Tell it how things should be, if that has changed. */
static void tell(void)
{
    update_shares();
    if (client < 0 || (told_any && !memcmp(&told, &host, sizeof(host))))
        return;
    static struct ckl_msg m;
    m.type = CKL_HOST;
    m.u.host = host;
    told = host;
    told_any = 1;
    post(&m);
}

/* What's about this machine now. */
static void refresh(void)
{
    struct k86_machine machine;
    machine_status(&machine);
    host.battery = (int8_t)(machine.battery < 0 || machine.battery > 100 ? -1 : machine.battery);
    host.charging = (uint8_t)(machine.battery < 0 ? 0 : machine.charging);
    host.locked = lockscreen_active() != 0;
}

static void pairing_close(const char *why)
{
    if (!host.pairing)
        return;
    host.pairing = 0;
    approved.on = 0;
    kprintf("connekt: pairing closed (%s)\n", why);
    tell();
}

static void add_peer(const struct ckl_pair *p)
{
    int at = peer_at(p->fingerprint);
    if (at < 0) {
        if (host.npeers == CKL_PEERS) {
            kprintf("connekt: no room for another device\n");
            return;
        }
        at = host.npeers++;
    }
    struct ckl_peer *peer = &host.peers[at];
    memset(peer, 0, sizeof(*peer));
    memcpy(peer->fingerprint, p->fingerprint, CK_FINGERPRINT);
    memcpy(peer->name, p->name, CK_NAME);
    memcpy(peer->address, p->address, CKL_ADDRESS);
    peer->kind = p->kind == CK_KIND_PHONE ? CK_KIND_PHONE : CK_KIND_COMPUTER;
    peer->port = p->port;
    memcpy(owners[at], approved.user, USER_NAME_MAX);
    files_off[at] = 0;                  /* a new pairing starts as the user left nothing off */
    kprintf("connekt: paired with %s (%s's)\n", peer->name, owners[at]);
    save();
    tell();
}

/* --- files ------------------------------------------------------------------------------------ */

static int file_active(void)
{
    return ft.state >= K86_CONNEKT_FILE_WAITING && ft.state <= K86_CONNEKT_FILE_RECEIVING;
}

static void file_over(int state, const char *message)
{
    ft.state = state;
    snprintf(ft.message, sizeof(ft.message), "%s", message);
    if (ft.fd >= 0)
        close(ft.fd);
    ft.fd = -1;
    kprintf("connekt: %s \"%s\": %s\n", ft.incoming ? "receiving" : "sending", ft.name, message);
}

/* What to tell the user about a transfer that didn't happen. */
static void file_failed(int why)
{
    char text[96];
    const char *s = text, *other = ft.device;
    switch (why) {
    case CK_FILE_DECLINED:
        snprintf(text, sizeof(text), "%s said no.", ft.incoming ? "You" : other);
        break;
    case CK_FILE_NOT_ALLOWED: s = "Files aren't shared now: locked, or another user."; break;
    case CK_FILE_BUSY:        s = "Another file was already on its way."; break;
    case CK_FILE_TOO_BIG:     s = "It's over 64 MB."; break;
    case CK_FILE_NO_SPACE:
        snprintf(text, sizeof(text), "There isn't room for it on %s.", ft.incoming ? "this computer" : other);
        break;
    case CK_FILE_NOT_SAVED:   s = "It couldn't be saved."; break;
    case CK_FILE_DAMAGED:     s = "It arrived damaged, and wasn't kept."; break;
    case CK_FILE_TIMEOUT:     s = "It took too long."; break;
    case CK_FILE_LOST:        s = "The connection was lost."; break;
    default:                  s = "Cancelled."; break;
    }
    file_over(K86_CONNEKT_FILE_FAILED, s);
}

static void verdict(int type, uint32_t serial, int why, int fd)
{
    static struct ckl_msg m;
    memset(&m, 0, sizeof(m));
    m.type = (uint32_t)type;
    m.u.verdict.serial = serial;
    m.u.verdict.why = (uint8_t)why;
    if (client >= 0 && ckl_send_message(client, &m, fd, MSG_DONTWAIT))
        lost();
}

static struct fat_volume *litekern_disk(void)
{
    int v = settings_boot_volume();
    struct storage *s = v < 0 ? 0 : storage_get(v);
    return s && s->supported ? &s->fat : 0;
}

static int same_word(const char *a, const char *b)
{
    for (; *a && *b; a++, b++)
        if ((*a | 32) != (*b | 32))
            return 0;
    return !*a && !*b;
}

/* The file `name` in `folder` of LiteKern X's disk, if the one logged in may
 * share it. settings_private() isn't enough: it lets an admin see everything.
 * What's refused is judged by the names found on the disk, not by the ones
 * asked for. */
static int shareable(const char *folder, const char *name, struct fat_volume *v, struct fat_entry *out)
{
    const struct user *me = users_get(users_current());
    uint32_t dir = fat_root(v);
    int depth = 0, homes = 0;
    if (folder[0] != '/' || !me)
        return -EACCES;
    for (const char *p = folder + 1; *p;) {
        char part[K86_NAME_MAX];
        size_t n = strcspn(p, "/");
        if (!n || n >= sizeof(part))
            return -EACCES;
        memcpy(part, p, n);
        part[n] = '\0';
        p += n + (p[n] == '/');
        struct fat_entry e;
        int err = !strcmp(part, ".") || !strcmp(part, "..") ? -EACCES : fat_find(v, dir, part, &e);
        if (!err && !e.is_dir)
            err = -ENOENT;
        if (err)
            return err;
        if (!depth && same_word(e.name, "LiteKern"))
            return -EACCES;             /* the system's own: passwords, pairings */
        if (!depth)
            homes = same_word(e.name, "Users");
        if (depth == 1 && homes && !same_word(e.name, me->name))
            return -EACCES;             /* someone else's */
        dir = e.cluster;
        depth++;
    }
    int err = fat_find(v, dir, name, out);
    if (err)
        return err;
    size_t n = strlen(out->name);
    if (out->is_dir || (homes && depth < 2) || (n >= 8 && same_word(out->name + n - 8, ".session")))
        return -EACCES;                 /* (.session: an app's sign-in) */
    return 0;
}

/* A memory file nobody can resize once it's made. */
static int memory_file(void)
{
    return memfd_create("lkx-connekt", MFD_CLOEXEC | MFD_ALLOW_SEALING);
}

static int copy_out(int vol, const char *folder, const char *name, int fd)
{
#ifdef LKX_WAYLAND
    if (vol == storage_count())         /* their Linux files, read as them */
        return linuxfiles_copy(folder, name, fd, CK_FILE_MAX);
#endif
    struct fat_volume *v = litekern_disk();
    struct fat_entry e;
    if (!v || vol != settings_boot_volume())
        return -EACCES;                 /* other disks aren't anyone's own */
    int err = shareable(folder, name, v, &e);
    if (err)
        return err;
    if (e.size > CK_FILE_MAX)
        return -EFBIG;
    static uint8_t piece[65536];
    for (uint32_t at = 0; at < e.size;) {
        uint32_t want = e.size - at < sizeof(piece) ? e.size - at : sizeof(piece);
        int got = fat_read(v, &e, at, piece, want);
        if (got <= 0 || write(fd, piece, (size_t)got) != got)
            return -EIO;
        at += (uint32_t)got;
    }
    return 0;
}

static int file_send(const struct k86_connekt *c)
{
    static const uint8_t none[CK_FINGERPRINT];
    int at = -1;
    if (memcmp(c->id, none, sizeof(none))) {
        at = peer_at(c->id);
    } else {                            /* the first that can: a phone if there is one */
        for (int pass = 0; pass < 2 && at < 0; pass++)
            for (int i = 0; i < host.npeers && at < 0; i++)
                if (may_share(i) && (pass || host.peers[i].kind == CK_KIND_PHONE))
                    for (int k = 0; k < view.nlinks; k++)
                        if (view.links[k].takes_files &&
                            !memcmp(view.links[k].fingerprint, host.peers[i].fingerprint, CK_FINGERPRINT))
                            at = i;
    }
    int linked = 0;
    for (int k = 0; at >= 0 && k < view.nlinks; k++)
        linked |= view.links[k].takes_files &&
                  !memcmp(view.links[k].fingerprint, host.peers[at].fingerprint, CK_FINGERPRINT);
    if (!host.enabled || client < 0 || !linked)
        return -ENODEV;
    if (!may_share(at))
        return -EACCES;
    if (file_active())
        return -EBUSY;
    char folder[sizeof(c->folder)], name[sizeof(c->file)];
    memcpy(folder, c->folder, sizeof(folder));
    memcpy(name, c->file, sizeof(name));
    folder[sizeof(folder) - 1] = name[sizeof(name) - 1] = '\0';
    int fd = memory_file();
    if (fd < 0)
        return -ENOMEM;
    int err = copy_out(c->vol, folder, name, fd);
    off_t size = err ? 0 : lseek(fd, 0, SEEK_END);
    if (!err && (size < 0 || size > (off_t)CK_FILE_MAX))
        err = -EFBIG;
    if (!err && fcntl(fd, F_ADD_SEALS, F_SEAL_SHRINK | F_SEAL_GROW | F_SEAL_WRITE | F_SEAL_SEAL))
        err = -EIO;
    if (err) {
        kprintf("connekt: not sending \"%s\" (%d)\n", name, err);
        close(fd);
        return err;
    }
    static struct ckl_msg m;
    memset(&m, 0, sizeof(m));
    m.type = CKL_SEND;
    sends = (sends + 1) & 0x7fffffffu;
    if (!sends)
        sends = 1;
    m.u.send.serial = sends;
    m.u.send.size = (uint32_t)size;
    memcpy(m.u.send.fingerprint, host.peers[at].fingerprint, CK_FINGERPRINT);
    ck_clean_file_name(m.u.send.name, name, strlen(name));

    memset(&ft, 0, sizeof(ft));
    ft.fd = -1;
    ft.serial = sends;
    ft.size = (uint32_t)size;
    ft.state = K86_CONNEKT_FILE_WAITING;
    ft.started = uptime_ms();
    memcpy(ft.fp, host.peers[at].fingerprint, CK_FINGERPRINT);
    memcpy(ft.name, m.u.send.name, sizeof(ft.name));
    memcpy(ft.device, host.peers[at].name, sizeof(ft.device));
    kprintf("connekt: sending \"%s\" (%u bytes) to %s\n", ft.name, ft.size, ft.device);
    tell();                             /* that it may be sent must arrive first */
    if (client >= 0 && ckl_send_message(client, &m, fd, MSG_DONTWAIT))
        lost();
    close(fd);
    return 0;
}

#ifdef LKX_GO
/* LiteKern Go: a notification, which opens the app when tapped. A phone in
 * someone's hands, in a game, shouldn't have a window thrown over it. */
static void notify_offer(void)
{
    for (int i = 0; i < builtin_app_count; i++)
        if (builtin_apps[i].lkx && !strcmp(builtin_apps[i].lkx, APP_PROGRAM)) {
            char title[CK_NAME + 16];
            snprintf(title, sizeof(title), "File from %s", ft.device);
            desktop_notify(&builtin_apps[i], title, ft.name);
            return;
        }
}
#endif

/* Another device offers a file: ask the user, if it may come at all. */
static void file_offered(const struct ckl_transfer *f)
{
    int at = peer_at(f->fingerprint), why = CK_FILE_OK;
    if (at < 0 || !may_share(at))
        why = CK_FILE_NOT_ALLOWED;
    else if (file_active())
        why = CK_FILE_BUSY;
    else if (!memcmp(said_no.fp, f->fingerprint, CK_FINGERPRINT) && (int32_t)(uptime_ms() - said_no.until) < 0)
        why = CK_FILE_DECLINED;
    if (why) {
        kprintf("connekt: refused a file (%d)\n", why);
        verdict(CKL_TAKE, f->serial, why, -1);
        return;
    }
    memset(&ft, 0, sizeof(ft));
    ft.fd = -1;
    ft.serial = f->serial;
    ft.size = f->size;
    ft.incoming = 1;
    ft.seen = 1;
    ft.state = K86_CONNEKT_FILE_ASKING;
    memcpy(ft.fp, f->fingerprint, CK_FINGERPRINT);
    memcpy(ft.name, f->name, sizeof(ft.name));
    memcpy(ft.device, host.peers[at].name, sizeof(ft.device));
    memcpy(ft.user, owners[at], sizeof(ft.user));
    kprintf("connekt: %s offers \"%s\" (%u bytes)\n", ft.device, ft.name, ft.size);
    struct fat_volume *v = litekern_disk();
    if (!v || fat_free_bytes(v) < (uint64_t)ft.size + SPARE_BYTES) {
        verdict(CKL_TAKE, ft.serial, CK_FILE_NO_SPACE, -1);
        file_failed(CK_FILE_NO_SPACE);
    }
#ifdef LKX_GO
    notify_offer();
#else
    desktop_show_app(APP_PROGRAM);
#endif
}

static int file_take(const struct k86_connekt *c, int yes)
{
    if (ft.state != K86_CONNEKT_FILE_ASKING || c->serial != ft.serial)
        return -EINVAL;
    if (!yes) {
        memcpy(said_no.fp, ft.fp, CK_FINGERPRINT);
        said_no.until = uptime_ms() + AGAIN_MS;
        verdict(CKL_TAKE, ft.serial, CK_FILE_DECLINED, -1);
        file_failed(CK_FILE_DECLINED);
        return 0;
    }
    if (!may_share(peer_at(ft.fp)))
        return -EACCES;
    int fd = memory_file();
    if (fd < 0 || ftruncate(fd, (off_t)ft.size) ||
        fcntl(fd, F_ADD_SEALS, F_SEAL_SHRINK | F_SEAL_GROW | F_SEAL_SEAL)) {
        if (fd >= 0)
            close(fd);
        verdict(CKL_TAKE, ft.serial, CK_FILE_NOT_SAVED, -1);
        file_failed(CK_FILE_NOT_SAVED);
        return -ENOMEM;
    }
    ft.fd = fd;
    ft.state = K86_CONNEKT_FILE_RECEIVING;
    kprintf("connekt: the user took \"%s\"\n", ft.name);
    verdict(CKL_TAKE, ft.serial, CK_FILE_OK, fd);
    return 0;
}

/* `name`, or "name (2).ext" and so on: whichever isn't taken in `dir`. */
static int free_name(struct fat_volume *v, uint32_t dir, const char *name, char out[CK_FILE_NAME])
{
    const char *dot = strrchr(name, '.');
    if (!dot || dot == name || strlen(dot) > 12)
        dot = name + strlen(name);
    for (int n = 1; n < 100; n++) {
        char number[8] = "";
        if (n > 1)
            snprintf(number, sizeof(number), " (%d)", n);
        int stem = (int)(dot - name), room = CK_FILE_NAME - 1 - (int)strlen(number) - (int)strlen(dot);
        snprintf(out, CK_FILE_NAME, "%.*s%s%s", stem < room ? stem : room, name, number, dot);
        struct fat_entry e;
        int err = fat_find(v, dir, out, &e);
        if (err == -ENOENT)
            return 0;
        if (err)
            return err;
    }
    return -EEXIST;
}

static int folder_in(struct fat_volume *v, uint32_t *dir, const char *name)
{
    struct fat_entry e;
    int err = fat_find(v, *dir, name, &e);
    if (err == -ENOENT)
        err = fat_create(v, *dir, name, 1, &e);
    if (!err && !e.is_dir)
        err = -EINVAL;
    if (!err)
        *dir = e.cluster;
    return err;
}

/* What arrived, into Documents/Received in the home folder of the user who
 * said yes. Never over a file that's there. *saved: the name it got. */
static int save_arrived(char saved[CK_FILE_NAME])
{
    const struct user *u = users_get(users_current());
    struct fat_volume *v = litekern_disk();
    char home[K86_PATH_MAX];
    if (!u || strcmp(u->name, ft.user) || !may_share(peer_at(ft.fp)))
        return CK_FILE_NOT_ALLOWED;
    if (!v || settings_home(home, sizeof(home)))
        return CK_FILE_NOT_SAVED;
    uint32_t dir = fat_root(v);
    int err = 0;
    for (char *part = strtok(home, "/"); part && !err; part = strtok(NULL, "/"))
        err = folder_in(v, &dir, part);
    if (!err)
        err = folder_in(v, &dir, "Documents");
    if (!err)
        err = folder_in(v, &dir, "Received");
    uint8_t *data = err ? 0 : malloc(ft.size ? ft.size : 1);
    if (!err && (!data || (ft.size && pread(ft.fd, data, ft.size, 0) != (ssize_t)ft.size)))
        err = -EIO;
    struct fat_entry e;
    const char *name = fat_bad_name(ft.name) ? "file" : ft.name;
    if (!err)
        err = free_name(v, dir, name, saved);
    if (!err)
        err = fat_create(v, dir, saved, 0, &e);
    if (!err && ft.size && (err = fat_write(v, &e, data, ft.size)))
        fat_delete(v, &e);              /* no half files */
    free(data);
    if (err)
        kprintf("connekt: not saved (%d)\n", err);
    return !err ? CK_FILE_OK : err == -ENOSPC ? CK_FILE_NO_SPACE : CK_FILE_NOT_SAVED;
}

/* What lkx-connektd says of the transfer. */
static void file_heard(const struct ckl_transfer *f)
{
    if (f->state == CKL_FILE_NONE)
        return;
    if (f->incoming && f->state == CKL_FILE_ASKING && (f->serial & CKL_INCOMING) && f->serial != ft.serial) {
        if (f->serial != refused) {
            uint32_t before = ft.serial;
            file_offered(f);
            if (ft.serial == before)
                refused = f->serial;    /* answered already: views repeat it */
        }
        return;
    }
    if (!file_active() || f->serial != ft.serial || !f->incoming != !ft.incoming) {
        /* Ours not taken up, and another in its place: that one came first. */
        if (file_active() && !ft.incoming && !ft.seen && f->serial != ft.serial &&
            f->state < CKL_FILE_DONE)
            file_failed(CK_FILE_BUSY);
        return;
    }
    ft.seen = 1;
    ft.moved = f->moved > ft.size ? ft.size : f->moved;
    if (f->state == CKL_FILE_FAILED) {
        file_failed(f->why);
    } else if (!ft.incoming) {
        char text[96];
        if (f->state == CKL_FILE_DONE) {
            ft.moved = ft.size;
            snprintf(text, sizeof(text), "Sent to %s.", ft.device);
            file_over(K86_CONNEKT_FILE_DONE, text);
        } else {
            ft.state = f->state == CKL_FILE_OFFERED ? K86_CONNEKT_FILE_WAITING
                     : f->state == CKL_FILE_SENDING ? K86_CONNEKT_FILE_SENDING : K86_CONNEKT_FILE_FINISHING;
        }
    } else if (f->state == CKL_FILE_ARRIVED && ft.fd >= 0) {
        char saved[CK_FILE_NAME];
        ft.moved = ft.size;
        int why = save_arrived(saved);
        verdict(CKL_SAVED, ft.serial, why, -1);
        if (why) {
            file_failed(why);
        } else {
            memcpy(ft.name, saved, sizeof(ft.name));
            file_over(K86_CONNEKT_FILE_DONE, "Saved in Documents/Received.");
        }
    }
}

/* Locked, logged out or forgotten: a transfer under way ends. */
static void file_check(void)
{
    if (!file_active())
        return;
    if (!may_share(peer_at(ft.fp))) {
        verdict(CKL_CANCEL, ft.serial, CK_FILE_NOT_ALLOWED, -1);
        if (file_active())
            file_failed(CK_FILE_NOT_ALLOWED);
    } else if (!ft.seen && uptime_ms() - ft.started > NO_ANSWER_MS) {
        file_failed(CK_FILE_BUSY);
    }
}

void connekthost_user_renamed(const char *old_name, const char *new_name)
{
    int changed = 0;
    for (int i = 0; i < host.npeers; i++)
        if (!strcmp(owners[i], old_name)) {
            snprintf(owners[i], USER_NAME_MAX, "%s", new_name);
            changed = 1;
        }
    if (changed)
        save();
}

void connekthost_user_removed(const char *name)
{
    int changed = 0;
    for (int i = 0; i < host.npeers; i++)
        if (!strcmp(owners[i], name)) {
            memset(owners[i], 0, USER_NAME_MAX);
            changed = 1;
        }
    if (changed)
        save();
}

static int was_connected(const struct ckl_view *v, const uint8_t *fp)
{
    for (int i = 0; i < v->nlinks; i++)
        if (!memcmp(v->links[i].fingerprint, fp, CK_FINGERPRINT))
            return 1;
    return 0;
}

static void heard(struct ckl_view *v)
{
    clean_view(v);
    if (v->pair.state != view.pair.state || v->pair.serial != view.pair.serial) {
        static const char *const state[] = { "none", "connecting", "code", "waiting", "done", "failed" };
        kprintf("connekt: pairing %s%s%s%s%s\n", state[v->pair.state], v->pair.name[0] ? " with " : "",
                v->pair.name, v->pair.state == CKL_PAIR_FAILED ? ": " : "",
                v->pair.state == CKL_PAIR_FAILED ? v->pair.message : "");
    }
    if (v->pair.state == CKL_PAIR_DONE && approved.on && v->pair.serial == approved.serial &&
        !memcmp(v->pair.fingerprint, approved.fp, CK_FINGERPRINT)) {
        approved.on = 0;
        add_peer(&v->pair);
    }
    int changed = 0;
    for (int i = 0; i < v->nlinks; i++) {
        const struct ckl_link *l = &v->links[i];
        int at = peer_at(l->fingerprint);
        if (at < 0)
            continue;
        if (!was_connected(&view, l->fingerprint))
            kprintf("connekt: %s connected\n", host.peers[at].name);
        /* Where it is now, for next time. */
        struct ckl_peer *p = &host.peers[at];
        if (l->address[0] && l->port && (strcmp(p->address, l->address) || p->port != l->port)) {
            memcpy(p->address, l->address, CKL_ADDRESS);
            p->port = l->port;
            changed = 1;
        }
    }
    for (int i = 0; i < view.nlinks; i++)
        if (!was_connected(v, view.links[i].fingerprint))
            kprintf("connekt: %s disconnected\n", view.links[i].name);
    view = *v;
    file_heard(&v->file);
    if (changed) {
        save();
        tell();
    }
}

/* Only lkx-connektd's account, or the shell's own (the tests). */
static int allowed(int fd)
{
    struct ucred who;
    socklen_t n = sizeof(who);
    return !getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &who, &n) && n == sizeof(who) &&
           (who.uid == daemon_uid || who.uid == geteuid());
}

void connekthost_init(void)
{
    const char *path = getenv("LKX_CONNEKT_SOCKET");
    daemon_uid = geteuid();
    const char *user = getenv("LKX_CONNEKT_USER");
    struct passwd *pw = user ? getpwnam(user) : NULL;
    if (pw)
        daemon_uid = pw->pw_uid;
    else if (user)
        kprintf("connekt: no account %s\n", user);
    const char *number = getenv("LKX_CONNEKT_UID");         /* or by number, with no passwd entry */
    if (number && *number)
        daemon_uid = (uid_t)strtoul(number, NULL, 10);

    host.version = CKL_VERSION;
#ifdef LKX_GO
    host.kind = CK_KIND_PHONE;
    const char *name = getenv("LKX_CONNEKT_NAME");
    if (!name)
        name = "LiteKern Go";
#else
    host.kind = CK_KIND_COMPUTER;
    const char *name = getenv("LKX_CONNEKT_NAME");
    if (!name)
        name = "LiteKern X";
#endif
    ck_clean_name(host.name, name, strlen(name));
    load();
    if (!path) {
        kprintf("connekt: unavailable (no LKX_CONNEKT_SOCKET)\n");
        return;
    }
    struct sockaddr_un a = { .sun_family = AF_UNIX };
    if (strlen(path) >= sizeof(a.sun_path)) {
        kprintf("connekt: the socket's path is too long\n");
        return;
    }
    strcpy(a.sun_path, path);
    unlink(path);
    int fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    /* Anyone may knock; who is let in is checked as they arrive. */
    if (fd < 0 || bind(fd, (struct sockaddr *)&a, sizeof(a)) || chmod(path, 0666) || listen(fd, 4)) {
        kprintf("connekt: can't listen at %s\n", path);
        if (fd >= 0)
            close(fd);
        return;
    }
    listener = fd;
    kprintf("connekt: ready, %s, %u paired\n", host.enabled ? "on" : "off", host.npeers);
}

int connekthost_fds(struct pollfd *out, int max)
{
    int n = 0;
    if (listener >= 0 && n < max)
        out[n++] = (struct pollfd){ listener, POLLIN, 0 };
    if (client >= 0 && n < max)
        out[n++] = (struct pollfd){ client, POLLIN, 0 };
    return n;
}

void connekthost_poll(void)
{
    if (listener < 0)
        return;
    int fd;
    while ((fd = accept4(listener, NULL, NULL, SOCK_NONBLOCK | SOCK_CLOEXEC)) >= 0) {
        if (!allowed(fd)) {
            kprintf("connekt: refused a program under another account\n");
            close(fd);
            continue;
        }
        lost();
        client = fd;
        kprintf("connekt: lkx-connektd is here\n");
    }
    for (int i = 0; i < 16 && client >= 0; i++) {
        static struct ckl_msg m;
        ssize_t n = recv(client, &m, sizeof(m), MSG_DONTWAIT | MSG_TRUNC);
        if (n < 0 && (errno == EAGAIN || errno == EINTR))
            break;
        if (n != (ssize_t)ckl_size(CKL_VIEW) || m.type != CKL_VIEW || m.u.view.version != CKL_VERSION)
            lost();
        else
            heard(&m.u.view);
    }
    file_check();
    uint32_t now = uptime_ms();
    if (host.pairing && lockscreen_active())
        pairing_close("the screen is locked");
    else if (host.pairing && now - pairing_seen > PAIRING_MS)
        pairing_close("its screen has gone");
    if (!updated || now - updated >= UPDATE_MS) {
        updated = now ? now : 1;
        refresh();
    }
    tell();
}

/* --- the app's calls -------------------------------------------------------------------------- */

static int may_change(void)
{
    const struct user *u = users_get(users_current());
    return u && u->admin && !lockscreen_active();
}

static void address_text(char *out, size_t room, const char *ip, uint16_t port)
{
    if (ip[0] && port)
        snprintf(out, room, "%s:%u", ip, port);
    else
        out[0] = '\0';
}

static void status(struct k86_connekt *c, int is_app)
{
    memset((char *)c + offsetof(struct k86_connekt, available), 0,
           sizeof(*c) - offsetof(struct k86_connekt, available));
    memset(c->code, 0, sizeof(c->code));
    int change = may_change() && is_app;
    c->available = client >= 0;
    c->enabled = host.enabled;
    c->may_change = change;
    c->listening = view.listening;
    memcpy(c->name, host.name, sizeof(c->name));
    address_text(c->own_address, sizeof(c->own_address), view.address, view.port);
    /* A code and who's nearby are for whoever may act on them. */
    if (change && host.pairing) {
        c->pair_state = view.pair.state;
        if (view.pair.state == CKL_PAIR_CODE || view.pair.state == CKL_PAIR_WAITING)
            memcpy(c->code, view.pair.code, sizeof(c->code));
        memcpy(c->pair_id, view.pair.fingerprint, sizeof(c->pair_id));
        memcpy(c->pair_name, view.pair.name, sizeof(c->pair_name));
        memcpy(c->pair_message, view.pair.message, sizeof(c->pair_message));
        for (int i = 0; i < view.nfound && i < K86_CONNEKT_DEVICES; i++) {
            struct k86_connekt_device *d = &c->found[c->nfound++];
            memcpy(d->id, view.found[i].fingerprint, sizeof(d->id));
            memcpy(d->name, view.found[i].name, sizeof(d->name));
            address_text(d->address, sizeof(d->address), view.found[i].address, view.found[i].port);
            d->phone = view.found[i].kind == CK_KIND_PHONE;
            d->battery = -1;
        }
    }
    for (int i = 0; i < host.npeers && i < K86_CONNEKT_DEVICES; i++) {
        const struct ckl_peer *p = &host.peers[i];
        struct k86_connekt_device *d = &c->devices[c->ndevices++];
        memcpy(d->id, p->fingerprint, sizeof(d->id));
        memcpy(d->name, p->name, sizeof(d->name));
        address_text(d->address, sizeof(d->address), p->address, p->port);
        d->phone = p->kind == CK_KIND_PHONE;
        d->battery = -1;
        const struct user *u = users_get(users_current());
        d->mine = u && owners[i][0] && !strcmp(owners[i], u->name);
        d->unowned = !owners[i][0];
        d->shared = !files_off[i];
        for (int k = 0; k < view.nlinks && host.enabled; k++)
            if (!memcmp(view.links[k].fingerprint, p->fingerprint, CK_FINGERPRINT)) {
                d->connected = 1;
                d->battery = view.links[k].battery;
                d->charging = view.links[k].charging;
                d->locked = view.links[k].locked;
                d->files = may_share(i) && view.links[k].takes_files;
            }
    }
    /* A file's name is for its user alone. */
    const struct user *u = users_get(users_current());
    int at = peer_at(ft.fp);
    if (ft.state != K86_CONNEKT_FILE_NONE && u && !lockscreen_active() &&
        (ft.incoming ? !strcmp(ft.user, u->name) : at >= 0 && !strcmp(owners[at], u->name))) {
        c->file_state = ft.state;
        c->file_incoming = ft.incoming;
        c->file_serial = ft.serial;
        c->file_size = ft.size;
        c->file_moved = ft.moved;
        memcpy(c->file_name, ft.name, sizeof(ft.name));
        memcpy(c->file_device, ft.device, sizeof(ft.device));
        memcpy(c->file_message, ft.message, sizeof(ft.message));
    }
}

static int dial(const char *address)
{
    static struct ckl_msg m;
    memset(&m, 0, sizeof(m));
    m.type = CKL_DIAL;
    char text[K86_CONNEKT_ADDRESS];
    memcpy(text, address, sizeof(text));
    text[sizeof(text) - 1] = '\0';
    unsigned port = CK_PORT;
    char *colon = strchr(text, ':');
    if (colon) {
        *colon = '\0';
        char *end;
        port = (unsigned)strtoul(colon + 1, &end, 10);
        if (*end || !port || port > 65535)
            return -EINVAL;
    }
    unsigned a, b, c, d;
    char extra;
    if (sscanf(text, "%3u.%3u.%3u.%3u%c", &a, &b, &c, &d, &extra) != 4 || a > 255 || b > 255 || c > 255 || d > 255)
        return -EINVAL;
    snprintf(m.u.dial.address, sizeof(m.u.dial.address), "%u.%u.%u.%u", a, b, c, d);
    m.u.dial.port = (uint16_t)port;
    approved.on = 0;
    post(&m);
    return 0;
}

static int answer(const struct k86_connekt *c, int yes)
{
    if (!host.pairing || view.pair.state != CKL_PAIR_CODE)
        return -EINVAL;
    static struct ckl_msg m;
    memset(&m, 0, sizeof(m));
    m.type = CKL_ANSWER;
    m.u.answer.yes = (uint8_t)yes;
    memcpy(m.u.answer.fingerprint, view.pair.fingerprint, CK_FINGERPRINT);
    if (yes) {
        /* Yes to what was on the screen, and nothing that has replaced it. */
        if (memcmp(c->id, view.pair.fingerprint, CK_FINGERPRINT) ||
            strncmp(c->code, view.pair.code, sizeof(c->code)))
            return -EINVAL;
        const struct user *u = users_get(users_current());
        if (!u)
            return -EPERM;
        approved.on = 1;
        snprintf(approved.user, sizeof(approved.user), "%s", u->name);
        approved.serial = view.pair.serial;
        memcpy(approved.fp, view.pair.fingerprint, CK_FINGERPRINT);
    }
    kprintf("connekt: the user said the codes %s\n", yes ? "match" : "don't match");
    post(&m);
    return 0;
}

int connekthost_call(struct k86_connekt *c, const void *caller)
{
    const struct app *a = caller;
    int is_app = a && a->lkx && !strcmp(a->lkx, APP_PROGRAM);
    int is_files = a && a->lkx && !strcmp(a->lkx, FILES_PROGRAM);
#ifdef LKX_GO
    /* The phone's Gallery sends a picture the same way Files sends a file: STATUS and SEND, judged alike. */
    is_files |= a && a->lkx && !strcmp(a->lkx, "apps/gallery/gallery.lkx");
#endif
    if (!is_app && !(is_files && (c->op == K86_CONNEKT_STATUS || c->op == K86_CONNEKT_SEND))) {
        kprintf("connekt: refused %s\n", a && a->name ? a->name : "an unknown app");
        return -EPERM;
    }
    int err = 0;
    if (c->op >= K86_CONNEKT_SEND && c->op <= K86_CONNEKT_CANCEL) {
        if (lockscreen_active()) {
            err = -EPERM;
        } else if (c->op == K86_CONNEKT_SEND) {
            err = file_send(c);
        } else if (c->op == K86_CONNEKT_CANCEL) {
            const struct user *u = users_get(users_current());
            int at = peer_at(ft.fp);
            if (!file_active() || c->serial != ft.serial || !u || at < 0 || strcmp(owners[at], u->name)) {
                err = -EINVAL;
            } else {
                verdict(CKL_CANCEL, ft.serial, CK_FILE_CANCELLED, -1);
                if (file_active())
                    file_failed(CK_FILE_CANCELLED);
            }
        } else {
            err = file_take(c, c->op == K86_CONNEKT_TAKE);
        }
    } else if (c->op != K86_CONNEKT_STATUS) {
        if (!may_change())
            err = -EPERM;
        else switch (c->op) {
        case K86_CONNEKT_ON:
        case K86_CONNEKT_OFF:
            if (host.enabled != (c->op == K86_CONNEKT_ON)) {
                host.enabled = c->op == K86_CONNEKT_ON;
                if (!host.enabled)
                    pairing_close("turned off");
                kprintf("connekt: turned %s\n", host.enabled ? "on" : "off");
                save();
            }
            break;
        case K86_CONNEKT_PAIR:
            if (!host.enabled || client < 0) {
                err = -ENODEV;
                break;
            }
            if (!host.pairing)
                kprintf("connekt: pairing open\n");
            host.pairing = 1;
            pairing_seen = uptime_ms();
            break;
        case K86_CONNEKT_PAIR_CLOSE:
            pairing_close("closed");
            break;
        case K86_CONNEKT_DIAL:
            tell();             /* "pairing is open" must arrive first */
            err = host.pairing && client >= 0 ? dial(c->address) : -EINVAL;
            break;
        case K86_CONNEKT_ACCEPT:
        case K86_CONNEKT_REJECT:
            err = answer(c, c->op == K86_CONNEKT_ACCEPT);
            break;
        case K86_CONNEKT_SHARE: {
            int at = peer_at(c->id);
            if (at < 0) {
                err = -ENOENT;
                break;
            }
            files_off[at] = c->serial == 0;
            kprintf("connekt: files with %s %s\n", host.peers[at].name, files_off[at] ? "off" : "on");
            save();
            break;
        }
        case K86_CONNEKT_FORGET: {
            int at = peer_at(c->id);
            if (at < 0) {
                err = -ENOENT;
                break;
            }
            kprintf("connekt: forgot %s\n", host.peers[at].name);
            memmove(&host.peers[at], &host.peers[at + 1], (size_t)(host.npeers - at - 1) * sizeof(host.peers[0]));
            memmove(&owners[at], &owners[at + 1], (size_t)(host.npeers - at - 1) * sizeof(owners[0]));
            memset(owners[host.npeers - 1], 0, sizeof(owners[0]));
            memmove(&files_off[at], &files_off[at + 1], (size_t)(host.npeers - at - 1));
            files_off[host.npeers - 1] = 0;
            memset(&host.peers[--host.npeers], 0, sizeof(host.peers[0]));
            save();
            break;
        }
        default:
            err = -EINVAL;
        }
    }
    tell();
    status(c, is_app);
    return err;
}

#endif
