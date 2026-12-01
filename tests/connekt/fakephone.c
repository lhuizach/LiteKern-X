/* LiteConnekt — a stand-in for the phone: it plays the shell's part
 * (connekt/local.h) for a real lkx-connektd, so the networking that's tested
 * is the real one. It follows the shell's rule: a device is paired only if
 * "yes" was said here to its code.
 *
 *   fakephone SOCKET [--computer] [--name NAME] [--battery N] [--auto-yes]
 *             [--save FILE] [--practice] [--take] [--inbox DIR] [--echo]
 *
 * --take: yes to every file offered. --inbox: where those that arrive go
 * (without it they're only counted as saved). --echo: send each one back,
 * as "from-phone-<name>". --practice is --take and --echo too.
 *
 * --save: what's paired, and whether it's on, last across restarts, as a real
 * device's would. --practice: on with pairing open from the start, saying yes
 * by itself, and no commands: for trying the app against, never for real use.
 *
 * One command a line on stdin:
 *   on, off, pair, close      turn it on and off; open and close pairing
 *   dial ADDRESS PORT         pair with the device there
 *   yes, no                   the codes match, or don't
 *   battery N, lock, unlock, forget
 *   badport, fixport          lose where the paired devices are, and find it
 *   stale                     also pair a device that's gone, last seen where
 *                             the first one is now
 *   send PATH [NAME]          send that file, calling it NAME
 *   take, refuse              the file being offered
 *   cancel                    give up the transfer
 *   nofiles, files            stop and start sharing files
 *   quit
 * What changes is printed, one line each. */
#define _GNU_SOURCE
#include "connekt/local.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <time.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

static struct ckl_host host = { .version = CKL_VERSION, .kind = CK_KIND_PHONE, .battery = 76 };
static struct ckl_view view;
static int client = -1, auto_yes;
static const char *save_file, *inbox;
static int take_files, echo_files, no_files;
static uint32_t sends, arrived_serial;
static int arriving = -1;               /* the memory file being filled */
static char echo_path[512], echo_name[CK_FILE_NAME];
static time_t echo_at;
static uint16_t lost_ports[CKL_PEERS];
static uint32_t said_yes_serial;
static uint8_t said_yes_to[CK_FINGERPRINT];

static void post(struct ckl_msg *m)
{
    if (client >= 0 && send(client, m, ckl_size(m->type), MSG_NOSIGNAL) != (ssize_t)ckl_size(m->type))
        perror("send");
}

/* What a real device keeps: who is paired, and whether it's on. */
static void save(void)
{
    if (!save_file)
        return;
    FILE *f = fopen(save_file, "w");
    if (!f || fwrite(&host.enabled, 1, 1, f) != 1 || fwrite(&host.npeers, 1, 1, f) != 1 ||
        fwrite(host.peers, sizeof(host.peers), 1, f) != 1)
        perror(save_file);
    if (f)
        fclose(f);
}

static void load(void)
{
    FILE *f = save_file ? fopen(save_file, "r") : NULL;
    uint8_t enabled, npeers;
    static struct ckl_peer peers[CKL_PEERS];
    if (!f)
        return;
    if (fread(&enabled, 1, 1, f) == 1 && fread(&npeers, 1, 1, f) == 1 && npeers <= CKL_PEERS &&
        fread(peers, sizeof(peers), 1, f) == 1) {
        host.enabled = enabled != 0;
        host.npeers = npeers;
        memcpy(host.peers, peers, sizeof(peers));
        printf("loaded %u paired\n", npeers);
    }
    fclose(f);
}

static void post_host(void)
{
    for (int i = 0; i < CKL_PEERS; i++)
        host.peers[i].files = !no_files;
    struct ckl_msg m = { .type = CKL_HOST };
    m.u.host = host;
    post(&m);
}

static void answer(int yes)
{
    struct ckl_msg m;
    memset(&m, 0, sizeof(m));
    m.type = CKL_ANSWER;
    m.u.answer.yes = (uint8_t)yes;
    memcpy(m.u.answer.fingerprint, view.pair.fingerprint, CK_FINGERPRINT);
    if (yes) {
        said_yes_serial = view.pair.serial;
        memcpy(said_yes_to, view.pair.fingerprint, CK_FINGERPRINT);
    }
    post(&m);
}

/* --- files -------------------------------------------------------------------------------- */

