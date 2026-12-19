#include "ui.h"
#include "fonts.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

// The phone app's light colours (phonemote/common PhoneMoteColors.kt).
#define SHELL 0xF3F3F1
#define ON_BACKGROUND 0x1C1B1F
#define ON_SURFACE_VARIANT 0x44474F
#define CARD 0xFFFFFF
#define WII_BLUE 0x1A5CFF
#define BLACK 0x000000
#define WHITE 0xFFFFFF

// Layout is in logical pixels: 480 tall, 640 wide (853 on a 16:9 Wii).
#define LOGICAL_HEIGHT 480.0f
#define CARD_WIDTH 560.0f

static const char *SUBTITLE_SEARCH = "Open the app on your phone and sync with Wii";
static const char *SUBTITLE_DONE = "Press any button to exit";
static const char *SUBTITLE_FAILED = "Bluetooth didn't start. Press any button to exit";
static const char *DEVICES_HEADER = "Nearby Bluetooth devices";
static const char *SEARCHING = "Searching...";
static const char *GAMES_ONLY =
    "PhoneMote works in games and the Wii Menu, but not inside some homebrew apps, like the Homebrew Channel";

static int pixelWidth, pixelHeight;
static float logicalWidth, scaleX, scaleY, edge;
static uint32_t *background;
static uint32_t *target;

// sqrtf is much cheaper than hypotf on the Wii's CPU.
static float length(float x, float y) { return sqrtf(x * x + y * y); }
static float clamp01(float v) { return v < 0 ? 0 : v > 1 ? 1 : v; }
static float progress(float t, float start, float duration) { return clamp01((t - start) / duration); }
static float easeOut(float t) { return 1 - (1 - t) * (1 - t) * (1 - t); }
static float easeInOut(float t) { return t < 0.5f ? 4 * t * t * t : 1 - powf(-2 * t + 2, 3) / 2; }
static float easeOutBack(float t) { float c = 1.7f; return 1 + (c + 1) * powf(t - 1, 3) + c * powf(t - 1, 2); }
static float lerp(float a, float b, float t) { return a + (b - a) * t; }

static void blend(uint32_t *pixel, uint32_t color, float alpha) {
    if (alpha <= 0.002f) return;
    int a = alpha >= 1 ? 256 : (int)(alpha * 256);
    uint32_t d = *pixel;
    uint32_t r = (((d >> 16) & 255) * (256 - a) + ((color >> 16) & 255) * a) >> 8;
    uint32_t g = (((d >> 8) & 255) * (256 - a) + ((color >> 8) & 255) * a) >> 8;
    uint32_t b = ((d & 255) * (256 - a) + (color & 255) * a) >> 8;
    *pixel = (r << 16) | (g << 8) | b;
}

// --- shapes, as signed distances (negative inside) --------------------------------------------

typedef enum { BOX, CIRCLE, RING, ARC, CHECK, SEGMENT } Kind;
typedef struct {
    Kind kind;
    float cx, cy;       // centre
    float halfW, halfH; // BOX
    float radius;       // BOX corner, CIRCLE, RING, ARC, CHECK size
    float thickness;    // RING, ARC, CHECK, SEGMENT
    float start, sweep; // ARC, radians
    float amount;       // CHECK: how much of the tick is drawn, 0..1
    float x2, y2;       // SEGMENT end (cx, cy is its start)
} Shape;

static float segmentDistance(float px, float py, float ax, float ay, float bx, float by) {
    float dx = bx - ax, dy = by - ay;
    float len2 = dx * dx + dy * dy;
    float t = len2 > 0 ? clamp01(((px - ax) * dx + (py - ay) * dy) / len2) : 0;
    return length(px - ax - dx * t, py - ay - dy * t);
}

