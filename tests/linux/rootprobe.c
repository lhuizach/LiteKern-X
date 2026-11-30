/* Stands in for a taken-over shell: asks lkx-root for what it must refuse, and
 * for a little that it must do. Run by tests/linux/test-root.sh as
 *   lkx-root --user nobody -- rootprobe PID-OF-A-ROOT-PROCESS */
#define _GNU_SOURCE
#include "platform/linuxfiles.h"
#include "platform/rootlink.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

void kprintf(const char *fmt, ...)
{
    va_list args;
    va_start(args, fmt);
    vfprintf(stderr, fmt, args);
    va_end(args);
}

static int fails;

static void check(const char *what, int ok)
{
    printf("%s %s\n", ok ? "pass" : "FAIL", what);
    fflush(stdout);
    fails += !ok;
}

/* 1 if lkx-root answered and refused. */
static int refused(struct rootlink_request *q, const int *fds, int n)
{
    struct rootlink_answer a;
    return !rootlink_ask(q, fds, n, &a, 0) && a.result == -1;
}

static struct rootlink_request request(int op, const char *name, const char *text, const char *more)
{
    struct rootlink_request q = { .op = op };
    snprintf(q.name, sizeof(q.name), "%s", name);
    snprintf(q.text, sizeof(q.text), "%s", text);
    snprintf(q.more, sizeof(q.more), "%s", more);
    return q;
}

/* What the reading process sent back: its first number (a count, or -errno). */
static int files(int kind, const char *path, const char *name, char *data, int max)
{
    struct rootlink_request q = request(ROOT_FILES, "User", path, name);
    q.arg = kind;
    q.len = 100;
    int ends[2], first = -1000;
    struct rootlink_answer a;
    if (pipe(ends))
        return first;
    int err = rootlink_ask(&q, &ends[1], 1, &a, 0) || a.result;
    close(ends[1]);
    if (!err && read(ends[0], &first, sizeof(first)) == (ssize_t)sizeof(first) && data && first > 0 && first < max &&
        read(ends[0], data, (size_t)first) != first)
        first = -1000;
    close(ends[0]);
    return first;
}

/* --- installing ------------------------------------------------------------------------------ */

static struct k86_deb deb;

static int deb_call(int op, const char *file, const char *password, int admin)
{
    deb.op = op;
    snprintf(deb.path, sizeof(deb.path), "/");
    snprintf(deb.name, sizeof(deb.name), "%s", file);
    snprintf(deb.password, sizeof(deb.password), "%s", password);
    return rootlink_deb("User", admin, &deb);
}

/* Waits while it's being checked or installed. */
static void settle(void)
{
    for (int i = 0; i < 600 && (deb.state == K86_DEB_CHECKING || deb.state == K86_DEB_INSTALLING); i++) {
        usleep(100000);
        deb_call(K86_DEB_STATUS, "", "", 1);
    }
}

static void opened(const char *file)
{
    memset(&deb, 0, sizeof(deb));
    deb_call(K86_DEB_OPEN, file, "", 1);
    settle();
}

static void install_checks(void)
{
    opened("a-link");
    check("no package through a link", deb.state == K86_DEB_FAILED);
    opened("hello.txt");
    check("nothing but a .deb is opened", deb.state == K86_DEB_FAILED);
    opened("one.deb");
    check("a package is checked", deb.state == K86_DEB_READY && !strcmp(deb.package, "lkx-test-one"));
    check("the first install chooses the password", deb.install_password == K86_DEB_PASSWORD_NEW);
    check("not a short one",
          deb_call(K86_DEB_INSTALL, "", "abc", 1) == -EACCES && deb.state == K86_DEB_READY &&
          deb.install_password == K86_DEB_PASSWORD_NEW);
    check("not for someone who says they're no admin",
          deb_call(K86_DEB_INSTALL, "", "first-choice-1", 0) == -EPERM && deb.state == K86_DEB_READY);
    int err = deb_call(K86_DEB_INSTALL, "", "first-choice-1", 1);
    check("it installs", !err && deb.install_password == K86_DEB_PASSWORD_SET);
    settle();
    check("and says when it's done", deb.state == K86_DEB_DONE);
    check("the password doesn't come back", !deb.password[0]);
    check("the record can't be read", open("/var/lib/lkx-install/password", O_RDONLY) < 0 && errno == EACCES);

    opened("two.deb");
    check("the next one wants that password",
          deb.state == K86_DEB_READY && deb.install_password == K86_DEB_PASSWORD_SET);
    check("another is refused",
          deb_call(K86_DEB_INSTALL, "", "second-choice-2", 1) == -EACCES && deb.state == K86_DEB_READY);
    check("so is none", deb_call(K86_DEB_INSTALL, "", "", 1) == -EACCES && deb.state == K86_DEB_READY);
    err = deb_call(K86_DEB_INSTALL, "", "first-choice-1", 1);
    settle();
    check("the right one still works", !err && deb.state == K86_DEB_DONE);
    check("an operation it doesn't know is refused", deb_call(99, "", "", 1) == -EINVAL);
    check("no installation is left running", !rootlink_installing());
}

