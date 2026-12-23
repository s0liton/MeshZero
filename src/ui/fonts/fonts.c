/* SPDX-License-Identifier: GPL-3.0-only */
#include "ui/fonts/fonts.h"

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>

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

static void* read_file(const char* path, size_t* size)
{
    FILE* f = fopen(path, "rb");
    if (!f) return NULL;
    void* data = NULL;
    if (fseek(f, 0, SEEK_END) == 0) {
        const long len = ftell(f);
        if (len > 0 && fseek(f, 0, SEEK_SET) == 0) {
            data = malloc((size_t)len);
            if (data && fread(data, 1, (size_t)len, f) != (size_t)len) {
                free(data);
                data = NULL;
            }
            *size = (size_t)len;
        }
    }
    fclose(f);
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
    /* The buffers back the fonts for the life of the process. */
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
