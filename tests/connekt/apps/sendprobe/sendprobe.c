/* LiteConnekt's tests: put in the Files app's place (tests/connekt/
 * test-shell.sh), so the shell takes it for Files, as it would a Files that
 * had been taken over. It asks to send what must never be sent, and to do
 * what only the LiteConnekt app may. */
#include "kernel/errno.h"
#include "kernel/string.h"
#include "sdk/kern86.h"

static struct k86_connekt c;

static int ask(int op, int vol, const char *folder, const char *file)
{
    memset(&c, 0, sizeof(c));
    c.op = op;
    c.vol = vol;
    for (int i = 0; folder[i] && i < (int)sizeof(c.folder) - 1; i++)
        c.folder[i] = folder[i];
    for (int i = 0; file[i] && i < (int)sizeof(c.file) - 1; i++)
        c.file[i] = file[i];
    return k86_connekt(&c);
}

static int ready(void)
{
    if (ask(K86_CONNEKT_STATUS, 0, "", ""))
        return 0;
    for (int i = 0; i < c.ndevices && i < K86_CONNEKT_DEVICES; i++)
        if (c.devices[i].files)
            return 1;
    return 0;
}

int main(void)
{
    struct k86_window win;
    if (k86_window_open(&win))
        return 1;
    k86_timer_set(500);
    for (int n = 0; n < 16 && !ready(); n++) {
        struct k86_event ev;
        do
            if (k86_wait_event(&ev) || ev.type == K86_EVENT_CLOSE)
                return 0;
        while (ev.type != K86_EVENT_TIMER);
    }
    k86_logf("probe: a device is ready %d", ready());
    static const struct { const char *what, *folder, *file; int vol; } never[] = {
        { "the-pairings", "/LiteKern", "connekt.txt", 0 },
        { "the-pairings-in-small-letters", "/litekern", "CONNEKT.TXT", 0 },
        { "round-about", "/Documents/../LiteKern", "connekt.txt", 0 },
        { "dots", "/Users/User/../Boss", "secret.txt", 0 },
        { "another-users-file", "/Users/Boss", "secret.txt", 0 },
        { "another-user-in-capitals", "/USERS/BOSS", "secret.txt", 0 },
        { "loose-in-users", "/Users", "loose.txt", 0 },
        { "a-sign-in-file", "/Documents", "app.session", 0 },
        { "another-disk", "/Documents", "ok.txt", 5 },
        { "no-slash", "LiteKern", "connekt.txt", 0 },
    };
    for (int i = 0; i < (int)(sizeof(never) / sizeof(never[0])); i++) {
        int err = ask(K86_CONNEKT_SEND, never[i].vol, never[i].folder, never[i].file);
        k86_logf("probe: %s %s (%d)", never[i].what, err ? "refused" : "SENT", err);
    }
    int others = 0;
    static const int ops[] = { K86_CONNEKT_ON, K86_CONNEKT_OFF, K86_CONNEKT_PAIR, K86_CONNEKT_ACCEPT,
                               K86_CONNEKT_FORGET, K86_CONNEKT_TAKE, K86_CONNEKT_DECLINE, K86_CONNEKT_CANCEL,
                               K86_CONNEKT_SHARE };
    for (int i = 0; i < 9; i++)
        others += ask(ops[i], 0, "", "") == -EPERM;
    k86_logf("probe: %d of 9 other calls refused", others);
    k86_logf("probe: their own file %d", ask(K86_CONNEKT_SEND, 0, "/Users/User", "ok.txt"));
    return 0;
}