static float distance(const Shape *s, float x, float y) {
    float px = x - s->cx, py = y - s->cy;
    switch (s->kind) {
    case BOX: {
        float qx = fabsf(px) - s->halfW + s->radius, qy = fabsf(py) - s->halfH + s->radius;
        float outside = length(fmaxf(qx, 0), fmaxf(qy, 0));
        return outside + fminf(fmaxf(qx, qy), 0) - s->radius;
    }
    case CIRCLE: return length(px, py) - s->radius;
    case RING: return fabsf(length(px, py) - s->radius) - s->thickness / 2;
    case ARC: {
        float angle = atan2f(py, px) - s->start;
        angle = fmodf(angle, 2 * (float)M_PI);
        if (angle < 0) angle += 2 * (float)M_PI;
        if (angle <= s->sweep) return fabsf(length(px, py) - s->radius) - s->thickness / 2;
        float end = s->start + s->sweep;
        float d0 = length(px - cosf(s->start) * s->radius, py - sinf(s->start) * s->radius);
        float d1 = length(px - cosf(end) * s->radius, py - sinf(end) * s->radius);
        return fminf(d0, d1) - s->thickness / 2;
    }
    case CHECK: {
        // The tick of Material's check_circle, in units of the circle's radius.
        float r = s->radius;
        float ax = -0.40f * r, ay = 0.02f * r, bx = -0.13f * r, by = 0.29f * r, cx = 0.40f * r, cy = -0.25f * r;
        float first = length(bx - ax, by - ay), second = length(cx - bx, cy - by);
        float drawn = s->amount * (first + second);
        if (drawn <= 0) return 1e9f;
        if (drawn <= first) {
            float t = drawn / first;
            return segmentDistance(px, py, ax, ay, ax + (bx - ax) * t, ay + (by - ay) * t) - s->thickness / 2;
        }
        float t = (drawn - first) / second;
        float d = fminf(segmentDistance(px, py, ax, ay, bx, by),
                        segmentDistance(px, py, bx, by, bx + (cx - bx) * t, by + (cy - by) * t));
        return d - s->thickness / 2;
    }
    case SEGMENT: return segmentDistance(x, y, s->cx, s->cy, s->x2, s->y2) - s->thickness / 2;
    }
    return 1e9f;
}

// softness: how many logical pixels the edge fades over (anti-aliasing, or a shadow's blur).
static void fillShape(const Shape *s, float left, float top, float right, float bottom,
                      uint32_t color, float alpha, float softness) {
    if (alpha <= 0) return;
    int x0 = (int)floorf(left / scaleX), x1 = (int)ceilf(right / scaleX);
    int y0 = (int)floorf(top / scaleY), y1 = (int)ceilf(bottom / scaleY);
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > pixelWidth) x1 = pixelWidth;
    if (y1 > pixelHeight) y1 = pixelHeight;
    float perSoftness = 1 / softness;
    for (int py = y0; py < y1; py++) {
        float ly = (py + 0.5f) * scaleY;
        uint32_t *row = target + py * pixelWidth;
        for (int px = x0; px < x1; px++) {
            float coverage = clamp01(0.5f - distance(s, (px + 0.5f) * scaleX, ly) * perSoftness);
            if (coverage > 0) blend(&row[px], color, alpha * coverage * coverage * (3 - 2 * coverage));
        }
    }
}

static void fill(const Shape *s, uint32_t color, float alpha) {
    float reach = s->kind == BOX ? fmaxf(s->halfW, s->halfH) : s->radius + s->thickness;
    if (s->kind == BOX) {
        fillShape(s, s->cx - s->halfW - 2, s->cy - s->halfH - 2, s->cx + s->halfW + 2, s->cy + s->halfH + 2, color, alpha, edge);
    } else if (s->kind == SEGMENT) {
        float pad = s->thickness + 2;
        fillShape(s, fminf(s->cx, s->x2) - pad, fminf(s->cy, s->y2) - pad, fmaxf(s->cx, s->x2) + pad,
                  fmaxf(s->cy, s->y2) + pad, color, alpha, edge);
    } else {
        fillShape(s, s->cx - reach - 2, s->cy - reach - 2, s->cx + reach + 2, s->cy + reach + 2, color, alpha, edge);
    }
}

static Shape box(float left, float top, float width, float height, float radius) {
    Shape s = {BOX};
    s.cx = left + width / 2;
    s.cy = top + height / 2;
    s.halfW = width / 2;
    s.halfH = height / 2;
    s.radius = radius;
    return s;
}

static void card(float left, float top, float width, float height, float alpha) {
    Shape shadow = box(left, top + 6, width, height, 24);
    fillShape(&shadow, left - 40, top - 30, left + width + 40, top + height + 50, BLACK, 0.10f * alpha, 30);
    Shape outline = box(left - 1, top - 1, width + 2, height + 2, 25);
    fill(&outline, BLACK, 0.06f * alpha);
    Shape surface = box(left, top, width, height, 24);
    fill(&surface, CARD, alpha);
}

