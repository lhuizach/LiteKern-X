#include "kernel/icon.h"
#ifdef LKX_WAYLAND
#include "platform/desktopapps.h"
#endif

static int same(const char *a, const char *b)
{
    while (*a && *a == *b)
        a++, b++;
    return *a == *b;
}

const struct icon *icon_find(const char *name)
{
    for (int i = 0; i < icon_count; i++)
        if (same(icons[i].name, name))
            return &icons[i];
#ifdef LKX_WAYLAND
    return desktopapps_icon(name);          /* an installed app's own */
#else
    return 0;
#endif
}
