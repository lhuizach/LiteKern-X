/* LiteKern X on Debian — installed apps in the app list (see
 * platform/desktopapps.h). Only the system's folders are read, which root
 * alone can change: what a user puts in their own home isn't listed. The apps
 * themselves run as the user's account, like every Linux app. */
#ifdef LKX_WAYLAND

#include "platform/desktopapps.h"
#include "platform/appicon.h"
#include "kernel/apps.h"
#include "kernel/printk.h"

#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <strings.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define COMMAND_MAX 256             /* platform/wayland/ takes no longer one */
#define WORDS_MAX 15                /* ...nor more words */
#define NAME_ROOM 24                /* as the other apps' names */
#define OWN_MAX 16
#define IDS_MAX 512

static struct {
    char id[96];                    /* the entry's file name */
    char name[NAME_ROOM], lkx[16], command[COMMAND_MAX];
    struct icon icon;               /* its own, named after lkx; px NULL: none */
} found[APPS_MAX];
static int nfound;

/* The programs LiteKern X already lists in its own way (linux/debian/apps/):
 * their entries would only be a second icon. */
static char own[OWN_MAX][64];
static int nown;

/* Entries that are no use as they are. footclient needs a foot server, which
 * nothing here starts. */
static const char *const useless[] = { "footclient" };

static const char *base(const char *path)
{
    const char *slash = strrchr(path, '/');
    return slash ? slash + 1 : path;
}

static void read_own(void)
{
    const char *dir = getenv("LKX_APPS");
    char apps[400], file[700];
    snprintf(apps, sizeof(apps), "%s/apps", dir ? dir : ".");
    DIR *d = opendir(apps);
    nown = 0;
    for (struct dirent *e; d && (e = readdir(d)) && nown < OWN_MAX;) {
        snprintf(file, sizeof(file), "%s/%s/wayland", apps, e->d_name);
        FILE *f = fopen(file, "r");
        if (!f)
            continue;
        char line[256] = "";
        if (fgets(line, sizeof(line), f)) {
            line[strcspn(line, " \r\n")] = 0;
            snprintf(own[nown++], sizeof(own[0]), "%.63s", base(line));
        }
        fclose(f);
    }
    if (d)
        closedir(d);
}

/* `program`'s full path, if it's there to run. */
static int find_program(const char *program, char *out, size_t max)
{
    static const char *const dirs[] = { "/usr/local/bin", "/usr/bin", "/bin", "/usr/local/games",
                                        "/usr/games" };
    if (program[0] == '/') {
        snprintf(out, max, "%s", program);
        return strlen(program) < max && !access(out, X_OK);
    }
    for (unsigned i = 0; !strchr(program, '/') && i < sizeof(dirs) / sizeof(dirs[0]); i++)
        if ((size_t)snprintf(out, max, "%s/%s", dirs[i], program) < max && !access(out, X_OK))
            return 1;
    return 0;
}

/* The next word of an Exec line (the Desktop Entry specification: spaces
 * between, double quotes around, backslashes within them). */
static const char *next_word(const char *p, char *word, size_t max, int *long_)
{
    while (*p == ' ' || *p == '\t')
        p++;
    if (!*p)
        return 0;
    size_t n = 0;
    int quoted = 0;
    for (; *p && (quoted || (*p != ' ' && *p != '\t')); p++) {
        if (*p == '"') {
            quoted = !quoted;
            continue;
        }
        if (quoted && *p == '\\' && p[1])
            p++;
        if (n + 1 < max)
            word[n++] = *p;
        else
            *long_ = 1;
    }
    word[n] = 0;
    return p;
}

/* An Exec line as a command: the program's full path, then its options,
 * without the places for files to open ("%U" and the like). 0 if it can't be
 * used. */
