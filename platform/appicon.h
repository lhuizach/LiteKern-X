/* LiteKern X on Debian — an installed app's own icon (docs/DEBIAN-PLAN.md,
 * "App icons"; built with WAYLAND=1). */
#ifndef LKX_APPICON_H
#define LKX_APPICON_H

#include "kernel/icon.h"

/* The picture for a .desktop entry's "Icon=": a theme name or a full path.
 * PNG only. 1 with out->px (kept for good) filled in, 0 if there's none that
 * can be used. out->name is left alone. */
int appicon_load(const char *icon, struct icon *out);

#endif
