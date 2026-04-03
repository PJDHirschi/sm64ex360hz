# SM64EX FPS Decoupling - Phase 1: Frame-Dependency Blueprint

**Date:** March 27, 2026  
**Objective:** Identify all frame-dependent variables and functions for decoupling game logic from render frame rate.

---

## 📋 Overview

SM64EX currently ties all game logic (physics, movement, timers, animations) to the rendering frame rate via the main game loop:

```
game_loop_one_iteration() → level_script_execute() → [ALL GAME LOGIC] → display_and_vsync()
```

**Current:** All logic runs once per vsync (60 FPS)  
**Target:** Logic runs at fixed 60 FPS, rendering at 360 Hz with interpolation

---

## 🔍 Core Loop Structure

| File | Function | Lines | Purpose |
|------|----------|-------|---------|
| `game_init.c` | `game_loop_one_iteration()` | ~596-625 | Main frame loop - orchestrates all updates |
| `game_init.c` | `display_and_vsync()` | ~283-318 | Rendering and vsync - increments `gGlobalTimer` |
| `game_init.c` | `gGlobalTimer` | 53, 278 | **Global frame counter** - used everywhere |
| `level_update.c` | `level_script_execute()` | (dynamic) | Executes level script commands (Mario, objects, camera) |

---

## 👨‍🦱 Mario Physics & Movement

### Core Variables (in `struct MarioState`)

| Variable | File | Update Function | Type | Notes |
|----------|------|-----------------|------|-------|
| `pos[3]` | `mario.h` | `update_mario_pos_for_anim()` | `f32` | Position - **CRITICAL** |
| `vel[3]` | `mario.h` | Various action handlers | `f32` | Velocity - **CRITICAL** |
| `forwardVel` | `mario.h` | `mario_set_forward_vel()` | `f32` | Forward speed |
| `slideVelX`, `slideVelZ` | `mario.h` | `mario_set_forward_vel()` | `f32` | XZ velocity components |
| `faceAngle[3]` | `mario.h` | Action handlers | `s16` | Mario's rotation |
| `angleVel[3]` | `mario.h` | Submerged actions | `s16` | Rotation velocity |

### Core Functions (Frame-Dependent)

#### Gravity & Physics
| Function | File | Lines | What It Does | Frame Dependency |
|----------|------|-------|--------------|-----------------|
| `mario_step` | `mario_step.c` | (various) | Main physics step | Called once per frame |
| `apply_gravity()` | `mario_actions_airborne.c` | ~100+ | Applies gravity: `m->vel[1] -= gravity_value` | Direct per-frame application |
| `set_mario_y_vel_based_on_fspeed()` | `mario.c` | ~1513 | `m->vel[1] = initialVelY + forwardVel * multiplier` | Frame-tied jump physics |
| `mario_set_forward_vel()` | `mario.c` | ~1491 | Updates all velocity components from forward speed | Per-frame conversion |

#### Animation & Position
| Function | File | Lines | What It Does | Frame Dependency |
|----------|------|-------|--------------|-----------------|
| `update_mario_pos_for_anim()` | `mario.c` | ~213 | Extracts animation translation and adds to position | **Per-frame animation driven** |
| `set_mario_animation()` | `mario.c` | ~51 | Sets animation frame directly | Frame counter based |
| `set_mario_anim_with_accel()` | `mario.c` | ~92 | Animation with acceleration - `animFrame += accel` | Acceleration frame-based |

#### Input & State
| Function | File | Lines | What It Does | Frame Dependency |
|----------|------|-------|--------------|-----------------|
| `update_mario_inputs()` | `mario.c` | ~1405 | Reads controller and updates collision | Per-frame input processing |
| `execute_mario_action()` | `mario.c` | ~1753 | Main execution loop for current action | Called **every frame** |

---

## 🎯 Objects & Enemies

### Core Variables (in `struct Object`)

| Variable | Type | Update Function | Notes |
|----------|------|-----------------|-------|
| `oPosX`, `oPosY`, `oPosZ` | `f32` | Behavior functions | Object position |
| `oVelX`, `oVelY`, `oVelZ` | `f32` | Behavior functions | Object velocity |
| `oForwardVel` | `f32` | `obj_set_vel_from_pitch_and_yaw()` | Forward speed |
| `oAngleVelPitch`, `oAngleVelYaw`, `oAngleVelRoll` | `s16` | Behavior functions | Rotation velocity |
| `oActionTimer` | `s32` | Dozens of behavior functions | **Frame-tied timer** |
| `oAnimState` | Various | Behavior init/update | Animation state |