static void send_file(const char *path, const char *name)
{
    FILE *in = fopen(path, "r");
    int fd = memfd_create("fakephone", MFD_ALLOW_SEALING);
    if (!in || fd < 0 || client < 0 || !host.npeers) {
        printf("can't send %s\n", path);
        if (in)
            fclose(in);
        if (fd >= 0)
            close(fd);
        return;
    }
    static char piece[65536];
    uint32_t size = 0;
    size_t n;
    while ((n = fread(piece, 1, sizeof(piece), in)) > 0 && write(fd, piece, n) == (ssize_t)n)
        size += (uint32_t)n;
    fclose(in);
    fcntl(fd, F_ADD_SEALS, F_SEAL_SHRINK | F_SEAL_GROW | F_SEAL_WRITE | F_SEAL_SEAL);
    struct ckl_msg m;
    memset(&m, 0, sizeof(m));
    m.type = CKL_SEND;
    m.u.send.serial = ++sends;
    m.u.send.size = size;
    memcpy(m.u.send.fingerprint, host.peers[0].fingerprint, CK_FINGERPRINT);
    snprintf(m.u.send.name, sizeof(m.u.send.name), "%s", name);
    if (ckl_send_message(client, &m, fd, 0))
        perror("send");
    close(fd);
}

static void verdict(int type, uint32_t serial, int why, int fd)
{
    struct ckl_msg m;
    memset(&m, 0, sizeof(m));
    m.type = (uint32_t)type;
    m.u.verdict.serial = serial;
    m.u.verdict.why = (uint8_t)why;
    if (client >= 0 && ckl_send_message(client, &m, fd, 0))
        perror("send");
}

static void take(int yes)
{
    if (view.file.state != CKL_FILE_ASKING)
        return;
    if (!yes) {
        verdict(CKL_TAKE, view.file.serial, CK_FILE_DECLINED, -1);
        return;
    }
    if (arriving >= 0)
        close(arriving);
    arriving = memfd_create("fakephone", MFD_ALLOW_SEALING);
    if (arriving < 0 || ftruncate(arriving, (off_t)view.file.size))
        return;
    fcntl(arriving, F_ADD_SEALS, F_SEAL_SHRINK | F_SEAL_GROW | F_SEAL_SEAL);
    arrived_serial = view.file.serial;
    verdict(CKL_TAKE, arrived_serial, CK_FILE_OK, arriving);
}

static void keep(const struct ckl_transfer *f)
{
    int why = CK_FILE_OK;
    if (inbox) {
        char path[512];
        snprintf(path, sizeof(path), "%s/%s", inbox, f->name);     /* the name is a clean one */
        FILE *out = fopen(path, "w");
        static char piece[65536];
        for (uint32_t at = 0; out && at < f->size;) {
            ssize_t n = pread(arriving, piece, sizeof(piece), (off_t)at);
            if (n <= 0 || fwrite(piece, 1, (size_t)n, out) != (size_t)n) {
                why = CK_FILE_NOT_SAVED;
                break;
            }
            at += (uint32_t)n;
        }
        if (!out || fclose(out))
            why = CK_FILE_NOT_SAVED;
        if (!why && echo_files && strncmp(f->name, "from-phone-", 11)) {
            snprintf(echo_path, sizeof(echo_path), "%s", path);
            snprintf(echo_name, sizeof(echo_name), "from-phone-%.*s", CK_FILE_NAME - 12, f->name);
            echo_at = time(NULL) + 3;
        }
    }
    verdict(CKL_SAVED, f->serial, why, -1);
    close(arriving);
    arriving = -1;
}

static void file_changes(const struct ckl_view *v)
{
    static const char *const state[] = { "none", "offered", "sending", "sent", "asking", "receiving",
                                         "arrived", "done", "failed" };
    const struct ckl_transfer *f = &v->file;
    if (f->state != view.file.state || f->serial != view.file.serial)
        printf("file %s in=%u name=%s size=%u why=%u\n", f->state < 9 ? state[f->state] : "?", f->incoming,
               f->name, f->size, f->why);
}

