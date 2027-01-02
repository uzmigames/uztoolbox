#pragma once

// An effect that plays inside the picture of another program: `uzvfx-live.dll`. The program hands over its finished
// picture and its depth, and gets the picture back with the effect in it. Where the effect changes nothing, the pixel is
// the one that came in. Plain C, so that any compiler can use it; the library has a D3D12 device of its own.
//
// Lengths are metres and +Y is up, right-handed, as in a GLB. One thread at a time uses the library. Every function that
// can fail returns 0 and leaves the reason in `uzvfx_live_problem`; none throws.

#include <stdint.h>

#if defined(UZVFX_LIVE_BUILD)
#define UZVFX_LIVE __declspec(dllexport)
#else
#define UZVFX_LIVE
#endif

#ifdef __cplusplus
extern "C" {
#endif

#define UZVFX_LIVE_VERSION 2

typedef struct uzvfx_live uzvfx_live;

typedef struct uzvfx_live_info {
    double seconds;       // from the first moment to the last one that is shown
    double loop_seconds;  // where a loop starts again; 0 for an effect that has none
    float low[3], high[3];  // the space it takes
    uint32_t emitters;
    uint32_t on_creature;  // 1: it lives on a creature, which its preview shows
} uzvfx_live_info;

typedef struct uzvfx_live_lamp {
    float position[3], radius;
    float color[3], unused;  // candela, linear
} uzvfx_live_lamp;

typedef struct uzvfx_live_picture {
    uint32_t width, height;
    // The camera. Depth is measured from `eye` along `forward`.
    float eye[3], right[3], up[3], forward[3];
    float half_width, half_height;  // of what is seen: at any distance without perspective, else at distance 1
    uint32_t perspective;           // 0 or 1
    // The light around it, linear, for smoke and stones: from above, from below, and one strong light.
    float sky[3], ground[3], key[3], to_key[3];
    float glow;  // of the bloom; 1 is that of the previews
    // 1: `color` and `result` of `draw` are RGBA16 float with linear light, for a program that bends everything for the screen
    // itself, once. 0: RGBA8 with the values of a screen (sRGB).
    uint32_t linear;
} uzvfx_live_picture;

UZVFX_LIVE uint32_t uzvfx_live_version(void);
// Why the last call failed; it stays until the next call that fails.
UZVFX_LIVE const char* uzvfx_live_problem(void);

// The first call makes the device, and takes the adapter with this LUID; 0 takes the fastest. `file` is UTF-8, a .uzvc or its folder form.
UZVFX_LIVE uzvfx_live* uzvfx_live_open(const char* file, uint64_t adapter);
UZVFX_LIVE void uzvfx_live_close(uzvfx_live* effect);
// Gives the device back too. All effects must be closed.
UZVFX_LIVE void uzvfx_live_end(void);
UZVFX_LIVE void uzvfx_live_about(const uzvfx_live* effect, uzvfx_live_info* info);

// Time, in seconds from the first moment. `advance` goes round a loop, and starts again after the end if `repeat`.
UZVFX_LIVE void uzvfx_live_advance(uzvfx_live* effect, double seconds, uint32_t repeat);
UZVFX_LIVE void uzvfx_live_seek(uzvfx_live* effect, double seconds);
UZVFX_LIVE double uzvfx_live_time(const uzvfx_live* effect);
// The lamps of this moment, the strongest first. Returns how many were written.
UZVFX_LIVE uint32_t uzvfx_live_lamps(const uzvfx_live* effect, uzvfx_live_lamp* lamps, uint32_t most);

// Draws this moment. The three handles are NT handles of shared D3D12 or D3D11 textures of the size of the picture:
// `color` RGBA8 with the values of a screen (sRGB), or as `linear` of the picture says, `depth` R32 float in metres from the eye, 0 for nothing there, and
// `result` in the format of `color`, written. Both devices must be done with them: it returns when the card has finished. 1 when it is drawn.
UZVFX_LIVE uint32_t uzvfx_live_draw(uzvfx_live* effect, const uzvfx_live_picture* picture, void* color, void* depth, void* result);
// An effect alone: UzVFX draws the whole picture, with the stage and the finish of its own window. Of `picture` it takes the
// size, the camera, which must have a perspective, and the glow. `day`: 0 is the night of the window, 1 its day.
UZVFX_LIVE uint32_t uzvfx_live_show(uzvfx_live* effect, const uzvfx_live_picture* picture, uint32_t day, void* result);
UZVFX_LIVE uint32_t uzvfx_live_show_memory(uzvfx_live* effect, const uzvfx_live_picture* picture, uint32_t day, uint8_t* result);
// The camera that the window starts with, for a picture that is `aspect` times as wide as high: writes the camera of
// `picture`, and the point that it turns around.
UZVFX_LIVE void uzvfx_live_first_view(const uzvfx_live* effect, float aspect, uzvfx_live_picture* picture, float target[3]);
// The textures of these handles are not used any more. Before they are destroyed or change their size.
UZVFX_LIVE void uzvfx_live_forget(void);
// The same from and to memory, for tests: width * height pixels without gaps, of 4 bytes, or of 8 if `linear`.
UZVFX_LIVE uint32_t uzvfx_live_draw_memory(uzvfx_live* effect, const uzvfx_live_picture* picture, const uint8_t* color, const float* depth, uint8_t* result);
// Milliseconds of the card for the last picture, without waiting for it; 0 when it is not known.
UZVFX_LIVE double uzvfx_live_cost(void);

#ifdef __cplusplus
}
#endif
