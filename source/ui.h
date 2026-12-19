// The PhoneMote Pair screen, drawn in software into a 0xRRGGBB buffer. No libogc here, so it can
// also be built on a computer to preview frames.
#pragma once
#include <stdint.h>

typedef struct { int codepoint, width, height, left, top, advance16, offset; } Glyph;
typedef struct { const Glyph *glyphs; int count; const unsigned char *data; int size; } Font;

typedef enum { UI_STARTING, UI_SEARCHING, UI_PAIRING, UI_PAIRED, UI_FAILED } UiPhase;

#define UI_MAX_DEVICES 4

typedef struct {
    UiPhase phase;
    float phaseTime;  // seconds since the phase began
    float time;       // seconds since start
    int deviceCount;  // devices the last search found (may be more than are listed)
    const char *devices[UI_MAX_DEVICES];
} UiState;

// widescreen: the Wii is set to 16:9, so the 640-pixel picture is stretched across a wide TV.
void uiInit(int pixelWidth, int pixelHeight, int widescreen);
void uiRender(uint32_t *pixels, const UiState *state);