static void spinner(float cx, float cy, float radius, float thickness, float time, float alpha) {
    // Material's indeterminate circle: the arc grows and shrinks while it turns.
    float cycle = fmodf(time, 1.333f) / 1.333f;
    float grow = 0.5f - 0.5f * cosf(cycle * 2 * (float)M_PI);
    Shape s = {ARC};
    s.cx = cx;
    s.cy = cy;
    s.radius = radius;
    s.thickness = thickness;
    s.sweep = 0.3f * (float)M_PI + 1.2f * (float)M_PI * grow;
    s.start = time * 1.6f * (float)M_PI + cycle * (float)M_PI;
    fill(&s, WII_BLUE, alpha);
}

static void infoIcon(float cx, float cy, uint32_t color, float alpha) {
    Shape ring = {RING};
    ring.cx = cx;
    ring.cy = cy;
    ring.radius = 9.5f;
    ring.thickness = 2;
    fill(&ring, color, alpha);
    Shape dot = {CIRCLE};
    dot.cx = cx;
    dot.cy = cy - 4.5f;
    dot.radius = 1.4f;
    fill(&dot, color, alpha);
    Shape bar = {SEGMENT};
    bar.cx = cx;
    bar.cy = cy - 0.5f;
    bar.x2 = cx;
    bar.y2 = cy + 4.8f;
    bar.thickness = 2;
    fill(&bar, color, alpha);
}

// --- text ---------------------------------------------------------------------------------------

static const Glyph *glyph(const Font *font, int c) {
    for (int i = 0; i < font->count; i++) if (font->glyphs[i].codepoint == c) return &font->glyphs[i];
    return NULL;
}

// Device names are UTF-8; the fonts only have ASCII, so anything else shows as '?'.
static int nextChar(const char **text) {
    unsigned char c = (unsigned char)**text;
    if (!c) return 0;
    (*text)++;
    if (c < 0x80) return c;
    while ((**text & 0xC0) == 0x80) (*text)++;
    return '?';
}

static float textWidth(const Font *font, const char *text, int length) {
    float width = 0;
    const char *end = length < 0 ? NULL : text + length;
    int c;
    while ((!end || text < end) && (c = nextChar(&text))) {
        const Glyph *g = glyph(font, c);
        if (g) width += g->advance16 / 16.0f;
    }
    return width;
}

static float sample(const Font *font, const Glyph *g, float u, float v) {
    int x0 = (int)floorf(u), y0 = (int)floorf(v);
    float fx = u - x0, fy = v - y0;
    float total = 0;
    for (int dy = 0; dy < 2; dy++)
        for (int dx = 0; dx < 2; dx++) {
            int x = x0 + dx, y = y0 + dy;
            if (x < 0 || y < 0 || x >= g->width || y >= g->height) continue;
            float weight = (dx ? fx : 1 - fx) * (dy ? fy : 1 - fy);
            total += weight * font->data[g->offset + y * g->width + x];
        }
    return total / 255.0f;
}

static void drawText(const Font *font, const char *text, int length, float x, float baseline,
                     uint32_t color, float alpha) {
    if (alpha <= 0) return;
    const char *end = length < 0 ? NULL : text + length;
    float pen = roundf(x);
    baseline = roundf(baseline);
    int c;
    while ((!end || text < end) && (c = nextChar(&text))) {
        const Glyph *g = glyph(font, c);
        if (!g) continue;
        float left = pen + g->left, top = baseline + g->top;
        int x0 = (int)floorf(left / scaleX), x1 = (int)ceilf((left + g->width) / scaleX);
        int y0 = (int)floorf(top / scaleY), y1 = (int)ceilf((top + g->height) / scaleY);
        for (int py = y0 < 0 ? 0 : y0; py < y1 && py < pixelHeight; py++) {
            float v = (py + 0.5f) * scaleY - top - 0.5f;
            for (int px = x0 < 0 ? 0 : x0; px < x1 && px < pixelWidth; px++) {
                float coverage = sample(font, g, (px + 0.5f) * scaleX - left - 0.5f, v);
                if (coverage > 0) blend(&target[py * pixelWidth + px], color, alpha * coverage);
            }
        }
        pen += g->advance16 / 16.0f;
    }
}

static void drawCentered(const Font *font, const char *text, float cx, float baseline, uint32_t color, float alpha) {
    drawText(font, text, -1, cx - textWidth(font, text, -1) / 2, baseline, color, alpha);
}