static void print_changes(const struct ckl_view *v)
{
    file_changes(v);
    static const char *const state[] = { "none", "connecting", "code", "waiting", "done", "failed" };
    if (v->pair.state != view.pair.state || v->pair.serial != view.pair.serial)
        printf("pair %s code=%s name=%s why=%s\n", v->pair.state < 6 ? state[v->pair.state] : "?",
               v->pair.code, v->pair.name, v->pair.message);
    if (v->nfound != view.nfound) {
        printf("found %d\n", v->nfound);
        for (int i = 0; i < v->nfound; i++)
            printf("found-one name=%s address=%s port=%u\n", v->found[i].name, v->found[i].address,
                   v->found[i].port);
    }
    if (v->nlinks != view.nlinks || memcmp(v->links, view.links, sizeof(v->links))) {
        printf("links %d\n", v->nlinks);
        for (int i = 0; i < v->nlinks; i++)
            printf("link name=%s battery=%d charging=%u locked=%u\n", v->links[i].name, v->links[i].battery,
                   v->links[i].charging, v->links[i].locked);
    }
    if (v->listening != view.listening)
        printf("listening %u\n", v->listening);
}

static void read_view(void)
{
    static struct ckl_msg m;
    ssize_t n = recv(client, &m, sizeof(m), MSG_TRUNC);
    if (n <= 0) {
        close(client);
        client = -1;
        memset(&view, 0, sizeof(view));
        printf("daemon gone\n");
        return;
    }
    if (m.type != CKL_VIEW || (size_t)n != ckl_size(CKL_VIEW)) {
        printf("bad message from the daemon\n");
        return;
    }
    print_changes(&m.u.view);
    int new_code = m.u.view.pair.state == CKL_PAIR_CODE &&
                   (view.pair.state != CKL_PAIR_CODE || view.pair.serial != m.u.view.pair.serial);
    view = m.u.view;
    if (view.pair.state == CKL_PAIR_DONE && view.pair.serial == said_yes_serial &&
        !memcmp(view.pair.fingerprint, said_yes_to, CK_FINGERPRINT)) {
        said_yes_serial = 0;
        int at = 0;
        while (at < host.npeers && memcmp(host.peers[at].fingerprint, said_yes_to, CK_FINGERPRINT))
            at++;
        if (at < CKL_PEERS) {
            struct ckl_peer *p = &host.peers[at];
            memcpy(p->fingerprint, said_yes_to, CK_FINGERPRINT);
            memcpy(p->name, view.pair.name, CK_NAME);
            memcpy(p->address, view.pair.address, CKL_ADDRESS);
            p->port = view.pair.port;
            p->kind = view.pair.kind;
            if (at == host.npeers)
                host.npeers++;
            printf("saved %s\n", p->name);
            save();
            post_host();
        }
    }
    if (new_code && auto_yes)
        answer(1);
    static uint32_t answered;
    if (view.file.state == CKL_FILE_ASKING && take_files && view.file.serial != answered) {
        answered = view.file.serial;
        take(1);
    }
    if (view.file.state == CKL_FILE_ARRIVED && arriving >= 0 && view.file.serial == arrived_serial) {
        arrived_serial = 0;
        keep(&view.file);
    }
}

/* 0 to stop. */
static int command(char *line)
{
    char address[CKL_ADDRESS];
    unsigned port;
    int value;
    char path[200], name[CK_FILE_NAME] = "";
    if (sscanf(line, "send %199s %63[^\n]", path, name) >= 1 && !strncmp(line, "send ", 5)) {
        const char *base = strrchr(path, '/');
        send_file(path, name[0] ? name : base ? base + 1 : path);
        return 1;
    }
    if (!strcmp(line, "take") || !strcmp(line, "refuse")) {
        take(line[0] == 't');
        return 1;
    }
    if (!strcmp(line, "cancel")) {
        verdict(CKL_CANCEL, view.file.serial, CK_FILE_CANCELLED, -1);
        return 1;
    }
    if (!strcmp(line, "nofiles") || !strcmp(line, "files")) {
        no_files = line[0] == 'n';
        post_host();
        return 1;
    }
    if (!strcmp(line, "on") || !strcmp(line, "off"))
        host.enabled = line[1] == 'n';
    else if (!strcmp(line, "pair") || !strcmp(line, "close"))
        host.pairing = line[0] == 'p';
    else if (!strcmp(line, "lock") || !strcmp(line, "unlock"))
        host.locked = line[0] == 'l';
    else if (sscanf(line, "battery %d", &value) == 1)
        host.battery = (int8_t)value;
    else if (!strcmp(line, "forget"))
        host.npeers = 0;
    else if (!strcmp(line, "stale") && host.npeers && host.npeers < CKL_PEERS) {
        struct ckl_peer *p = &host.peers[host.npeers++];
        *p = host.peers[0];
        memset(p->fingerprint, 0xee, CK_FINGERPRINT);
        strcpy(p->name, "Gone");
    } else if (!strcmp(line, "badport"))
        for (int i = 0; i < host.npeers; i++)
            lost_ports[i] = host.peers[i].port, host.peers[i].port = 1;
    else if (!strcmp(line, "fixport"))
        for (int i = 0; i < host.npeers; i++)
            host.peers[i].port = lost_ports[i];
    else if (!strcmp(line, "yes") || !strcmp(line, "no")) {
        answer(line[0] == 'y');
        return 1;
    } else if (sscanf(line, "dial %45s %u", address, &port) == 2) {
        struct ckl_msg m;
        memset(&m, 0, sizeof(m));
        m.type = CKL_DIAL;
        memcpy(m.u.dial.address, address, sizeof(address));
        m.u.dial.port = (uint16_t)port;
        post(&m);
        return 1;
    } else if (!strcmp(line, "quit")) {
        return 0;
    } else {
        printf("unknown command: %s\n", line);
        return 1;
    }
    save();
    post_host();
    return 1;
}