/* With a spoilt record: nothing installs, and no new password is taken. */
static void damaged_checks(void)
{
    opened("three.deb");
    check("a damaged record is noticed", deb.state == K86_DEB_READY && !deb.has_password);
    check("and nothing installs",
          deb_call(K86_DEB_INSTALL, "", "a-new-choice-3", 1) == -EPERM && deb.state == K86_DEB_READY);
}

/* --- power, brightness and the network ------------------------------------------------------- */

/* The test runs lkx-root without LKX_SYSTEMD, so it must refuse both. */
static void machine_checks(void)
{
    check("no restart where Debian didn't start LiteKern X", rootlink_simple(ROOT_POWER, 1) != 0);
    check("and no switching off", rootlink_simple(ROOT_POWER, 0) != 0);
    /* The script reads what these wrote in its stand-in backlight. */
    check("it sets the brightness", !rootlink_simple(ROOT_BRIGHTNESS, 60));
    check("and never below 5%", !rootlink_simple(ROOT_BRIGHTNESS, -400));
}

static int net_call(struct rootlink_net *m, int op, const char *ssid, const char *password)
{
    memset(m, 0, sizeof(*m));
    m->op = op;
    snprintf(m->ssid, sizeof(m->ssid), "%s", ssid);
    snprintf(m->password, sizeof(m->password), "%s", password);
    return rootlink_net(m) ? -1000 : m->result;
}

/* Where lkx-root runs the network: one made-up card, and one saved network
 * ("home") that the script put in lkx-root's file. */
static void net_checks(void)
{
    static struct rootlink_net m;
    sleep(2);
    check("it says how the network is", !net_call(&m, ROOT_NET_STATUS, "", "") && m.status.wired != K86_NET_NONE &&
                                        m.status.wifi == K86_NET_NONE);
    check("no Wi-Fi to search", net_call(&m, ROOT_NET_SCAN, "", "") == -ENODEV);
    check("no password with a line break in it",
          net_call(&m, ROOT_NET_JOIN, "home", "pass\nword-1") == -EINVAL);
    check("the saved passwords can't be read", open("/var/lib/lkx-net/wifi.txt", O_RDONLY) < 0 && errno == EACCES);
    check("a saved network can be forgotten", !net_call(&m, ROOT_NET_FORGET, "home", ""));
    check("only once", net_call(&m, ROOT_NET_FORGET, "home", "") == -ENOENT);
    check("an unknown network request is refused", net_call(&m, 99, "", "") == -EINVAL);
    check("the password doesn't come back from any", !m.password[0]);
    sleep(4);                                   /* the script looks at udhcpc */
}

/* Also stands in for udhcpc, noting which signals it was started with held
 * back. (Not a shell script: a shell lets them all through by itself.) */
static int as_udhcpc(void)
{
    FILE *in = fopen("/proc/self/status", "r"), *out = fopen("/srv/udhcpc-mask", "w");
    char line[256];
    while (in && out && fgets(line, sizeof(line), in))
        if (!strncmp(line, "SigBlk:", 7))
            fputs(line, out);
    if (out)
        fclose(out);
    sleep(20);
    return 0;
}