// Cuts a name that doesn't fit and ends it with "...".
static void drawFitted(const Font *font, const char *text, float x, float baseline, float maxWidth,
                       uint32_t color, float alpha) {
    if (textWidth(font, text, -1) <= maxWidth) {
        drawText(font, text, -1, x, baseline, color, alpha);
        return;
    }
    float room = maxWidth - textWidth(font, "...", -1);
    int length = 0;
    for (const char *p = text; *p;) {
        const char *next = p;
        nextChar(&next);
        if (textWidth(font, text, (int)(next - text)) > room) break;
        length = (int)(next - text);
        p = next;
    }
    drawText(font, text, length, x, baseline, color, alpha);
    drawText(font, "...", -1, x + textWidth(font, text, length), baseline, color, alpha);
}

// Splits text into lines no wider than maxWidth; returns how many (at most maxLines).
static int wrap(const Font *font, const char *text, float maxWidth, int starts[], int lengths[], int maxLines) {
    int lines = 0, start = 0, lastBreak = -1;
    int total = (int)strlen(text);
    for (int i = 0; i <= total && lines < maxLines; i++) {
        if (i < total && text[i] != ' ') continue;
        if (textWidth(font, text + start, i - start) > maxWidth && lastBreak > start) {
            starts[lines] = start;
            lengths[lines++] = lastBreak - start;
            start = lastBreak + 1;
        }
        lastBreak = i;
        if (i == total && lines < maxLines) {
            starts[lines] = start;
            lengths[lines++] = total - start;
        }
    }
    return lines;
}

// --- screen -------------------------------------------------------------------------------------

// Scan lines like the phone's splash: 1 px every 4, fading out towards every edge.
static void drawBackground(void) {
    const float fade = 0.22f;
    for (int py = 0; py < pixelHeight; py++) {
        float top = py * scaleY, bottom = (py + 1) * scaleY;
        float coverage = 0;
        for (float line = floorf(top / 4) * 4; line < bottom; line += 4)
            coverage += fmaxf(0, fminf(bottom, line + 1) - fmaxf(top, line));
        coverage /= scaleY;
        float fraction = (top + bottom) / 2 / LOGICAL_HEIGHT;
        float vertical = clamp01(fminf(fraction, 1 - fraction) / fade);
        for (int px = 0; px < pixelWidth; px++) {
            uint32_t *pixel = &background[py * pixelWidth + px];
            *pixel = SHELL;
            float across = (px + 0.5f) / pixelWidth;
            float horizontal = clamp01(fminf(across, 1 - across) / fade);
            blend(pixel, ON_BACKGROUND, 0.08f * coverage * vertical * horizontal);
        }
    }
}

void uiInit(int width, int height, int widescreen) {
    pixelWidth = width;
    pixelHeight = height;
    logicalWidth = widescreen ? 640.0f * 4 / 3 : 640.0f;
    scaleX = logicalWidth / width;
    scaleY = LOGICAL_HEIGHT / height;
    edge = fmaxf(scaleX, scaleY);
    background = malloc(sizeof(uint32_t) * width * height);
    target = background;
    drawBackground();
}

static void devicesCard(const UiState *state, float cx, float top, float alpha, float time) {
    float left = cx - CARD_WIDTH / 2;
    float rowHeight = 38, header = 50;
    card(left, top, CARD_WIDTH, header + UI_MAX_DEVICES * rowHeight + 10, alpha);
    drawText(&fontLabel, DEVICES_HEADER, -1, left + 24, top + 32, ON_SURFACE_VARIANT, alpha);
    spinner(left + CARD_WIDTH - 32, top + 26, 8, 2.5f, time, alpha);

    int listed = state->deviceCount < UI_MAX_DEVICES ? state->deviceCount : UI_MAX_DEVICES;
    if (listed == 0) {
        drawCentered(&fontItem, SEARCHING, cx, top + header + 2 * rowHeight + 4, ON_SURFACE_VARIANT, alpha);
        return;
    }
    for (int i = 0; i < listed; i++) {
        float rowTop = top + header + i * rowHeight;
        Shape divider = box(left + 24, rowTop, CARD_WIDTH - 48, 1, 0);
        fill(&divider, BLACK, 0.07f * alpha);
        char more[32];
        const char *name = state->devices[i];
        if (i == UI_MAX_DEVICES - 1 && state->deviceCount > UI_MAX_DEVICES) {
            strcpy(more, "and ");
            int others = state->deviceCount - (UI_MAX_DEVICES - 1);
            char digits[12];
            int n = 0;
            do { digits[n++] = (char)('0' + others % 10); others /= 10; } while (others);
            int at = 4;
            while (n) more[at++] = digits[--n];
            strcpy(more + at, " more");
            name = more;
        }
        drawFitted(&fontItem, name ? name : "", left + 24, rowTop + 26, CARD_WIDTH - 48,
                   name == more ? ON_SURFACE_VARIANT : ON_BACKGROUND, alpha);
    }
}