static int command_from(const char *exec, char *out, size_t max)
{
    size_t used = 0;
    int words = 0, long_ = 0;
    char word[COMMAND_MAX], full[COMMAND_MAX];
    for (const char *p = exec; (p = next_word(p, word, sizeof(word), &long_));) {
        if (word[0] == '%' && word[1] && word[1] != '%' && !word[2])
            continue;                       /* a field code on its own */
        char *to = word;
        int code = 0;
        for (const char *from = word; *from; from++) {
            if (*from == '%') {
                if (from[1] == '%')
                    from++;                 /* "%%" is a "%" */
                else {
                    code = 1;
                    break;
                }
            }
            *to++ = *from;
        }
        *to = 0;
        if (code)
            continue;                       /* an option made from a field code: left out */
        const char *w = word;
        if (!words) {
            for (int i = 0; i < nown; i++)
                if (!strcmp(base(word), own[i]))
                    return 0;
            for (unsigned i = 0; i < sizeof(useless) / sizeof(useless[0]); i++)
                if (!strcmp(base(word), useless[i]))
                    return 0;
            if (!find_program(word, full, sizeof(full)))
                return 0;
            w = full;
        }
        size_t n = strlen(w);
        if (++words > WORDS_MAX || strchr(w, DESKTOPAPPS_END) || used + n + 2 > max)
            return 0;
        memcpy(out + used, w, n);
        used += n;
        out[used++] = DESKTOPAPPS_END;
    }
    out[used] = 0;
    return words && !long_;
}

/* The name as LiteKern X's fonts and app list can hold it. */
static void plain_name(char *out, const char *in)
{
    size_t n = 0;
    for (const unsigned char *p = (const unsigned char *)in; *p && n + 1 < NAME_ROOM; p++) {
        if (*p >= 0x80) {
            if ((*p & 0xc0) != 0x80)
                out[n++] = '?';
        } else if (*p >= ' ') {
            out[n++] = (char)*p;
        }
    }
    out[n] = 0;
}

/* One entry file: 1 if it's an app to list. */
static int read_entry(const char *file, char *name, char *command, char *icon, size_t icon_room)
{
    struct stat st;
    if (stat(file, &st) || !S_ISREG(st.st_mode))
        return 0;
    FILE *f = fopen(file, "r");
    if (!f)
        return 0;
    char line[1024], exec[1024] = "", title[256] = "", try_[256] = "";
    icon[0] = 0;
    int inside = 0, application = 0, no = 0;
    for (int lines = 0; lines < 4000 && fgets(line, sizeof(line), f); lines++) {
        line[strcspn(line, "\r\n")] = 0;
        if (line[0] == '[') {
            inside = !strcmp(line, "[Desktop Entry]");
            continue;
        }
        char *eq = strchr(line, '=');
        if (!inside || !eq || line[0] == '#')
            continue;
        char *end = eq;
        while (end > line && end[-1] == ' ')
            end--;
        *end = 0;
        const char *value = eq + 1;
        while (*value == ' ')
            value++;
        if (!strcmp(line, "Type"))
            application = !strcmp(value, "Application");
        else if (!strcmp(line, "Name"))
            snprintf(title, sizeof(title), "%.255s", value);
        else if (!strcmp(line, "Exec"))
            snprintf(exec, sizeof(exec), "%s", value);
        else if (!strcmp(line, "Icon"))
            snprintf(icon, icon_room, "%s", value);
        else if (!strcmp(line, "TryExec"))
            snprintf(try_, sizeof(try_), "%.255s", value);
        else if (!strcmp(line, "NoDisplay") || !strcmp(line, "Hidden") || !strcmp(line, "Terminal"))
            no |= !strcmp(value, "true");   /* hidden, or needs a terminal around it */
        else if (!strcmp(line, "OnlyShowIn"))
            no = 1;                         /* another desktop's own */
    }
    fclose(f);
    char program[COMMAND_MAX];
    if (!application || no || !title[0] || !exec[0] ||
        (try_[0] && !find_program(try_, program, sizeof(program))) ||
        !command_from(exec, command, COMMAND_MAX))
        return 0;
    plain_name(name, title);
    return name[0] != 0;
}

