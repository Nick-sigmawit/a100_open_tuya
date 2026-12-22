#include "tuya_cloud_types.h"
#if BOARD_CHOICE_TUYA_T5AI_BOARD_JD9855
#include "tal_api.h"
#include "a100_media.h"
#include <string.h>
#include <stdlib.h>

// Use the SDK's byte-buffer LodePNG decoder without a graphics context.
// The v9 LVGL adapter instead allocates draw buffers owned by the UI task.
#define LVGL_SRC_H
#define LV_USE_PNG 1
#define LODEPNG_NO_COMPILE_DISK
#define LODEPNG_NO_COMPILE_ENCODER
#define LODEPNG_NO_COMPILE_ANCILLARY_CHUNKS
#define LODEPNG_NO_COMPILE_ERROR_TEXT
#define LODEPNG_MAX_ALLOC (3u * 1024 * 1024)
#define lv_mem_alloc tal_psram_malloc
#define lv_mem_realloc tal_psram_realloc
#define lv_mem_free tal_psram_free
#define lv_memcpy memcpy
#define lv_memset memset
#define LV_UNUSED(x) ((void)(x))
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#include "../../../../src/third_party/liblvgl/v8/lvgl/src/extra/libs/png/lodepng.c"
#pragma GCC diagnostic pop
#include "../../../../src/system/tal_image/src/tjpgd/tjpgd.c"

typedef struct {
    const uint8_t *p, *end;
    uint32_t *pixels;
} jpeg_input_t;

static size_t jpeg_read(JDEC *jd, uint8_t *out, size_t size)
{
    jpeg_input_t *in = jd->device;
    if (size > (size_t)(in->end - in->p)) size = in->end - in->p;
    if (out) memcpy(out, in->p, size);
    in->p += size;
    return size;
}

static int jpeg_output(JDEC *jd, void *buf, JRECT *rect)
{
    jpeg_input_t *in = jd->device;
    // Tuya's TJpgDec writes B, G, R bytes in jd_mcu_output (JD_FORMAT 0).
    // LVGL needs 0xAARRGGBB, the same layout as our PNG and GIF decoders.
    uint8_t *bgr = buf;
    if (rect->right >= jd->width || rect->bottom >= jd->height) return 0;
    for (unsigned y = rect->top; y <= rect->bottom; y++) {
        for (unsigned x = rect->left; x <= rect->right; x++, bgr += 3)
            in->pixels[y * jd->width + x] = 0xff000000u | bgr[2] << 16 | bgr[1] << 8 | bgr[0];
    }
    return 1;
}

static bool fits(unsigned w, unsigned h)
{
    return w && h && w <= 1024 && h <= 1024 && w * h <= 640 * 640;
}

// Bounded GIF reader. Validate every frame before promoting the file.
// Keep only the composited canvas and the optional disposal-3 backup.
typedef struct {
    uint8_t *data;
    const uint8_t *p, *end, *start, *global;
    unsigned colors, disposal, x, y, w, h;
    uint32_t *backup;
    uint16_t prefix[4096];
    uint8_t suffix[4096], stack[4097];
} movie_t;

static unsigned word(const uint8_t *p) { return p[0] | (p[1] << 8); }

static const uint8_t *take(movie_t *g, unsigned n)
{
    if ((size_t)(g->end - g->p) < n) return NULL;
    g->p += n;
    return g->p - n;
}

static bool blocks(movie_t *g)
{
    while (g->p < g->end) {
        unsigned n = *g->p++;
        if (!n) return true;
        if (!take(g, n)) return false;
    }
    return false;
}