static void infoCard(float cx, float top, float alpha) {
    float left = cx - CARD_WIDTH / 2;
    float textLeft = left + 58, textWidthMax = CARD_WIDTH - 58 - 24, lineHeight = 25;
    int starts[4], lengths[4];
    int lines = wrap(&fontLabel, GAMES_ONLY, textWidthMax, starts, lengths, 4);
    float padding = 18;
    card(left, top, CARD_WIDTH, padding * 2 + lines * lineHeight - 4, alpha);
    infoIcon(left + 32, top + padding + 8, ON_SURFACE_VARIANT, alpha);
    for (int i = 0; i < lines; i++)
        drawText(&fontLabel, GAMES_ONLY + starts[i], lengths[i], textLeft, top + padding + 15 + i * lineHeight,
                 ON_SURFACE_VARIANT, alpha);
}

static void checkmark(float cx, float cy, float radius, float tick, float alpha) {
    Shape circle = {CIRCLE};
    circle.cx = cx;
    circle.cy = cy;
    circle.radius = radius;
    fill(&circle, WII_BLUE, alpha);
    Shape check = {CHECK};
    check.cx = cx;
    check.cy = cy;
    check.radius = radius;
    check.thickness = radius * 0.17f;
    check.amount = tick;
    fill(&check, WHITE, alpha);
}

void uiRender(uint32_t *pixels, const UiState *state) {
    memcpy(pixels, background, sizeof(uint32_t) * pixelWidth * pixelHeight);
    target = pixels;
    float cx = logicalWidth / 2, t = state->phaseTime;

    drawCentered(&fontTitle, "PhoneMote", cx, 112, ON_BACKGROUND, 1);

    float subtitleY = 156;
    switch (state->phase) {
    case UI_STARTING:
    case UI_SEARCHING: {
        drawCentered(&fontBody, SUBTITLE_SEARCH, cx, subtitleY, ON_SURFACE_VARIANT, 1);
        float shown = easeOut(progress(t, 0, 0.35f));
        devicesCard(state, cx, 196 + (1 - shown) * 16, shown, state->time);
        break;
    }
    case UI_PAIRING: {
        drawCentered(&fontBody, SUBTITLE_SEARCH, cx, subtitleY, ON_SURFACE_VARIANT, 1);
        devicesCard(state, cx, 196, 1 - easeOut(progress(t, 0, 0.25f)), state->time);
        float shown = easeOut(progress(t, 0.15f, 0.3f));
        spinner(cx, 290, 26 + 8 * shown, 6, state->time, shown);
        break;
    }
    case UI_PAIRED: {
        float moved = easeInOut(progress(t, 1.4f, 0.6f));
        drawCentered(&fontBody, SUBTITLE_SEARCH, cx, subtitleY, ON_SURFACE_VARIANT, 1 - progress(t, 1.4f, 0.25f));
        drawCentered(&fontBody, SUBTITLE_DONE, cx, subtitleY, ON_SURFACE_VARIANT, easeOut(progress(t, 1.65f, 0.3f)));
        spinner(cx, 290, 34, 6, state->time, 1 - progress(t, 0, 0.2f));
        float grown = easeOutBack(progress(t, 0.1f, 0.45f));
        float radius = lerp(64, 28, moved) * grown;
        if (radius > 0) checkmark(cx, lerp(272, 296, moved), radius, easeInOut(progress(t, 0.35f, 0.4f)), clamp01(grown * 2));
        float info = easeOut(progress(t, 1.8f, 0.45f));
        infoCard(cx, 344 + (1 - info) * 16, info);
        break;
    }
    case UI_FAILED:
        drawCentered(&fontBody, SUBTITLE_FAILED, cx, subtitleY, ON_SURFACE_VARIANT, 1);
        break;
    }
}
