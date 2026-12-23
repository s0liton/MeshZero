/* SPDX-License-Identifier: GPL-3.0-only */
#include "ui/fonts/fonts.h"

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

/*
 * ASCII and the UI symbols come from LVGL's pre-rendered Montserrat. Anything
 * else (accents, Cyrillic, Greek, ...) is rendered on demand from TrueType
 * files: Montserrat first so text keeps one typeface, then DejaVu Sans for
 * the wider character set, then Noto Sans KR for Hangul, then Noto Emoji
 * (single colour) for emoji.
 */

static lv_font_t g_main;
static lv_font_t g_small;
static bool g_ready = false;

/*
 * Mapped rather than read: only the parts of a face that are drawn are ever
 * loaded, so the 2.3 MB of Hangul costs next to nothing until Korean shows up,
 * and the pages can be dropped again under memory pressure.
 */
static void* read_file(const char* path, size_t* size)
{
    const int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return NULL;
    void* data = NULL;
    struct stat st;
    if (fstat(fd, &st) == 0 && st.st_size > 0) {
        data = mmap(NULL, (size_t)st.st_size, PROT_READ, MAP_PRIVATE, fd, 0);
        if (data == MAP_FAILED) {
            data = NULL;
        } else {
            *size = (size_t)st.st_size;
        }
    }
    close(fd);
    return data;
}

/* Looks in MESHZERO_FONT_DIR, the installed location and the build tree. */
static void* find_font(const char* name, size_t* size)
{
    const char* dirs[] = {getenv("MESHZERO_FONT_DIR"), "/usr/share/meshzero/fonts",
#ifdef MESHZERO_DEV_FONT_DIR
                          MESHZERO_DEV_FONT_DIR,
#endif
#ifdef MESHZERO_DEV_EMOJI_DIR
                          MESHZERO_DEV_EMOJI_DIR,
#endif
                          "/usr/share/fonts/truetype/dejavu"};
    for (size_t i = 0; i < sizeof(dirs) / sizeof(dirs[0]); ++i) {
        if (!dirs[i] || !dirs[i][0]) continue;
        char path[512];
        snprintf(path, sizeof(path), "%s/%s", dirs[i], name);
        void* data = read_file(path, size);
        if (data) return data;
    }
    return NULL;
}

typedef struct {
    const void* data;
    size_t size;
    int grow; /* pixels added to the text size, for faces that draw small */
} face_t;

/* Hangs the faces that were found behind base, in order. */
static void chain(lv_font_t* font, const lv_font_t* base, int size, const face_t* faces, size_t count)
{
    *font = *base;
#if LV_USE_TINY_TTF
    lv_font_t* tail = font;
    for (size_t i = 0; i < count; ++i) {
        if (!faces[i].data) continue;
        lv_font_t* ttf = lv_tiny_ttf_create_data(faces[i].data, faces[i].size, size + faces[i].grow);
        if (!ttf) continue;
        tail->fallback = ttf;
        tail           = ttf;
    }
#else
    (void)size;
    (void)faces;
    (void)count;
#endif
}

static void init(void)
{
    if (g_ready) return;
    g_ready = true;
    /* The mappings back the fonts for the life of the process. */
    face_t faces[] = {
        {NULL, 0, 0}, /* Montserrat */
        {NULL, 0, 0}, /* DejaVu Sans */
        {NULL, 0, 0}, /* Noto Sans KR, Hangul only */
        {NULL, 0, 1}, /* Noto Emoji */
    };
    const char* files[] = {"Montserrat-Medium.ttf", "DejaVuSans.ttf", "NotoSansKR-Hangul.ttf", "NotoEmoji-Medium.ttf"};
    const size_t count  = sizeof(faces) / sizeof(faces[0]);
    for (size_t i = 0; i < count; ++i) faces[i].data = find_font(files[i], &faces[i].size);
    chain(&g_main, &lv_font_montserrat_12, 12, faces, count);
    chain(&g_small, &lv_font_montserrat_10, 10, faces, count);
}

const lv_font_t* mz_font_main(void)
{
    init();
    return &g_main;
}

const lv_font_t* mz_font_small(void)
{
    init();
    return &g_small;
}