static bool raster(movie_t *g, a100_media_t *im, const uint8_t *pal, unsigned colors, int clear_pixel, bool interlace)
{
    if (!pal || g->p == g->end) return false;
    unsigned base = *g->p++;
    if (base < 2 || base > 8) return false;
    unsigned reset = 1u << base, width = base + 1, next = reset + 2;
    unsigned bits = 0, value = 0, left = 0, prev = 4096, first = 0, pos = 0, row = 0, pass = 0;
    static const unsigned steps[] = {8,8,4,2}, starts[] = {0,4,2,1};
    for (;;) {
        while (bits < width) {
            if (!left) {
                if (g->p == g->end || !(left = *g->p++) || g->end - g->p < left) return false;
            }
            left--;
            value |= (unsigned)*g->p++ << bits;
            bits += 8;
        }
        unsigned code = value & ((1u << width) - 1);
        value >>= width;
        bits -= width;
        if (code == reset) {
            next = reset + 2;
            width = base + 1;
            prev = 4096;
            continue;
        }
        if (code == reset + 1) return pos == g->w * g->h && take(g, left) && blocks(g);
        if (code > next || (prev == 4096 && code >= reset)) return false;
        unsigned ref = code, top = 0;
        if (code == next) {
            g->stack[top++] = first;
            ref = prev;
        }
        while (ref >= reset) {
            if (ref >= next || top >= 4096) return false;
            g->stack[top++] = g->suffix[ref];
            ref = g->prefix[ref];
        }
        first = ref;
        g->stack[top++] = first;
        if (prev != 4096 && next < 4096) {
            g->prefix[next] = prev;
            g->suffix[next++] = first;
            if (next == (1u << width) && width < 12) width++;
        }
        prev = code;
        while (top) {
            unsigned index = g->stack[--top];
            if (row >= g->h || index >= colors) return false;
            const uint8_t *rgb = pal + index * 3;
            if ((int)index != clear_pixel)
                im->pixels[(g->y + row) * im->width + g->x + pos % g->w] =
                    0xff000000u | rgb[0] << 16 | rgb[1] << 8 | rgb[2];
            if (++pos % g->w == 0) {
                row += interlace ? steps[pass] : 1;
                while (interlace && row >= g->h && pass < 3) row = starts[++pass];
            }
        }
    }
}

static int frame(a100_media_t *im)
{
    movie_t *g = im->animation;
    unsigned disposal = 0, delay = 100;
    int transparent = -1;
    unsigned bytes = im->width * im->height * 4;
    while (g->p < g->end) {
        unsigned tag = *g->p++;
        if (tag == 0x3b) return g->p == g->end ? 0 : -1;
        if (tag == 0x21 && g->p < g->end) {
            if (*g->p++ == 0xf9) {
                const uint8_t *e = take(g, 6);
                if (!e || e[0] != 4 || e[5]) return -1;
                transparent = e[1] & 1 ? e[4] : -1;
                disposal = (e[1] >> 2) & 7;
                delay = word(e + 2) * 10;
            } else if (!blocks(g)) return -1;
            continue;
        }
        if (tag != 0x2c) return -1;
        const uint8_t *d = take(g, 9);
        if (!d) return -1;
        if (g->disposal == 2) {
            for (unsigned j = 0; j < g->h; j++)
                memset(im->pixels + (g->y + j) * im->width + g->x, 0, 4 * g->w);
        } else if (g->disposal == 3) memcpy(im->pixels, g->backup, bytes);
        if (disposal == 3) {
            if (!g->backup) g->backup = tal_psram_malloc(bytes);
            if (!g->backup) return -1;
            memcpy(g->backup, im->pixels, bytes);
        }
        g->disposal = disposal;
        g->x = word(d); g->y = word(d + 2);
        g->w = word(d + 4); g->h = word(d + 6);
        if (!g->w || !g->h || g->x + g->w > im->width || g->y + g->h > im->height) return -1;
        unsigned n = d[8] & 128 ? 2u << (d[8] & 7) : g->colors;
        const uint8_t *pal = d[8] & 128 ? take(g, n * 3) : g->global;
        if (!raster(g, im, pal, n, transparent, d[8] & 64)) return -1;
        return delay < 50 ? 50 : delay;
    }
    return -1;
}