### Core Functions

| Function | File | Lines | What It Does | Frame Dependency |
|----------|------|-------|--------------|-----------------|
| `update_objects()` | `object_list_processor.c` | ~626 | Main object update loop | Iterates all active objects once per frame |
| `update_objects_in_list()` | `object_list_processor.c` | ~363 | Updates objects in a specific list | Per-frame iteration |
| `cure_object_hitbox_radius()` | `object_helpers.c` | (varies) | Object behavior execution | Behavior scripts run once per frame |
| `bhv_*_loop()` | `obj_behaviors*.c` | (varies) | 100+ behavior functions | Each called once per frame |

#### Example: Enemy Behaviors
```c
// Pattern: All timers decrement per frame
void bhv_enemy_loop(void) {
    o->oActionTimer--;  // ← FRAME TIED
    o->oForwardVel += 0.5f;  // ← ACCUMULATES PER FRAME
    o->oPosX += o->oVelX;  // ← DIRECT POS UPDATE
}
```

---

## 📷 Camera System

| Variable/Function | File | Lines | Update Frequency | Frame Dependency |
|-------------------|------|-------|------------------|-----------------|
| `update_camera()` | `camera.c` | ~3025 | Once per frame | Updates `pos`, `focus`, angles |
| `camera->pos[3]` | `camera.h` | - | Per-frame | Position incremented directly |
| `camera->focus[3]` | `camera.h` | - | Per-frame | Focus point updated |
| `gLakituState` | `camera.c` | - | Per-frame | Camera state variables |
| `update_camera_yaw()` | `camera.c` | ~6995+ | Per-frame | Rotation angles |

**Key Issue:** Camera interpolation will be **essential** for smooth 360 Hz visuals.

---

## ⏱️ Timers & Global Counters

### Critical Global Timer

| Variable | File | Value | Update | Used By |
|----------|------|-------|--------|---------|
| `gGlobalTimer` | `game_init.c` | `u32` | Increments at each vsync | **Everywhere** |

**Usage Pattern:** Timer is used for:
- Frame counting via `gGlobalTimer % N`
- Timer decrements: `if (timer--) { ... }`
- Animation frame indexing
- Special FX timing (flashing, damage, etc.)

### Frame-Dependent Timers in MarioState

| Timer | File | Lines | Purpose | Reset Frequency |
|-------|------|-------|---------|-----------------|
| `actionTimer` | `mario.h` | - | Action duration counter | Per-action |
| `doubleJumpTimer` | `mario.h` | - | Double jump window | Per-action |
| `wallKickTimer` | `mario.h` | - | Wall kick availability | Per-action |
| `capTimer` | `mario.h` | - | Cap power-up duration | Decrements per frame |
| `squishTimer` | `mario.h` | - | Squish animation timer | Per-frame decrement |
| `invincTimer` | `mario.h` | - | Invincibility timer | Per-frame decrement |
| `framesSinceA`, `framesSinceB` | `mario.h` | - | Input timing | Per-frame increment |

---

## 🎬 Animations

### Animation System

| Item | File | Lines | Frame Dependency |
|------|------|-------|-----------------|
| `struct Animation` | `animation.h` | - | Contains frame list |
| `animFrame` | `graph_node.h` | - | **Current frame index** - incremented per frame |
| `animFrameAccelAssist` | `graph_node.h` | - | Fixed-point animation frame (left-shift 16) |
| `set_anim_to_frame()` | `mario.c` | - | Directly sets animation frame |
| `set_mario_animation()` | `mario.c` | ~51 | Initializes animation, sets frame |
| `set_mario_anim_with_accel()` | `mario.c` | ~92 | Accelerated animation frame updates |

**Pattern:**
```c
animFrame += accel;  // ← FRAME BASED
if (animFrame >= anim->unk08) {
    // Animation complete - frame dependent
}
```

---

## 🔧 Platform & Floor Interaction

