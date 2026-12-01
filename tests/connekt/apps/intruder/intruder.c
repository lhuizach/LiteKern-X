/* LiteConnekt's tests: an app that isn't LiteConnekt's tries to use its
 * system call, to turn it on, open pairing and say yes to a code
 * (tests/connekt/test-shell.sh). Every one must be refused. */
#include "kernel/errno.h"
#include "kernel/string.h"
#include "sdk/kern86.h"

int main(void)
{
    struct k86_window win;
    if (k86_window_open(&win))
        return 1;
    static const int ops[] = { K86_CONNEKT_STATUS, K86_CONNEKT_ON, K86_CONNEKT_PAIR, K86_CONNEKT_ACCEPT };
    int refused = 0;
    for (int i = 0; i < 4; i++) {
        static struct k86_connekt c;
        memset(&c, 0, sizeof(c));
        c.op = ops[i];
        refused += k86_connekt(&c) == -EPERM;
    }
    k86_logf("intruder: %d of 4 refused", refused);
    return 0;
}