int a100_media_next(a100_media_t *im)
{
    movie_t *g = im->animation;
    if (!g) return 0;
    int ms = frame(im);
    if (ms) return ms;
    g->p = g->start;
    g->disposal = 0;
    memset(im->pixels, 0, im->width * im->height * 4);
    return frame(im);
}

void a100_media_free(a100_media_t *im)
{
    if (!im) return;
    movie_t *g = im->animation;
    if (g) {
        if (g->backup) tal_psram_free(g->backup);
        tal_psram_free(g->data);
        tal_psram_free(g);
    }
    if (im->pixels) tal_psram_free(im->pixels);
    tal_psram_free(im);
}

static bool movie(a100_media_t *im, uint8_t *data, unsigned size, bool validate)
{
    movie_t *g = im->animation;
    im->width = word(data + 6);
    im->height = word(data + 8);
    if (!fits(im->width, im->height)) return false;
    unsigned bytes = im->width * im->height * 4;
    im->pixels = tal_psram_malloc(bytes);
    if (!im->pixels) return false;
    memset(im->pixels, 0, bytes);
    g->p = data + 13;
    g->end = data + size;
    if (data[10] & 128) {
        g->colors = 2u << (data[10] & 7);
        g->global = take(g, g->colors * 3);
        if (!g->global) return false;
    }
    g->start = g->p;
    if (!validate) return a100_media_next(im) > 0;
    int rc;
    unsigned count = 0;
    while ((rc = frame(im)) > 0) {
        if (++count > 500 || count * (bytes / 4) > 48000000u) return false;
        if (!(count % 4)) tal_system_sleep(1);
    }
    return count && rc == 0;
}

// Takes ownership of the encoded buffer even on failure.
a100_media_t *a100_media_decode(uint8_t *data, unsigned size, bool validate)
{
    a100_media_t *im = tal_psram_malloc(sizeof(*im));
    bool ok = false;
    if (!im) { tal_psram_free(data); return NULL; }
    memset(im, 0, sizeof(*im));
    if (size >= 14 && (!memcmp(data,"GIF89a",6) || !memcmp(data,"GIF87a",6))) {
        movie_t *g = tal_psram_malloc(sizeof(*g));
        if (g) {
            memset(g, 0, sizeof(*g));
            im->animation = g;
            g->data = data;
            ok = movie(im, data, size, validate);
            data = NULL;
        }
    } else if (size > 32 && data[0] == 137 && !memcmp(data + 1,"PNG",3)) {
        unsigned w, h;
        LodePNGState state;
        lodepng_state_init(&state);
        unsigned char *rgba = NULL;
        if (!lodepng_inspect(&w, &h, &state, data, size) && fits(w,h) &&
            !lodepng_decode32(&rgba, &w, &h, data, size)) {
            im->width = w; im->height = h;
            for (unsigned i = 0; i < w*h*4; i += 4) {
                uint8_t r = rgba[i]; rgba[i] = rgba[i+2]; rgba[i+2] = r;
            }
            ok = true;
        }
        im->pixels = (uint32_t *)rgba;
        lodepng_state_cleanup(&state);
    } else if (size > 4 && data[0] == 255 && data[1] == 216 && data[size-2] == 255 && data[size-1] == 217) {
        JDEC jd = {0};
        jpeg_input_t in = {data, data + size, NULL};
        void *work = tal_psram_malloc(8192);
        if (work && jd_prepare(&jd, jpeg_read, work, 8192, &in) == JDR_OK && fits(jd.width,jd.height)) {
            im->width = jd.width; im->height = jd.height;
            im->pixels = in.pixels = tal_psram_malloc(jd.width * jd.height * 4);
            ok = im->pixels && jd_decomp(&jd, jpeg_output, 0) == JDR_OK;
        }
        if (work) tal_psram_free(work);
    }
    if (data) tal_psram_free(data);
    if (ok) return im;
    a100_media_free(im);
    return NULL;
}
#endif
