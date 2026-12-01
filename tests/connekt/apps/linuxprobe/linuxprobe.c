/* LiteConnekt's tests: put in the Files app's place (tests/connekt/
 * test-linux-files.sh) to send from the user's Linux files, and to try for
 * what lies outside them. */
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
    static struct k86_volume volumes[8];
    if (k86_window_open(&win))
        return 1;
    k86_timer_set(500);
    for (int n = 0; n < 24 && !ready(); n++) {
        struct k86_event ev;
        do
            if (k86_wait_event(&ev) || ev.type == K86_EVENT_CLOSE)
                return 0;
        while (ev.type != K86_EVENT_TIMER);
    }
    int n = k86_volumes(volumes, 8), lx = -1;
    for (int i = 0; i < n && i < 8; i++)
        if (!strcmp(volumes[i].name, "Linux files"))
            lx = i;
    k86_logf("probe: a device is ready %d, Linux files %d", ready(), lx >= 0);
    static const struct { const char *what, *folder, *file; } never[] = {
        { "a-link-out", "/", "a-link" },
        { "round-about", "/../../../etc", "shadow" },
        { "an-absolute-name", "/", "/etc/shadow" },
    };
    for (int i = 0; i < 3; i++) {
        int err = ask(K86_CONNEKT_SEND, lx, never[i].folder, never[i].file);
        k86_logf("probe: %s %s (%d)", never[i].what, err ? "refused" : "SENT", err);
    }
    k86_logf("probe: their Linux file %d", ask(K86_CONNEKT_SEND, lx, "/", "from-linux.bin"));
    return 0;
}