static int by_name(const void *a, const void *b)
{
    return strcasecmp(((const char *const *)a)[1], ((const char *const *)b)[1]);
}

const struct icon *desktopapps_icon(const char *name)
{
    for (int i = 0; i < nfound; i++)
        if (found[i].icon.px && !strcmp(found[i].lkx, name))
            return &found[i].icon;
    return 0;
}

const char *desktopapps_command(const char *lkx)
{
    for (int i = 0; i < nfound; i++)
        if (!strcmp(found[i].lkx, lkx))
            return found[i].command;
    return 0;
}

void desktopapps_scan(void)
{
    /* The local folder first: an entry there replaces the package's. */
    static const char *const folders[] = { "/usr/local/share/applications", "/usr/share/applications" };
    static char seen[IDS_MAX][96];
    int nseen = 0;
    struct { char *id, *name, *command, *icon; } *fresh = 0;
    int nfresh = 0;
    read_own();
    fresh = calloc(IDS_MAX, sizeof(*fresh));
    for (int k = 0; fresh && k < 2; k++) {
        DIR *d = opendir(folders[k]);
        for (struct dirent *e; d && (e = readdir(d)) && nseen < IDS_MAX;) {
            size_t n = strlen(e->d_name);
            if (n < 9 || n >= sizeof(seen[0]) || strcmp(e->d_name + n - 8, ".desktop"))
                continue;
            int again = 0;
            for (int i = 0; i < nseen && !again; i++)
                again = !strcmp(seen[i], e->d_name);
            if (again)
                continue;
            strcpy(seen[nseen++], e->d_name);
            int listed = 0;
            for (int i = 0; i < nfound && !listed; i++)
                listed = !strcmp(found[i].id, e->d_name);
            char file[600], name[NAME_ROOM], command[COMMAND_MAX], icon[256];
            snprintf(file, sizeof(file), "%s/%s", folders[k], e->d_name);
            if (listed || !read_entry(file, name, command, icon, sizeof(icon)))
                continue;
            fresh[nfresh].id = strdup(e->d_name);
            fresh[nfresh].name = strdup(name);
            fresh[nfresh].command = strdup(command);
            fresh[nfresh].icon = strdup(icon);
            if (fresh[nfresh].id && fresh[nfresh].name && fresh[nfresh].command && fresh[nfresh].icon)
                nfresh++;
        }
        if (d)
            closedir(d);
    }
    if (nfresh)
        qsort(fresh, (size_t)nfresh, sizeof(*fresh), by_name);
    for (int i = 0; i < nfresh; i++) {
        int full = nfound == APPS_MAX || builtin_app_count == APPS_MAX;
        if (!full) {
            snprintf(found[nfound].id, sizeof(found[0].id), "%s", fresh[i].id);
            snprintf(found[nfound].name, sizeof(found[0].name), "%s", fresh[i].name);
            snprintf(found[nfound].command, sizeof(found[0].command), "%s", fresh[i].command);
            snprintf(found[nfound].lkx, sizeof(found[0].lkx), "desktop/%d", nfound);
            /* Its own picture, or (none that can be read) its first letter. */
            struct icon *own_icon = &found[nfound].icon;
            own_icon->name = found[nfound].lkx;
            int pictured = appicon_load(fresh[i].icon, own_icon);
            struct app a = { .name = found[nfound].name, .icon = pictured ? found[nfound].lkx : "",
                             .lkx = found[nfound].lkx,
                             .width = 760, .height = 480 };
            if (!apps_add(&a)) {
                nfound++;
                kprintf("apps: %s (installed on Debian)\n", a.name);
            }
        } else {
            kdebugf("apps: no room for %s\n", fresh[i].name);
        }
        free(fresh[i].id), free(fresh[i].name), free(fresh[i].command), free(fresh[i].icon);
    }
    free(fresh);
}

#endif