int main(int argc, char **argv)
{
    if (argc < 2) {
        fprintf(stderr, "usage: fakephone SOCKET [--computer] [--name NAME] [--battery N] [--auto-yes]\n"
                        "                 [--save FILE] [--practice]\n");
        return 2;
    }
    strcpy(host.name, "Fake phone");
    int practice = 0;
    for (int i = 2; i < argc; i++) {
        if (!strcmp(argv[i], "--computer"))
            host.kind = CK_KIND_COMPUTER;
        else if (!strcmp(argv[i], "--auto-yes"))
            auto_yes = 1;
        else if (!strcmp(argv[i], "--practice"))
            practice = auto_yes = take_files = echo_files = 1;
        else if (!strcmp(argv[i], "--take"))
            take_files = 1;
        else if (!strcmp(argv[i], "--echo"))
            echo_files = 1;
        else if (!strcmp(argv[i], "--inbox") && i + 1 < argc)
            inbox = argv[++i];
        else if (!strcmp(argv[i], "--save") && i + 1 < argc)
            save_file = argv[++i];
        else if (!strcmp(argv[i], "--name") && i + 1 < argc)
            ck_clean_name(host.name, argv[i + 1], strlen(argv[i + 1])), i++;
        else if (!strcmp(argv[i], "--battery") && i + 1 < argc)
            host.battery = (int8_t)atoi(argv[++i]);
    }
    setvbuf(stdout, NULL, _IOLBF, 0);
    load();
    if (practice)
        host.enabled = host.pairing = 1;

    struct sockaddr_un a = { .sun_family = AF_UNIX };
    snprintf(a.sun_path, sizeof(a.sun_path), "%s", argv[1]);
    unlink(argv[1]);
    int listener = socket(AF_UNIX, SOCK_SEQPACKET, 0);
    if (listener < 0 || bind(listener, (struct sockaddr *)&a, sizeof(a)) || listen(listener, 1)) {
        perror(argv[1]);
        return 1;
    }

    static char line[256];
    size_t have = 0;
    for (;;) {
        struct pollfd fds[2] = { { 0, POLLIN, 0 }, { client >= 0 ? client : listener, POLLIN, 0 } };
        if (practice)
            fds[0].fd = -1;                 /* no commands */
        if (poll(fds, 2, echo_at ? 500 : -1) < 0 && errno != EINTR)
            return 1;
        if (echo_at && time(NULL) >= echo_at) {
            echo_at = 0;
            send_file(echo_path, echo_name);
        }
        if (fds[1].revents) {
            if (client < 0) {
                client = accept(listener, NULL, NULL);
                post_host();
            } else {
                read_view();
            }
        }
        if (fds[0].revents) {
            ssize_t n = read(0, line + have, sizeof(line) - 1 - have);
            if (n <= 0)
                return 0;
            have += (size_t)n;
            line[have] = '\0';
            char *end;
            while ((end = strchr(line, '\n'))) {
                *end = '\0';
                if (!command(line))
                    return 0;
                have -= (size_t)(end + 1 - line);
                memmove(line, end + 1, have + 1);
            }
        }
    }
}
