/* LiteKern X on Debian — installed apps' icons (see platform/appicon.h).
 *
 * The shell is root: it reads only from the system's own folders, which
 * packages fill, and decodes with Files' PNG decoder, which checks every
 * read. An icon bigger than the dock's is shrunk to 48x48. */
#ifdef LKX_WAYLAND

#include "platform/appicon.h"
#include "apps/files/image.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#define SIDE        48
#define SIDE_MAX    512
#define BYTES_MAX   (1024u * 1024)
#define BLOCKS      32

/* The decoder's memory: all given back once the picture has been copied. */
static void *blocks[BLOCKS];
static int nblocks;
static uint32_t given;

static void *take(uint32_t n)
{
    if (nblocks == BLOCKS || n > 8u * 1024 * 1024 || given + n > 16u * 1024 * 1024)
        return 0;
    void *p = aligned_alloc(16, (n + 15u) & ~15u);
    if (p) {
        memset(p, 0, n);
        blocks[nblocks++] = p;
        given += n;
    }
    return p;
}

static void give_back(void)
{
    while (nblocks)
        free(blocks[--nblocks]);
    given = 0;
}

/* To SIDE x SIDE: each pixel the average of those under it, weighed by how
 * solid they are, so that see-through edges don't turn dark. */
static uint32_t *to_side(const struct image *in)
{
    uint32_t *out = malloc(SIDE * SIDE * 4);
    for (int y = 0; out && y < SIDE; y++) {
        int y0 = y * in->h / SIDE, y1 = (y + 1) * in->h / SIDE;
        y1 = y1 > y0 ? y1 : y0 + 1;
        for (int x = 0; x < SIDE; x++) {
            int x0 = x * in->w / SIDE, x1 = (x + 1) * in->w / SIDE;
            x1 = x1 > x0 ? x1 : x0 + 1;
            uint32_t a = 0, r = 0, g = 0, b = 0, n = 0;
            for (int sy = y0; sy < y1; sy++)
                for (int sx = x0; sx < x1; sx++, n++) {
                    uint32_t p = in->px[sy * in->w + sx], pa = p >> 24;
                    a += pa;
                    r += (p >> 16 & 0xff) * pa;
                    g += (p >> 8 & 0xff) * pa;
                    b += (p & 0xff) * pa;
                }
            out[y * SIDE + x] = a ? (a / n) << 24 | (r / a) << 16 | (g / a) << 8 | (b / a) : 0;
        }
    }
    return out;
}

static int load_file(const char *path, struct icon *out)
{
    struct stat st;
    if (stat(path, &st) || !S_ISREG(st.st_mode) || st.st_size < 8 || st.st_size > BYTES_MAX)
        return 0;
    FILE *f = fopen(path, "r");
    uint8_t *data = f ? malloc((size_t)st.st_size) : 0;
    size_t got = data ? fread(data, 1, (size_t)st.st_size, f) : 0;
    if (f)
        fclose(f);
    struct image im;
    const char *why;
    uint32_t *px = 0;
    if (got == (size_t)st.st_size && !image_decode(data, (uint32_t)got, take, &im, &why) &&
        im.w > 0 && im.h > 0 && im.w <= SIDE_MAX && im.h <= SIDE_MAX)
        px = to_side(&im);
    give_back();
    free(data);
    if (!px)
        return 0;
    out->w = out->h = SIDE;
    out->px = px;
    return 1;
}

static int system_png(const char *path)
{
    size_t n = strlen(path);
    return n > 4 && !strcmp(path + n - 4, ".png") && !strstr(path, "/../") &&
           (!strncmp(path, "/usr/share/", 11) || !strncmp(path, "/usr/local/share/", 17));
}

int appicon_load(const char *icon, struct icon *out)
{
    if (!icon[0])
        return 0;
    if (icon[0] == '/')
        return system_png(icon) && load_file(icon, out);
    if (strchr(icon, '/') || icon[0] == '.')
        return 0;
    /* The size that fits first, then bigger ones, to be shrunk. */
    static const char *const roots[] = { "/usr/local/share/icons/hicolor", "/usr/share/icons/hicolor" };
    static const int sizes[] = { 48, 64, 72, 96, 128, 256, 512, 32 };
    char path[512];
    for (unsigned s = 0; s < sizeof(sizes) / sizeof(sizes[0]); s++)
        for (unsigned r = 0; r < 2; r++)
            if ((size_t)snprintf(path, sizeof(path), "%s/%dx%d/apps/%s.png", roots[r], sizes[s], sizes[s],
                                 icon) < sizeof(path) && load_file(path, out))
                return 1;
    return (size_t)snprintf(path, sizeof(path), "/usr/share/pixmaps/%s.png", icon) < sizeof(path) &&
           load_file(path, out);
}

#endif
