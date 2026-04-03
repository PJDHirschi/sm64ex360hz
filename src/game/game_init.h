#ifndef GAME_INIT_H
#define GAME_INIT_H

#include <PR/ultratypes.h>
#include <PR/gbi.h>
#include <PR/os_cont.h>
#include <PR/os_message.h>

#include "types.h"
#include "memory.h"

struct GfxPool {
    Gfx buffer[GFX_POOL_SIZE];
    struct SPTask spTask;
};

struct DemoInput {
    u8 timer; // time until next input. if this value is 0, it means the demo is over
    s8 rawStickX;
    s8 rawStickY;
    u8 buttonMask;
};

extern struct Controller gControllers[3];
extern OSContStatus gControllerStatuses[4];
extern OSContPad gControllerPads[4];
extern OSMesgQueue gGameVblankQueue;
extern OSMesgQueue D_80339CB8;
extern OSMesg D_80339CD0;
extern OSMesg D_80339CD4;
extern struct VblankHandler gGameVblankHandler;
extern uintptr_t gPhysicalFrameBuffers[3];
extern uintptr_t gPhysicalZBuffer;
extern void *D_80339CF0;
extern void *D_80339CF4;
extern struct SPTask *gGfxSPTask;
extern Gfx *gDisplayListHead;
extern u8 *gGfxPoolEnd;
extern struct GfxPool *gGfxPool;
extern u8 gControllerBits;
extern s8 gEepromProbe;

extern void (*D_8032C6A0)(void);
extern struct Controller *gPlayer1Controller;
extern struct Controller *gPlayer2Controller;
extern struct Controller *gPlayer3Controller;
extern struct DemoInput *gCurrDemoInput;
extern u16 gDemoInputListID;
extern struct DemoInput gRecordedDemoInput;

// this area is the demo input + the header. when the demo is loaded in, there is a header the size
// of a single word next to the input list. this word is the current ID count.
extern struct MarioAnimation D_80339D10;
extern struct MarioAnimation gDemo;

extern u8 gMarioAnims[];
extern u8 gDemoInputs[];

extern u16 frameBufferIndex;
extern u32 gGlobalTimer;
extern f32 gDeltaTime; // Current frame delta time (in seconds)
extern f32 gGameTimeSeconds; // Canonical gameplay clock in seconds
extern f32
    gPhysicsInterpolationFactor; // 0.0 (just updated) to 1.0 (about to update), for smooth rendering
extern f32 gRenderInterpolationFactor; // Render-side interpolation factor for visual smoothing

// Fixed timestep for simulation: the original game logic is authored around 30 FPS.
// High refresh rendering should interpolate between updates rather than advancing
// timers, authored animations, and gameplay faster than intended.
#define FIXED_TIMESTEP (1.0f / 30.0f)

// Phase 5 Optimization: gGlobalTimer is incremented exactly once per physics update
// This means gGlobalTimer % N patterns will work correctly even at variable render FPS
// because they're based on physics updates, not render frames
// For example: (gGlobalTimer % 4) == 0) happens every 66.67ms (physics time)
// regardless of whether we're rendering at 60 FPS or 360 FPS

/**
 * Phase 5 Optimization Macros: Precomputed timing constants
 * Reduces repeated calculations for common frame-to-time conversions
 */
#define FRAME_TO_SECONDS(frames) ((f32) (frames) * FIXED_TIMESTEP) // Convert frame count to seconds
#define FRAMES_PER_SECOND 30.0f                                    // Canonical simulation framerate

f32 game_time_frames_to_seconds(f32 frames);
f32 game_time_seconds_to_frames(f32 seconds);

void setup_game_memory(void);
void thread5_game_loop(UNUSED void *arg);
void clear_frame_buffer(s32 color);
void clear_viewport(Vp *viewport, s32 color);
void make_viewport_clip_rect(Vp *viewport);
void init_render_image(void);
void end_master_display_list(void);
void rendering_init(void);
void config_gfx_pool(void);
void display_and_vsync(void);
void set_max_framerate(f32 maxFPS); // Phase 5: Set maximum rendering framerate
void read_controller_inputs(void);
s32 should_render_gameplay_each_frame(void);

#endif // GAME_INIT_H