int main(int argc, char **argv)
{
    const char *slash = strrchr(argv[0], '/');
    if (!strcmp(slash ? slash + 1 : argv[0], "udhcpc"))
        return as_udhcpc();
    if (argc > 1 && !strcmp(argv[1], "net")) {
        net_checks();
        return fails != 0;
    }
    if (argc > 1 && !strcmp(argv[1], "damaged")) {
        damaged_checks();
        return fails != 0;
    }
    pid_t roots = argc > 1 ? atoi(argv[1]) : 0;
    check("this program isn't root", getuid() != 0 && rootlink_active());

    struct linuxuser u;
    check("it can have its user's own account", !linuxuser_prepare("User", &u) && u.uid >= 2000000000u);
    struct rootlink_request q = request(ROOT_PREPARE, "", "", "");
    check("no account for an empty name", refused(&q, 0, 0));
    q = request(ROOT_PREPARE, "two\nlines", "", "");
    check("no account for a name with a line break", refused(&q, 0, 0));

    int conn[2];
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, conn))
        return 1;
    q = request(ROOT_SPAWN, "User", "/usr/bin/id", "evil");
    check("no app with a made-up DISPLAY", refused(&q, &conn[1], 1));
    q = request(ROOT_SPAWN, "User", "", "");
    check("no app without a command", refused(&q, &conn[1], 1));
    q = request(ROOT_SPAWN, "User", "/usr/bin/id", "");
    check("no app without its connection", refused(&q, 0, 0));

    /* An app is whatever is asked for, but never as root: this one succeeds
     * (exit 0) only if it's the account. */
    char script[64];
    snprintf(script, sizeof(script), "/usr/bin/test\x1f%u\x1f-eq\x1f%u", u.uid, u.uid);
    int pid = rootlink_spawn("User", "/bin/sh /var/lib/lkx/home/lkx1/whoami", "", conn[1]);
    int status = -1;
    check("an app runs", pid > 0 && linuxapp_wait(pid, &status) == pid);
    check("and runs as the account, not root", WIFEXITED(status) && WEXITSTATUS(status) == 42);

    pid = rootlink_spawn("User", "/bin/sleep 30", "", conn[1]);
    usleep(300000);
    check("a running app isn't reported ended", pid > 0 && !linuxapp_exited(pid));
    linuxapp_kill(pid, SIGKILL);
    for (int i = 0; i < 50 && !linuxapp_exited(pid); i++)
        usleep(100000);
    check("its own app can be stopped", linuxapp_exited(pid));
    status = 0;
    linuxapp_wait(pid, &status);
    check("and how it ended is told", WIFSIGNALED(status) && WTERMSIG(status) == SIGKILL);

    /* A process that isn't an app of its: asked outright, past linuxapp_kill. */
    q = request(ROOT_KILL, "", "", "");
    q.pid = roots;
    q.arg = SIGKILL;
    struct rootlink_answer a;
    rootlink_ask(&q, 0, 0, &a, 0);          /* no answer comes: the socket closes */
    q.pid = -1;
    rootlink_ask(&q, 0, 0, &a, 0);

    char data[200];
    check("it reads its user's file", files(ROOT_FILES_READ, "/", "hello.txt", data, sizeof(data)) > 0);
    check("not through a link", files(ROOT_FILES_READ, "/", "a-link", 0, 0) < 0);
    check("not above the home folder", files(ROOT_FILES_READ, "/../../..", "etc", 0, 0) < 0);
    check("not by a path as a name", files(ROOT_FILES_READ, "/", "/etc/shadow", 0, 0) < 0);

    q = request(ROOT_XWAYLAND, "", "x", "");
    q.uid = 0;
    q.nargs = 1;
    q.nfds = 1;
    q.nums[0] = 50;
    int answer;
    check("no X server for root", rootlink_ask(&q, &conn[1], 1, &a, &answer) != 0);
    q.uid = u.uid;
    q.nums[0] = 1;
    check("nor with a file put over its own", rootlink_ask(&q, &conn[1], 1, &a, &answer) != 0);

    q = request(9999, "", "", "");
    check("an unknown request gets no answer", rootlink_ask(&q, 0, 0, &a, 0) != 0);
    ssize_t n = send(atoi(getenv(ROOTLINK_ENV)), "rubbish", 7, 0);
    check("and after rubbish it still answers", n == 7 && !linuxuser_prepare("User", &u));
    machine_checks();
    install_checks();
    return fails != 0;
}