| Function | File | Lines | What It Does | Frame Dependency |
|----------|------|-------|--------------|-----------------|
| `update_mario_platform()` | `platform_displacement.c` | ~22 | Updates displacement for moving platforms | Once per frame |
| `platform_displacement_update()` | `platform_displacement.c` | (varies) | Moves platform and Mario together | Per-frame |
| `check_floor()` | Various | - | Floor collision check | Per-frame |

---

## 🎨 Visual Effects & Misc

| Item | Type | Frame Dependency | Notes |
|------|------|-----------------|-------|
| `gGlobalTimer % 60` | Pattern | Modulo checks | Used for periodic events (every 1 sec @ 60 FPS) |
| `gGlobalTimer & 0x08` | Pattern | Bit checks | Flashing/blinking effects |
| `gGlobalTimer % 4` | Pattern | Speed variations | Used in line ~208 of mario_step.c |
| Particle spawning | Events | Per-frame checks | Based on `gGlobalTimer` |
| Sound triggers | Events | Per-frame | Triggered by frame counts |

---

## 📊 Dependency Map

```
gGlobalTimer (GLOBAL FRAME COUNTER)
├── Mario physics
│   ├── apply_gravity() → vel[1]
│   ├── mario_step() → pos[], vel[], angles
│   ├── update_mario_pos_for_anim() → pos[] (animation-driven)
│   └── actionTimer, capTimer, invincTimer (all decrement)
├── Object updates
│   ├── update_objects()
│   ├── bhv_*_loop() × 100+ (all per-frame)
│   └── oActionTimer (decrements)
├── Camera
│   ├── update_camera() → pos[], focus[]
│   └── camera angles
├── Animations
│   ├── animFrame increments
│   └── Animation completion checks
└── Level logic
    ├── Moving platforms
    ├── Special effects timing
    └── Audio cues
```

---

## ✅ Phase 1 Deliverables

### What We Know
- ✅ Main loop structure: `game_loop_one_iteration()`
- ✅ Frame counter: `gGlobalTimer` (increments at every vsync)
- ✅ Core update functions: Mario, Objects, Camera
- ✅ All physics is per-frame: velocity → acceleration per frame
- ✅ All timers are frame-counted: decrement once per frame
- ✅ Animation frames tied directly to frame counter

### Files to Modify (Phase 2+)
1. **mario.c** - Physics, gravity, animation
2. **mario_step.c** - Physics stepping
3. **object_list_processor.c** - Object updates
4. **obj_behaviors.c**, **obj_behaviors_2.c** - 65+ behavior functions
5. **camera.c** - Camera updates (need interpolation)
6. **game_init.c** - Main loop (introduce fixed update + accumulator)
7. **level_update.c** - May need timing adjustments

### Key Changes Needed (Preview)
```c
// Add to game_init.c:
float deltaTime = 1.0f / 60.0f;  // Fixed timestep
float accumulator = 0.0f;

// In game_loop_one_iteration():
accumulator += (currentTime - lastTime);
while (accumulator >= deltaTime) {
    update_game(deltaTime);  // All physics, objects, etc.
    accumulator -= deltaTime;
}
render(interpolation_factor);  // Camera with interpolation
```

---

## 🎯 Next Steps

**Phase 2:** Introduce `deltaTime` variable and modify:
1. All velocity calculations: `vel += accel` → `vel += accel * deltaTime`
2. All position updates: `pos += vel` → `pos += vel * deltaTime`
3. All timer decrements: `timer--` → `timer -= deltaTime`
4. Animation frame updates: `frame++` → `frame += (deltaTime * 60)`

**Phase 3:** Create fixed update loop with accumulator pattern and rendering interpolation.

---

## 📝 Notes for Implementation Team

- **No existing delta time system** in SM64EX - it's 100% frame-based
- **Camera is critical** - must interpolate for smooth 360 Hz visuals
- **100+ behavior functions** need timer scaling (not just Mario)
- **Animation system** heavily tied to frame counter
- **Test points:** Jump height, enemy patrol speed, platform timing
- **Critical:** Maintain physics accuracy by using delta time consistently

---

**Status:** Phase 1 Complete ✅  
**Next Review:** Before Phase 2 Implementation
