/* The art folder (pc_art.h): <name>.bin files of 16-bit words as they go to video memory, little-endian. Read once,
 * when first asked for. A set counts only whole, so that no picture is shown with another's colours. */

#include <stdio.h>
#include <string.h>
#include <SDL3/SDL.h>
#include "pc_art.h"

typedef struct ArtFile {
    const char *name;
    int set, bytes;
    void *data;
} ArtFile;

/* Six pictures in each: 4-bit pixels, or their 16 colours. */
static ArtFile sFiles[] = {
    {"boss_portraits", 0, 6 * 588 * 2, NULL},       {"boss_portrait_cluts", 0, 6 * 16 * 2, NULL},
    {"boss_badges", 0, 6 * 320 * 2, NULL},          {"boss_badge_cluts", 0, 6 * 16 * 2, NULL},
    {"boss_portraits_large", 0, 6 * 966 * 2, NULL}, {"boss_badges_large", 0, 6 * 540 * 2, NULL},
    {"portraits", 1, 6 * 966 * 2, NULL},            {"portrait_cluts", 1, 6 * 16 * 2, NULL},
    {"badges", 1, 6 * 540 * 2, NULL},               {"badge_cluts", 1, 6 * 16 * 2, NULL},
};
#define FILES ((int)(sizeof(sFiles) / sizeof(sFiles[0])))
static int sWhole[2];

static void Load(void)
{
    const char *folder = SDL_getenv("DOJO_ART_DIR"), *base = SDL_GetBasePath();
    int i;
    sWhole[0] = sWhole[1] = 1;
    for (i = 0; i < FILES; i++) {
        char path[1024];
        size_t size = 0;
        if (folder) {
            snprintf(path, sizeof(path), "%s/%s.bin", folder, sFiles[i].name);
        } else {
            snprintf(path, sizeof(path), "%sart/%s.bin", base ? base : "", sFiles[i].name);
        }
        sFiles[i].data = SDL_LoadFile(path, &size);
        if (!sFiles[i].data || size != (size_t)sFiles[i].bytes) {
            sWhole[sFiles[i].set] = 0;
        }
    }
    fprintf(stderr, "art: bosses %s, portraits %s\n", sWhole[0] ? "loaded" : "none", sWhole[1] ? "loaded" : "none");
}

const unsigned short *PcArt(const char *name, int bytes)
{
    static int loaded;
    int i;
    if (!loaded) {
        loaded = 1;
        Load();
    }
    for (i = 0; i < FILES; i++) {
        if (strcmp(name, sFiles[i].name) == 0) {
            return sWhole[sFiles[i].set] && bytes == sFiles[i].bytes ? sFiles[i].data : NULL;
        }
    }
    return NULL;
}
