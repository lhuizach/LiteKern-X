/* LiteKern X on Debian — the apps installed on Debian, in LiteKern X's app
 * list (docs/DEBIAN-PLAN.md, stage 3; built with WAYLAND=1). Read from the
 * ".desktop" entries packages put in /usr/share/applications. */
#ifndef LKX_DESKTOPAPPS_H
#define LKX_DESKTOPAPPS_H

/* Add the ones not listed yet (kernel/apps.h): at boot, and again whenever
 * the app menu opens. None is taken away until the shell next starts. */
void desktopapps_scan(void);

/* For a struct app's `lkx`: how to run it, each word ended by
 * DESKTOPAPPS_END. NULL if it isn't one of these. */
#define DESKTOPAPPS_END '\x1f'
const char *desktopapps_command(const char *lkx);

#endif
