#include <PR/ultratypes.h>

#include "area.h"
#include "behavior_data.h"
#include "camera.h"
#include "course_table.h"
#include "engine/behavior_script.h"
#include "engine/math_util.h"
#include "game_init.h"
#include "geo_misc.h"
#include "gfx_dimensions.h"
#include "level_table.h"
#include "level_update.h"
#include "main.h"
#include "memory.h"
#include "mario_misc.h"
#include "object_list_processor.h"
#include "print.h"
#include "rendering_graph_node.h"
#include "shadow.h"
#include "sm64.h"

/**
 * This file contains the code that processes the scene graph for rendering.
 * The scene graph is responsible for drawing everything except the HUD / text boxes.
 * First the root of the scene graph is processed when geo_process_root
 * is called from level_script.c. The rest of the tree is traversed recursively
 * using the function geo_process_node_and_siblings, which switches over all
 * geo node types and calls a specialized function accordingly.
 * The types are defined in engine/graph_node.h
 *
 * The scene graph typically looks like:
 * - Root (viewport)
 *  - Master list
 *   - Ortho projection
 *    - Background (skybox)
 *  - Master list
 *   - Perspective
 *    - Camera
 *     - <area-specific display lists>
 *     - Object parent
 *      - <group with 240 object nodes>
 *  - Master list
 *   - Script node (Cannon overlay)
 *
 */

s16 gMatStackIndex;
Mat4 gMatStack[32];
Mtx *gMatStackFixed[32];

/**
 * Animation nodes have state in global variables, so this struct captures
 * the animation state so a 'context switch' can be made when rendering the
 * held object.
 */
struct GeoAnimState {
    /*0x00*/ u8 type;
    /*0x01*/ u8 enabled;
    /*0x02*/ s16 frame;
    /*0x04*/ s16 prevFrame;
    /*0x08*/ s32 frameFixed;
    /*0x0C*/ s32 prevFrameFixed;
    /*0x10*/ f32 interpolation;
    /*0x14*/ f32 translationMultiplier;
    /*0x18*/ u16 *attribute;
    /*0x1C*/ s16 *data;
    /*0x20*/ u8 crossBlend;
    /*0x21*/ u8 unused21[3];
    /*0x24*/ u16 *prevAttribute;
    /*0x28*/ s16 *prevData;
};

// For some reason, this is a GeoAnimState struct, but the current state consists
// of separate global variables. It won't match EU otherwise.
struct GeoAnimState gGeoTempState;

u8 gCurAnimType;
u8 gCurAnimEnabled;
s16 gCurrAnimFrame;
s16 gPrevAnimFrame;
static s32 gCurrAnimFrameFixed;
static s32 gPrevAnimFrameFixed;
static s32 gRenderAnimFrameFixed;
f32 gCurAnimInterpolation;
f32 gCurAnimTranslationMultiplier;
u16 *gCurrAnimAttribute;
s16 *gCurAnimData;
static u8 gCurAnimCrossBlend;
static u16 *gPrevAnimAttribute;
static s16 *gPrevAnimData;
static s32 gCurDisableMarioAnimHorizontalRootTranslation;

static Vec3f sPrevObjectPos[OBJECT_POOL_CAPACITY];
static Vec3s sPrevObjectAngle[OBJECT_POOL_CAPACITY];
static Vec3f sPrevObjectScale[OBJECT_POOL_CAPACITY];
static Mat4 sPrevObjectThrowMatrix[OBJECT_POOL_CAPACITY];
static s32 sPrevObjectThrowMatrixValid[OBJECT_POOL_CAPACITY];
static Mat4 sCurrObjectThrowMatrix[OBJECT_POOL_CAPACITY];
static s32 sCurrObjectThrowMatrixValid[OBJECT_POOL_CAPACITY];
static s16 sPrevObjectAnimFrame[OBJECT_POOL_CAPACITY];
static s32 sPrevObjectAnimFrameFixed[OBJECT_POOL_CAPACITY];
static s32 sPrevObjectAnimState[OBJECT_POOL_CAPACITY];
static s32 sRenderObjectAnimFrameFixed[OBJECT_POOL_CAPACITY];
static s16 sRenderObjectAnimId[OBJECT_POOL_CAPACITY];
static struct Animation *sPrevObjectAnim[OBJECT_POOL_CAPACITY];
static Vec3f sPrevCameraPos;
static Vec3f sPrevCameraFocus;
static s16 sPrevCameraRoll;
static f32 sPrevCameraFov;
static Mat4 sPrevMarioThrowMatrix;
static s32 sPrevMarioThrowMatrixValid;
static Vec3f sPrevMarioRootPos;
static Vec3s sPrevMarioRootAngle;
static Mat4 sCurrMarioThrowMatrix;
static Vec3f sCurrMarioRootPos;
static Vec3s sCurrMarioRootAngle;
static s32 sCurrMarioThrowMatrixValid;
static s32 sMarioRootSnapshotValid;

static s32 should_use_high_refresh_gameplay_path(void);
static s32 should_use_mario_root_snapshots(void);

static void vec3f_lerp(Vec3f dst, const Vec3f a, const Vec3f b, f32 t) {
    dst[0] = a[0] + (b[0] - a[0]) * t;
    dst[1] = a[1] + (b[1] - a[1]) * t;
    dst[2] = a[2] + (b[2] - a[2]) * t;
}

static void mat4_lerp(Mat4 dst, Mat4 a, Mat4 b, f32 t) {
    s32 i;
    s32 j;

    for (i = 0; i < 4; i++) {
        for (j = 0; j < 4; j++) {
            dst[i][j] = a[i][j] + (b[i][j] - a[i][j]) * t;
        }
    }
}

static f32 vec3f_dist_sq(const Vec3f a, const Vec3f b) {
    f32 dx = b[0] - a[0];
    f32 dy = b[1] - a[1];
    f32 dz = b[2] - a[2];
    return dx * dx + dy * dy + dz * dz;
}

static void vec3f_predict_forward(Vec3f dst, const Vec3f prev, const Vec3f curr, f32 t) {
    dst[0] = curr[0] + (curr[0] - prev[0]) * t;
    dst[1] = curr[1] + (curr[1] - prev[1]) * t;
    dst[2] = curr[2] + (curr[2] - prev[2]) * t;
}

static s16 lerp_s16_angle(s16 a, s16 b, f32 t) {
    s16 diff = (s16) (b - a);
    return a + (s16) (diff * t);
}

static s16 predict_s16_angle(s16 prev, s16 curr, f32 t) {
    s16 diff = (s16) (curr - prev);
    return curr + (s16) (diff * t);
}

static void vec3s_lerp_angle(Vec3s dst, const Vec3s a, const Vec3s b, f32 t) {
    dst[0] = lerp_s16_angle(a[0], b[0], t);
    dst[1] = lerp_s16_angle(a[1], b[1], t);
    dst[2] = lerp_s16_angle(a[2], b[2], t);
}

static f32 get_interpolated_mario_root_y_offset(void) {
    return gPrevBodyStates[0].gfxPosOffsetY
           + (gBodyStates[0].gfxPosOffsetY - gPrevBodyStates[0].gfxPosOffsetY)
                 * gRenderInterpolationFactor;
}

static void get_interpolated_mario_root_transform(Vec3f outPos, Vec3s outAngle) {
    if (sMarioRootSnapshotValid && should_use_mario_root_snapshots()) {
        vec3f_lerp(outPos, sPrevMarioRootPos, sCurrMarioRootPos, gRenderInterpolationFactor);
        vec3s_lerp_angle(outAngle, sPrevMarioRootAngle, sCurrMarioRootAngle,
                         gRenderInterpolationFactor);
    } else {
        vec3f_copy(outPos, gMarioObject->header.gfx.pos);
        vec3s_copy(outAngle, gMarioObject->header.gfx.angle);
    }

    outPos[1] += get_interpolated_mario_root_y_offset();
}

static void vec3s_predict_forward_angle(Vec3s dst, const Vec3s prev, const Vec3s curr, f32 t) {
    dst[0] = predict_s16_angle(prev[0], curr[0], t);
    dst[1] = predict_s16_angle(prev[1], curr[1], t);
    dst[2] = predict_s16_angle(prev[2], curr[2], t);
}

static f32 smoothstep(f32 t) {
    if (t <= 0.0f) {
        return 0.0f;
    }
    if (t >= 1.0f) {
        return 1.0f;
    }
    return t * t * (3.0f - 2.0f * t);
}

static s32 should_disable_mario_visual_interpolation(void) {
    if (gMarioState == NULL) {
        return FALSE;
    }

    switch (gMarioState->action) {
        case ACT_UNLOCKING_KEY_DOOR:
        case ACT_UNLOCKING_STAR_DOOR:
        case ACT_ENTERING_STAR_DOOR:
            return TRUE;
    }

    return FALSE;
}

static s32 is_door_like_object(struct Object *obj) {
    const BehaviorScript *behavior;

    if (obj == NULL) {
        return FALSE;
    }

    behavior = obj->behavior;
    return behavior == segmented_to_virtual(bhvDoor)
           || behavior == segmented_to_virtual(bhvDoorWarp)
           || behavior == segmented_to_virtual(bhvStarDoor);
}

static s32 should_disable_object_transform_interpolation(struct Object *obj) {
    if (obj == NULL) {
        return FALSE;
    }

    if (is_door_like_object(obj)) {
        return TRUE;
    }

    return FALSE;
}

static s32 should_interpolate_object_render_state(struct Object *obj) {
    if (!should_use_high_refresh_gameplay_path() || obj == NULL) {
        return FALSE;
    }

    if (obj == gMarioObject) {
        return !should_disable_mario_visual_interpolation();
    }

    return TRUE;
}

static s32 should_use_mario_root_snapshots(void) {
    return should_interpolate_object_render_state(gMarioObject);
}

static s32 should_disable_mario_anim_root_translation(void) {
    return should_interpolate_object_render_state(gMarioObject);
}

static s32 should_use_mario_throw_matrix_for_render(void) {
    return !should_use_high_refresh_gameplay_path();
}

static s32 should_force_object_interpolation(struct Object *obj) {
    return (gMarioState != NULL && obj != NULL && obj == gMarioState->riddenObj);
}

static f32 sample_animation_value_at_frame_from_data(s32 frame, u16 *attribute, s16 *animData) {
    u16 *animAttribute = attribute;
    s32 maxFrame = animAttribute[0];

    if (maxFrame <= 0) {
        return 0.0f;
    }

    if (frame < 0) {
        frame = 0;
    } else if (frame >= maxFrame) {
        frame = maxFrame - 1;
    }

    return (f32) animData[retrieve_animation_index(frame, &animAttribute)];
}

static f32 sample_animation_value_at_frame(s32 frame, u16 *attribute) {
    return sample_animation_value_at_frame_from_data(frame, attribute, gCurAnimData);
}

static f32 sample_animation_value_linear_at_fixed_from_data(s32 frameFixed, u16 *attribute,
                                                            s16 *animData) {
    s32 frame = GET_HIGH_S16_OF_32(frameFixed);
    f32 p1 = sample_animation_value_at_frame_from_data(frame, attribute, animData);
    f32 p2 = sample_animation_value_at_frame_from_data(frame + 1, attribute, animData);
    f32 t = (f32) (frameFixed & 0xFFFF) / 65536.0f;

    return p1 + (p2 - p1) * t;
}

static f32 sample_animation_value_linear_at_fixed(s32 frameFixed, u16 *attribute) {
    return sample_animation_value_linear_at_fixed_from_data(frameFixed, attribute, gCurAnimData);
}

static f32 lerp_animation_angle_values(f32 a, f32 b, f32 t) {
    s16 start = (s16) a;
    s16 end = (s16) b;
    s16 diff = (s16) (end - start);

    return start + diff * t;
}

static f32 sample_animation_angle_linear_at_fixed_from_data(s32 frameFixed, u16 *attribute,
                                                            s16 *animData) {
    s32 frame = GET_HIGH_S16_OF_32(frameFixed);
    f32 p1 = sample_animation_value_at_frame_from_data(frame, attribute, animData);
    f32 p2 = sample_animation_value_at_frame_from_data(frame + 1, attribute, animData);
    f32 t = (f32) (frameFixed & 0xFFFF) / 65536.0f;

    return lerp_animation_angle_values(p1, p2, t);
}

static f32 catmull_rom_f32(f32 p0, f32 p1, f32 p2, f32 p3, f32 t) {
    f32 t2 = t * t;
    f32 t3 = t2 * t;

    return 0.5f * ((2.0f * p1) + ((p2 - p0) * t) + ((2.0f * p0 - 5.0f * p1 + 4.0f * p2 - p3) * t2)
                   + ((-p0 + 3.0f * p1 - 3.0f * p2 + p3) * t3));
}

static f32 catmull_rom_angle(f32 p0, f32 p1, f32 p2, f32 p3, f32 t) {
    return catmull_rom_f32(p0, p1, p2, p3, t);
}

static s32 should_use_linear_animation_sampling(void) {
    return should_interpolate_object_render_state((struct Object *) gCurGraphNodeObject);
}

static f32 sample_animation_value(u16 **attribute, u8 isRotation) {
    s32 frameFixed;
    s16 frame;
    f32 p1;
    f32 p2;
    f32 t;
    UNUSED u8 unusedIsRotation = isRotation;

    if (gCurAnimInterpolation <= 0.0f) {
        return gCurAnimData[retrieve_animation_index(gCurrAnimFrame, attribute)];
    }

    frameFixed = gRenderAnimFrameFixed;
    frame = GET_HIGH_S16_OF_32(frameFixed);

    if (should_use_linear_animation_sampling()) {
        f32 prevValue;
        f32 currValue = isRotation
                            ? sample_animation_angle_linear_at_fixed_from_data(gCurrAnimFrameFixed,
                                                                               *attribute,
                                                                               gCurAnimData)
                            : sample_animation_value_linear_at_fixed(gCurrAnimFrameFixed, *attribute);

        if (gCurAnimCrossBlend && gPrevAnimAttribute != NULL && gPrevAnimData != NULL) {
            prevValue = isRotation
                            ? sample_animation_angle_linear_at_fixed_from_data(gPrevAnimFrameFixed,
                                                                               gPrevAnimAttribute,
                                                                               gPrevAnimData)
                            : sample_animation_value_linear_at_fixed_from_data(gPrevAnimFrameFixed,
                                                                                gPrevAnimAttribute,
                                                                                gPrevAnimData);
            gPrevAnimAttribute += 2;
        } else {
            prevValue = isRotation
                            ? sample_animation_angle_linear_at_fixed_from_data(gPrevAnimFrameFixed,
                                                                               *attribute,
                                                                               gCurAnimData)
                            : sample_animation_value_linear_at_fixed(gPrevAnimFrameFixed, *attribute);
        }

        *attribute += 2;
        if (isRotation) {
            return lerp_animation_angle_values(prevValue, currValue, gRenderInterpolationFactor);
        }

        return prevValue + (currValue - prevValue) * gRenderInterpolationFactor;
    }

    p1 = sample_animation_value_at_frame(frame, *attribute);
    p2 = sample_animation_value_at_frame(frame + 1, *attribute);
    *attribute += 2;
    t = (f32) (frameFixed & 0xFFFF) / 65536.0f;

    if (isRotation) {
        f32 p0 = sample_animation_value_at_frame(frame - 1, *attribute - 2);
        f32 p3 = sample_animation_value_at_frame(frame + 2, *attribute - 2);
        return catmull_rom_angle(p0, p1, p2, p3, t);
    }

    {
        f32 p0 = sample_animation_value_at_frame(frame - 1, *attribute - 2);
        f32 p3 = sample_animation_value_at_frame(frame + 2, *attribute - 2);
        return catmull_rom_f32(p0, p1, p2, p3, t);
    }
}

static void geo_advance_animation_state_once_per_tick(struct Object *ownerObj,
                                                      struct GraphNodeObject_sub *node,
                                                      s32 hasAnimation) {
    s32 deltaFrames = (ownerObj != NULL) ? obj_get_delta_frame_count_for_object(ownerObj) : 0;

    if (node->animTimer == gAreaUpdateCounter) {
        return;
    }

    if (hasAnimation != 0) {
        node->animFrame = geo_update_animation_frame(node, &node->animFrameAccelAssist, deltaFrames);
    }

    node->animTimer = gAreaUpdateCounter;
}

static s32 get_anim_frame_fixed(struct GraphNodeObject_sub *node) {
    if (node->animAccel != 0 && GET_HIGH_S16_OF_32(node->animFrameAccelAssist) == node->animFrame) {
        return node->animFrameAccelAssist;
    }

    return (s32) node->animFrame << 16;
}

static s32 get_next_anim_frame_fixed(struct GraphNodeObject_sub *node) {
    s32 result;
    struct Animation *anim = node->curAnim;

    if (anim == NULL || (anim->flags & ANIM_FLAG_2)) {
        return get_anim_frame_fixed(node);
    }

    if (anim->flags & ANIM_FLAG_FORWARD) {
        if (node->animAccel != 0 && GET_HIGH_S16_OF_32(node->animFrameAccelAssist) == node->animFrame) {
            result = get_anim_frame_fixed(node) - node->animAccel;
        } else {
            result = ((s32) node->animFrame - 1) << 16;
        }

        if (GET_HIGH_S16_OF_32(result) < anim->unk06) {
            if (anim->flags & ANIM_FLAG_NOLOOP) {
                SET_HIGH_S16_OF_32(result, anim->unk06);
            } else {
                SET_HIGH_S16_OF_32(result, anim->unk08 - 1);
            }
        }
    } else {
        if (node->animAccel != 0 && GET_HIGH_S16_OF_32(node->animFrameAccelAssist) == node->animFrame) {
            result = get_anim_frame_fixed(node) + node->animAccel;
        } else {
            result = ((s32) node->animFrame + 1) << 16;
        }

        if (GET_HIGH_S16_OF_32(result) >= anim->unk08) {
            if (anim->flags & ANIM_FLAG_NOLOOP) {
                SET_HIGH_S16_OF_32(result, anim->unk08 - 1);
            } else {
                SET_HIGH_S16_OF_32(result, anim->unk06);
            }
        }
    }

    return result;
}

static s32 advance_anim_frame_fixed_by_delta(struct GraphNodeObject_sub *node, s32 frameFixed, f32 deltaFrames) {
    s32 deltaFixed;
    s32 result;
    s32 wholeSpanFixed;
    struct Animation *anim = node->curAnim;

    if (anim == NULL || deltaFrames <= 0.0f || (anim->flags & ANIM_FLAG_2)) {
        return get_anim_frame_fixed(node);
    }

    if ((node->animAccel != 0) && (GET_HIGH_S16_OF_32(node->animFrameAccelAssist) == node->animFrame)) {
        deltaFixed = (anim->flags & ANIM_FLAG_FORWARD) ? -node->animAccel : node->animAccel;
    } else {
        deltaFixed = (anim->flags & ANIM_FLAG_FORWARD) ? -(1 << 16) : (1 << 16);
    }

    result = frameFixed + (s32) (deltaFixed * deltaFrames);

    if (anim->flags & ANIM_FLAG_NOLOOP) {
        if (GET_HIGH_S16_OF_32(result) < anim->unk06) {
            SET_HIGH_S16_OF_32(result, anim->unk06);
            result &= 0xFFFF0000;
        } else if (GET_HIGH_S16_OF_32(result) >= anim->unk08) {
            SET_HIGH_S16_OF_32(result, anim->unk08 - 1);
            result = (result & 0xFFFF0000) | 0xFFFF;
        }
        return result;
    }

    wholeSpanFixed = (anim->unk08 - anim->unk06) << 16;
    if (wholeSpanFixed <= 0) {
        return get_anim_frame_fixed(node);
    }

    while (GET_HIGH_S16_OF_32(result) < anim->unk06) {
        result += wholeSpanFixed;
    }
    while (GET_HIGH_S16_OF_32(result) >= anim->unk08) {
        result -= wholeSpanFixed;
    }

    return result;
}

static s32 interpolate_anim_frame_fixed(struct GraphNodeObject_sub *node, s32 prevFrameFixed,
                                        s32 currFrameFixed, f32 t) {
    s32 spanFixed;
    s32 interpolatedFrameFixed;
    struct Animation *anim = node->curAnim;

    if (anim == NULL || t <= 0.0f || (anim->flags & ANIM_FLAG_2)) {
        return prevFrameFixed;
    }

    if (t >= 1.0f) {
        return currFrameFixed;
    }

    if (!(anim->flags & ANIM_FLAG_NOLOOP)) {
        spanFixed = (anim->unk08 - anim->unk06) << 16;
        if (spanFixed > 0) {
            if (anim->flags & ANIM_FLAG_FORWARD) {
                if (currFrameFixed > prevFrameFixed) {
                    currFrameFixed -= spanFixed;
                }
            } else if (currFrameFixed < prevFrameFixed) {
                currFrameFixed += spanFixed;
            }
        }
    }

    interpolatedFrameFixed =
        prevFrameFixed + (s32) ((currFrameFixed - prevFrameFixed) * t);

    if (!(anim->flags & ANIM_FLAG_NOLOOP)) {
        spanFixed = (anim->unk08 - anim->unk06) << 16;
        if (spanFixed > 0) {
            while (GET_HIGH_S16_OF_32(interpolatedFrameFixed) < anim->unk06) {
                interpolatedFrameFixed += spanFixed;
            }
            while (GET_HIGH_S16_OF_32(interpolatedFrameFixed) >= anim->unk08) {
                interpolatedFrameFixed -= spanFixed;
            }
        }
    }

    return interpolatedFrameFixed;
}

static s32 should_use_forward_animation_prediction(struct GraphNodeObject_sub *node, struct Animation *anim,
                                                   s32 objectIndex) {
    UNUSED struct GraphNodeObject_sub *unusedNode = node;
    UNUSED struct Animation *unusedAnim = anim;
    UNUSED s32 unusedObjectIndex = objectIndex;

    return FALSE;
}

static s32 should_use_high_refresh_gameplay_path(void) {
    if (gCurrentArea == NULL) {
        return FALSE;
    }

    if (gCurrCourseNum != COURSE_NONE) {
        return TRUE;
    }

    if (gCurrLevelNum == LEVEL_CASTLE || gCurrLevelNum == LEVEL_CASTLE_GROUNDS
        || gCurrLevelNum == LEVEL_CASTLE_COURTYARD) {
        return TRUE;
    }

    return FALSE;
}

void geo_prepare_frame_interpolation(void) {
    s32 i;

    for (i = 0; i < OBJECT_POOL_CAPACITY; i++) {
        vec3f_copy(sPrevObjectPos[i], gObjectPool[i].header.gfx.pos);
        vec3s_copy(sPrevObjectAngle[i], gObjectPool[i].header.gfx.angle);
        vec3f_copy(sPrevObjectScale[i], gObjectPool[i].header.gfx.scale);
        if (sCurrObjectThrowMatrixValid[i]) {
            mtxf_copy(sPrevObjectThrowMatrix[i], sCurrObjectThrowMatrix[i]);
            sPrevObjectThrowMatrixValid[i] = TRUE;
        } else if (gObjectPool[i].header.gfx.throwMatrix != NULL) {
            mtxf_copy(sPrevObjectThrowMatrix[i], *gObjectPool[i].header.gfx.throwMatrix);
            sPrevObjectThrowMatrixValid[i] = TRUE;
        } else {
            sPrevObjectThrowMatrixValid[i] = FALSE;
        }
        sCurrObjectThrowMatrixValid[i] = FALSE;
        sPrevObjectAnimFrame[i] = gObjectPool[i].header.gfx.unk38.animFrame;
        sPrevObjectAnimFrameFixed[i] = get_anim_frame_fixed(&gObjectPool[i].header.gfx.unk38);
        sPrevObjectAnimState[i] = gObjectPool[i].oAnimState;
        sPrevObjectAnim[i] = gObjectPool[i].header.gfx.unk38.curAnim;
        if (sRenderObjectAnimId[i] != gObjectPool[i].header.gfx.unk38.animID) {
            sRenderObjectAnimId[i] = gObjectPool[i].header.gfx.unk38.animID;
            sRenderObjectAnimFrameFixed[i] = sPrevObjectAnimFrameFixed[i];
        }
    }

    vec3f_copy(sPrevCameraPos, gLakituState.pos);
    vec3f_copy(sPrevCameraFocus, gLakituState.focus);
    sPrevCameraRoll = gLakituState.roll;
    if (gCurGraphNodeCamFrustum != NULL) {
        sPrevCameraFov = gCurGraphNodeCamFrustum->fov;
    }

    if (sMarioRootSnapshotValid) {
        vec3f_copy(sPrevMarioRootPos, sCurrMarioRootPos);
        vec3s_copy(sPrevMarioRootAngle, sCurrMarioRootAngle);
        if (sCurrMarioThrowMatrixValid) {
            mtxf_copy(sPrevMarioThrowMatrix, sCurrMarioThrowMatrix);
            sPrevMarioThrowMatrixValid = TRUE;
        } else {
            sPrevMarioThrowMatrixValid = FALSE;
        }
    } else if (gMarioObject != NULL) {
        vec3f_copy(sPrevMarioRootPos, gMarioObject->header.gfx.pos);
        vec3s_copy(sPrevMarioRootAngle, gMarioObject->header.gfx.angle);
        if (gMarioObject->header.gfx.throwMatrix != NULL) {
            mtxf_copy(sPrevMarioThrowMatrix, *gMarioObject->header.gfx.throwMatrix);
            sPrevMarioThrowMatrixValid = TRUE;
        } else {
            sPrevMarioThrowMatrixValid = FALSE;
        }
    } else {
        sPrevMarioThrowMatrixValid = FALSE;
    }
}

void geo_capture_current_mario_root_state(void) {
    if (gMarioObject == NULL) {
        sMarioRootSnapshotValid = FALSE;
        sCurrMarioThrowMatrixValid = FALSE;
        return;
    }

    vec3f_copy(sCurrMarioRootPos, gMarioObject->header.gfx.pos);
    vec3s_copy(sCurrMarioRootAngle, gMarioObject->header.gfx.angle);

    if (gMarioObject->header.gfx.throwMatrix != NULL) {
        mtxf_copy(sCurrMarioThrowMatrix, *gMarioObject->header.gfx.throwMatrix);
        sCurrMarioThrowMatrixValid = TRUE;
    } else {
        sCurrMarioThrowMatrixValid = FALSE;
    }

    if (!sMarioRootSnapshotValid) {
        vec3f_copy(sPrevMarioRootPos, sCurrMarioRootPos);
        vec3s_copy(sPrevMarioRootAngle, sCurrMarioRootAngle);
        if (sCurrMarioThrowMatrixValid) {
            mtxf_copy(sPrevMarioThrowMatrix, sCurrMarioThrowMatrix);
            sPrevMarioThrowMatrixValid = TRUE;
        } else {
            sPrevMarioThrowMatrixValid = FALSE;
        }
    }

    sMarioRootSnapshotValid = TRUE;
}

void geo_advance_render_animation_time(UNUSED f32 renderDeltaFrames) {
}

void geo_sync_visual_animation_state(struct GraphNodeObject_sub *animInfo) {
    s32 i;

    if (animInfo == NULL) {
        return;
    }

    for (i = 0; i < OBJECT_POOL_CAPACITY; i++) {
        if (&gObjectPool[i].header.gfx.unk38 == animInfo) {
            sRenderObjectAnimId[i] = animInfo->animID;
            sRenderObjectAnimFrameFixed[i] = get_anim_frame_fixed(animInfo);
            sPrevObjectAnimFrame[i] = animInfo->animFrame;
            sPrevObjectAnimFrameFixed[i] = sRenderObjectAnimFrameFixed[i];
            sPrevObjectAnim[i] = animInfo->curAnim;
            return;
        }
    }
}

void geo_sync_animation_frame_assists(void) {
    s32 i;

    for (i = 0; i < OBJECT_POOL_CAPACITY; i++) {
        struct GraphNodeObject_sub *animInfo = &gObjectPool[i].header.gfx.unk38;
        if (animInfo->curAnim == NULL) {
            continue;
        }

        if (GET_HIGH_S16_OF_32(animInfo->animFrameAccelAssist) != animInfo->animFrame) {
            animInfo->animFrameAccelAssist = (s32) animInfo->animFrame << 16;
        }
    }
}

void geo_finalize_animation_states(void) {
    s32 i;

    for (i = 0; i < OBJECT_POOL_CAPACITY; i++) {
        struct Object *obj = &gObjectPool[i];
        struct GraphNodeObject_sub *animInfo = &obj->header.gfx.unk38;
        s32 hasAnimation = (obj->header.gfx.node.flags & GRAPH_RENDER_HAS_ANIMATION) != 0;

        if (obj->activeFlags == ACTIVE_FLAG_DEACTIVATED || animInfo->curAnim == NULL || !hasAnimation) {
            continue;
        }

        geo_advance_animation_state_once_per_tick(obj, animInfo, hasAnimation);
    }
}

s16 geo_get_prev_object_anim_frame(struct Object *obj) {
    if (obj >= &gObjectPool[0] && obj < &gObjectPool[OBJECT_POOL_CAPACITY]) {
        return sPrevObjectAnimFrame[obj - &gObjectPool[0]];
    }

    return obj->header.gfx.unk38.animFrame;
}

s16 geo_get_interpolated_object_anim_frame(struct Object *obj) {
    s32 objectIndex;
    s32 interpolatedFrameFixed;

    if (!(obj >= &gObjectPool[0] && obj < &gObjectPool[OBJECT_POOL_CAPACITY])) {
        return obj->header.gfx.unk38.animFrame;
    }

    objectIndex = obj - &gObjectPool[0];
    interpolatedFrameFixed = interpolate_anim_frame_fixed(&obj->header.gfx.unk38,
                                                          sPrevObjectAnimFrameFixed[objectIndex],
                                                          get_anim_frame_fixed(&obj->header.gfx.unk38),
                                                          gRenderInterpolationFactor);

    return GET_HIGH_S16_OF_32(interpolatedFrameFixed);
}

s32 geo_get_prev_object_anim_state(struct Object *obj) {
    if (obj >= &gObjectPool[0] && obj < &gObjectPool[OBJECT_POOL_CAPACITY]) {
        return sPrevObjectAnimState[obj - &gObjectPool[0]];
    }

    return obj->oAnimState;
}

void geo_sync_object_interpolation_state(struct Object *obj) {
    s32 objectIndex;

    if (obj < &gObjectPool[0] || obj >= &gObjectPool[OBJECT_POOL_CAPACITY]) {
        return;
    }

    objectIndex = obj - &gObjectPool[0];
    vec3f_copy(sPrevObjectPos[objectIndex], obj->header.gfx.pos);
    vec3s_copy(sPrevObjectAngle[objectIndex], obj->header.gfx.angle);
    vec3f_copy(sPrevObjectScale[objectIndex], obj->header.gfx.scale);
    if (obj->header.gfx.throwMatrix != NULL) {
        mtxf_copy(sPrevObjectThrowMatrix[objectIndex], *obj->header.gfx.throwMatrix);
        sPrevObjectThrowMatrixValid[objectIndex] = TRUE;
        mtxf_copy(sCurrObjectThrowMatrix[objectIndex], *obj->header.gfx.throwMatrix);
        sCurrObjectThrowMatrixValid[objectIndex] = TRUE;
    } else {
        sPrevObjectThrowMatrixValid[objectIndex] = FALSE;
        sCurrObjectThrowMatrixValid[objectIndex] = FALSE;
    }
    sPrevObjectAnimFrame[objectIndex] = obj->header.gfx.unk38.animFrame;
    sPrevObjectAnimFrameFixed[objectIndex] = get_anim_frame_fixed(&obj->header.gfx.unk38);
    sPrevObjectAnimState[objectIndex] = obj->oAnimState;
    sPrevObjectAnim[objectIndex] = obj->header.gfx.unk38.curAnim;
    sRenderObjectAnimId[objectIndex] = obj->header.gfx.unk38.animID;
    sRenderObjectAnimFrameFixed[objectIndex] = sPrevObjectAnimFrameFixed[objectIndex];
}

void geo_get_interpolated_camera(Vec3f outPos, Vec3f outFocus, s16 *outRoll) {
    vec3f_lerp(outPos, sPrevCameraPos, gLakituState.pos, gRenderInterpolationFactor);
    vec3f_lerp(outFocus, sPrevCameraFocus, gLakituState.focus, gRenderInterpolationFactor);
    if (outRoll != NULL) {
        *outRoll = lerp_s16_angle(sPrevCameraRoll, gLakituState.roll, gRenderInterpolationFactor);
    }
}

struct AllocOnlyPool *gDisplayListHeap;

struct RenderModeContainer {
    u32 modes[8];
};

/* Rendermode settings for cycle 1 for all 8 layers. */
struct RenderModeContainer renderModeTable_1Cycle[2] = { { {
    G_RM_OPA_SURF,
    G_RM_AA_OPA_SURF,
    G_RM_AA_OPA_SURF,
    G_RM_AA_OPA_SURF,
    G_RM_AA_TEX_EDGE,
    G_RM_AA_XLU_SURF,
    G_RM_AA_XLU_SURF,
    G_RM_AA_XLU_SURF,
    } },
    { {
    /* z-buffered */
    G_RM_ZB_OPA_SURF,
    G_RM_AA_ZB_OPA_SURF,
    G_RM_AA_ZB_OPA_DECAL,
    G_RM_AA_ZB_OPA_INTER,
    G_RM_AA_ZB_TEX_EDGE,
    G_RM_AA_ZB_XLU_SURF,
    G_RM_AA_ZB_XLU_DECAL,
    G_RM_AA_ZB_XLU_INTER,
    } } };

/* Rendermode settings for cycle 2 for all 8 layers. */
struct RenderModeContainer renderModeTable_2Cycle[2] = { { {
    G_RM_OPA_SURF2,
    G_RM_AA_OPA_SURF2,
    G_RM_AA_OPA_SURF2,
    G_RM_AA_OPA_SURF2,
    G_RM_AA_TEX_EDGE2,
    G_RM_AA_XLU_SURF2,
    G_RM_AA_XLU_SURF2,
    G_RM_AA_XLU_SURF2,
    } },
    { {
    /* z-buffered */
    G_RM_ZB_OPA_SURF2,
    G_RM_AA_ZB_OPA_SURF2,
    G_RM_AA_ZB_OPA_DECAL2,
    G_RM_AA_ZB_OPA_INTER2,
    G_RM_AA_ZB_TEX_EDGE2,
    G_RM_AA_ZB_XLU_SURF2,
    G_RM_AA_ZB_XLU_DECAL2,
    G_RM_AA_ZB_XLU_INTER2,
    } } };

struct GraphNodeRoot *gCurGraphNodeRoot = NULL;
struct GraphNodeMasterList *gCurGraphNodeMasterList = NULL;
struct GraphNodePerspective *gCurGraphNodeCamFrustum = NULL;
struct GraphNodeCamera *gCurGraphNodeCamera = NULL;
struct GraphNodeObject *gCurGraphNodeObject = NULL;
struct GraphNodeHeldObject *gCurGraphNodeHeldObject = NULL;
u16 gAreaUpdateCounter = 0;

#ifdef F3DEX_GBI_2
LookAt lookAt;
#endif

/**
 * Process a master list node.
 */
static void geo_process_master_list_sub(struct GraphNodeMasterList *node) {
    struct DisplayListNode *currList;
    s32 i;
    s32 enableZBuffer = (node->node.flags & GRAPH_RENDER_Z_BUFFER) != 0;
    struct RenderModeContainer *modeList = &renderModeTable_1Cycle[enableZBuffer];
    struct RenderModeContainer *mode2List = &renderModeTable_2Cycle[enableZBuffer];

    // @bug This is where the LookAt values should be calculated but aren't.
    // As a result, environment mapping is broken on Fast3DEX2 without the
    // changes below.
#ifdef F3DEX_GBI_2
    Mtx lMtx;
    guLookAtReflect(&lMtx, &lookAt, 0, 0, 0, /* eye */ 0, 0, 1, /* at */ 1, 0, 0 /* up */);
#endif

    if (enableZBuffer != 0) {
        gDPPipeSync(gDisplayListHead++);
        gSPSetGeometryMode(gDisplayListHead++, G_ZBUFFER);
    }

    for (i = 0; i < GFX_NUM_MASTER_LISTS; i++) {
        if ((currList = node->listHeads[i]) != NULL) {
            gDPSetRenderMode(gDisplayListHead++, modeList->modes[i], mode2List->modes[i]);
            while (currList != NULL) {
                gSPMatrix(gDisplayListHead++, VIRTUAL_TO_PHYSICAL(currList->transform),
                          G_MTX_MODELVIEW | G_MTX_LOAD | G_MTX_NOPUSH);
                gSPDisplayList(gDisplayListHead++, currList->displayList);
                currList = currList->next;
            }
        }
    }
    if (enableZBuffer != 0) {
        gDPPipeSync(gDisplayListHead++);
        gSPClearGeometryMode(gDisplayListHead++, G_ZBUFFER);
    }
}

/**
 * Appends the display list to one of the master lists based on the layer
 * parameter. Look at the RenderModeContainer struct to see the corresponding
 * render modes of layers.
 */
static void geo_append_display_list(void *displayList, s16 layer) {

#ifdef F3DEX_GBI_2
    gSPLookAt(gDisplayListHead++, &lookAt);
#endif
    if (gCurGraphNodeMasterList != 0) {
        struct DisplayListNode *listNode =
            alloc_only_pool_alloc(gDisplayListHeap, sizeof(struct DisplayListNode));

        listNode->transform = gMatStackFixed[gMatStackIndex];
        listNode->displayList = displayList;
        listNode->next = 0;
        if (gCurGraphNodeMasterList->listHeads[layer] == 0) {
            gCurGraphNodeMasterList->listHeads[layer] = listNode;
        } else {
            gCurGraphNodeMasterList->listTails[layer]->next = listNode;
        }
        gCurGraphNodeMasterList->listTails[layer] = listNode;
    }
}

/**
 * Process the master list node.
 */
static void geo_process_master_list(struct GraphNodeMasterList *node) {
    s32 i;
    UNUSED s32 sp1C;

    if (gCurGraphNodeMasterList == NULL && node->node.children != NULL) {
        gCurGraphNodeMasterList = node;
        for (i = 0; i < GFX_NUM_MASTER_LISTS; i++) {
            node->listHeads[i] = NULL;
        }
        geo_process_node_and_siblings(node->node.children);
        geo_process_master_list_sub(node);
        gCurGraphNodeMasterList = NULL;
    }
}

/**
 * Process an orthographic projection node.
 */
static void geo_process_ortho_projection(struct GraphNodeOrthoProjection *node) {
    if (node->node.children != NULL) {
        Mtx *mtx = alloc_display_list(sizeof(*mtx));
        f32 left = (gCurGraphNodeRoot->x - gCurGraphNodeRoot->width) / 2.0f * node->scale;
        f32 right = (gCurGraphNodeRoot->x + gCurGraphNodeRoot->width) / 2.0f * node->scale;
        f32 top = (gCurGraphNodeRoot->y - gCurGraphNodeRoot->height) / 2.0f * node->scale;
        f32 bottom = (gCurGraphNodeRoot->y + gCurGraphNodeRoot->height) / 2.0f * node->scale;

        guOrtho(mtx, left, right, bottom, top, -2.0f, 2.0f, 1.0f);
        gSPPerspNormalize(gDisplayListHead++, 0xFFFF);
        gSPMatrix(gDisplayListHead++, VIRTUAL_TO_PHYSICAL(mtx), G_MTX_PROJECTION | G_MTX_LOAD | G_MTX_NOPUSH);

        geo_process_node_and_siblings(node->node.children);
    }
}

/**
 * Process a perspective projection node.
 */
static void geo_process_perspective(struct GraphNodePerspective *node) {
    if (node->fnNode.func != NULL) {
        node->fnNode.func(GEO_CONTEXT_RENDER, &node->fnNode.node, gMatStack[gMatStackIndex]);
    }
    if (node->fnNode.node.children != NULL) {
        u16 perspNorm;
        Mtx *mtx = alloc_display_list(sizeof(*mtx));
        f32 interpolatedFov = node->fov;

#ifdef VERSION_EU
        f32 aspect = ((f32) gCurGraphNodeRoot->width / (f32) gCurGraphNodeRoot->height) * 1.1f;
#else
        f32 aspect = (f32) gCurGraphNodeRoot->width / (f32) gCurGraphNodeRoot->height;
#endif

        if (sPrevCameraFov > 0.0f) {
            interpolatedFov = sPrevCameraFov + (node->fov - sPrevCameraFov) * gRenderInterpolationFactor;
        }

        guPerspective(mtx, &perspNorm, interpolatedFov, aspect, node->near, node->far, 1.0f);
        gSPPerspNormalize(gDisplayListHead++, perspNorm);

        gSPMatrix(gDisplayListHead++, VIRTUAL_TO_PHYSICAL(mtx), G_MTX_PROJECTION | G_MTX_LOAD | G_MTX_NOPUSH);

        gCurGraphNodeCamFrustum = node;
        geo_process_node_and_siblings(node->fnNode.node.children);
        gCurGraphNodeCamFrustum = NULL;
    }
}

/**
 * Process a level of detail node. From the current transformation matrix,
 * the perpendicular distance to the camera is extracted and the children
 * of this node are only processed if that distance is within the render
 * range of this node.
 */
static void geo_process_level_of_detail(struct GraphNodeLevelOfDetail *node) {
    // We assume modern hardware is powerful enough to draw the most detailed variant
    s16 distanceFromCam = 0;

    if (node->minDistance <= distanceFromCam && distanceFromCam < node->maxDistance) {
        if (node->node.children != 0) {
            geo_process_node_and_siblings(node->node.children);
        }
    }
}

/**
 * Process a switch case node. The node's selection function is called
 * if it is 0, and among the node's children, only the selected child is
 * processed next.
 */
static void geo_process_switch(struct GraphNodeSwitchCase *node) {
    struct GraphNode *selectedChild = node->fnNode.node.children;
    s32 i;

    if (node->fnNode.func != NULL) {
        node->fnNode.func(GEO_CONTEXT_RENDER, &node->fnNode.node, gMatStack[gMatStackIndex]);
    }
    for (i = 0; selectedChild != NULL && node->selectedCase > i; i++) {
        selectedChild = selectedChild->next;
    }
    if (selectedChild != NULL) {
        geo_process_node_and_siblings(selectedChild);
    }
}

/**
 * Process a camera node.
 */
static void geo_process_camera(struct GraphNodeCamera *node) {
    Mat4 cameraTransform;
    Mtx *rollMtx = alloc_display_list(sizeof(*rollMtx));
    Mtx *mtx = alloc_display_list(sizeof(*mtx));
    Vec3f cameraPos;
    Vec3f cameraFocus;
    s16 cameraRoll;

    if (node->fnNode.func != NULL) {
        node->fnNode.func(GEO_CONTEXT_RENDER, &node->fnNode.node, gMatStack[gMatStackIndex]);
    }
    vec3f_lerp(cameraPos, sPrevCameraPos, node->pos, gRenderInterpolationFactor);
    vec3f_lerp(cameraFocus, sPrevCameraFocus, node->focus, gRenderInterpolationFactor);
    cameraRoll = lerp_s16_angle(sPrevCameraRoll, node->rollScreen, gRenderInterpolationFactor);

    mtxf_rotate_xy(rollMtx, cameraRoll);

    gSPMatrix(gDisplayListHead++, VIRTUAL_TO_PHYSICAL(rollMtx), G_MTX_PROJECTION | G_MTX_MUL | G_MTX_NOPUSH);

    mtxf_lookat(cameraTransform, cameraPos, cameraFocus, cameraRoll);
    mtxf_mul(gMatStack[gMatStackIndex + 1], cameraTransform, gMatStack[gMatStackIndex]);
    gMatStackIndex++;
    mtxf_to_mtx(mtx, gMatStack[gMatStackIndex]);
    gMatStackFixed[gMatStackIndex] = mtx;
    if (node->fnNode.node.children != 0) {
        gCurGraphNodeCamera = node;
        node->matrixPtr = &gMatStack[gMatStackIndex];
        geo_process_node_and_siblings(node->fnNode.node.children);
        gCurGraphNodeCamera = NULL;
    }
    gMatStackIndex--;
}

/**
 * Process a translation / rotation node. A transformation matrix based
 * on the node's translation and rotation is created and pushed on both
 * the float and fixed point matrix stacks.
 * For the rest it acts as a normal display list node.
 */
static void geo_process_translation_rotation(struct GraphNodeTranslationRotation *node) {
    Mat4 mtxf;
    Vec3f translation;
    Mtx *mtx = alloc_display_list(sizeof(*mtx));

    vec3s_to_vec3f(translation, node->translation);
    mtxf_rotate_zxy_and_translate(mtxf, translation, node->rotation);
    mtxf_mul(gMatStack[gMatStackIndex + 1], mtxf, gMatStack[gMatStackIndex]);
    gMatStackIndex++;
    mtxf_to_mtx(mtx, gMatStack[gMatStackIndex]);
    gMatStackFixed[gMatStackIndex] = mtx;
    if (node->displayList != NULL) {
        geo_append_display_list(node->displayList, node->node.flags >> 8);
    }
    if (node->node.children != NULL) {
        geo_process_node_and_siblings(node->node.children);
    }
    gMatStackIndex--;
}

/**
 * Process a translation node. A transformation matrix based on the node's
 * translation is created and pushed on both the float and fixed point matrix stacks.
 * For the rest it acts as a normal display list node.
 */
static void geo_process_translation(struct GraphNodeTranslation *node) {
    Mat4 mtxf;
    Vec3f translation;
    Mtx *mtx = alloc_display_list(sizeof(*mtx));

    vec3s_to_vec3f(translation, node->translation);
    mtxf_rotate_zxy_and_translate(mtxf, translation, gVec3sZero);
    mtxf_mul(gMatStack[gMatStackIndex + 1], mtxf, gMatStack[gMatStackIndex]);
    gMatStackIndex++;
    mtxf_to_mtx(mtx, gMatStack[gMatStackIndex]);
    gMatStackFixed[gMatStackIndex] = mtx;
    if (node->displayList != NULL) {
        geo_append_display_list(node->displayList, node->node.flags >> 8);
    }
    if (node->node.children != NULL) {
        geo_process_node_and_siblings(node->node.children);
    }
    gMatStackIndex--;
}

/**
 * Process a rotation node. A transformation matrix based on the node's
 * rotation is created and pushed on both the float and fixed point matrix stacks.
 * For the rest it acts as a normal display list node.
 */
static void geo_process_rotation(struct GraphNodeRotation *node) {
    Mat4 mtxf;
    Mtx *mtx = alloc_display_list(sizeof(*mtx));

    mtxf_rotate_zxy_and_translate(mtxf, gVec3fZero, node->rotation);
    mtxf_mul(gMatStack[gMatStackIndex + 1], mtxf, gMatStack[gMatStackIndex]);
    gMatStackIndex++;
    mtxf_to_mtx(mtx, gMatStack[gMatStackIndex]);
    gMatStackFixed[gMatStackIndex] = mtx;
    if (node->displayList != NULL) {
        geo_append_display_list(node->displayList, node->node.flags >> 8);
    }
    if (node->node.children != NULL) {
        geo_process_node_and_siblings(node->node.children);
    }
    gMatStackIndex--;
}

/**
 * Process a scaling node. A transformation matrix based on the node's
 * scale is created and pushed on both the float and fixed point matrix stacks.
 * For the rest it acts as a normal display list node.
 */
static void geo_process_scale(struct GraphNodeScale *node) {
    UNUSED Mat4 transform;
    Vec3f scaleVec;
    Mtx *mtx = alloc_display_list(sizeof(*mtx));

    vec3f_set(scaleVec, node->scale, node->scale, node->scale);
    mtxf_scale_vec3f(gMatStack[gMatStackIndex + 1], gMatStack[gMatStackIndex], scaleVec);
    gMatStackIndex++;
    mtxf_to_mtx(mtx, gMatStack[gMatStackIndex]);
    gMatStackFixed[gMatStackIndex] = mtx;
    if (node->displayList != NULL) {
        geo_append_display_list(node->displayList, node->node.flags >> 8);
    }
    if (node->node.children != NULL) {
        geo_process_node_and_siblings(node->node.children);
    }
    gMatStackIndex--;
}

/**
 * Process a billboard node. A transformation matrix is created that makes its
 * children face the camera, and it is pushed on the floating point and fixed
 * point matrix stacks.
 * For the rest it acts as a normal display list node.
 */
static void geo_process_billboard(struct GraphNodeBillboard *node) {
    Vec3f translation;
    Mtx *mtx = alloc_display_list(sizeof(*mtx));

    gMatStackIndex++;
    vec3s_to_vec3f(translation, node->translation);
    mtxf_billboard(gMatStack[gMatStackIndex], gMatStack[gMatStackIndex - 1], translation,
                   gCurGraphNodeCamera->roll);
    if (gCurGraphNodeHeldObject != NULL) {
        mtxf_scale_vec3f(gMatStack[gMatStackIndex], gMatStack[gMatStackIndex],
                         gCurGraphNodeHeldObject->objNode->header.gfx.scale);
    } else if (gCurGraphNodeObject != NULL) {
        mtxf_scale_vec3f(gMatStack[gMatStackIndex], gMatStack[gMatStackIndex],
                         gCurGraphNodeObject->scale);
    }

    mtxf_to_mtx(mtx, gMatStack[gMatStackIndex]);
    gMatStackFixed[gMatStackIndex] = mtx;
    if (node->displayList != NULL) {
        geo_append_display_list(node->displayList, node->node.flags >> 8);
    }
    if (node->node.children != NULL) {
        geo_process_node_and_siblings(node->node.children);
    }
    gMatStackIndex--;
}

/**
 * Process a display list node. It draws a display list without first pushing
 * a transformation on the stack, so all transformations are inherited from the
 * parent node. It processes its children if it has them.
 */
static void geo_process_display_list(struct GraphNodeDisplayList *node) {
    if (node->displayList != NULL) {
        geo_append_display_list(node->displayList, node->node.flags >> 8);
    }
    if (node->node.children != NULL) {
        geo_process_node_and_siblings(node->node.children);
    }
}

/**
 * Process a generated list. Instead of storing a pointer to a display list,
 * the list is generated on the fly by a function.
 */
static void geo_process_generated_list(struct GraphNodeGenerated *node) {
    if (node->fnNode.func != NULL) {
        Gfx *list = node->fnNode.func(GEO_CONTEXT_RENDER, &node->fnNode.node,
                                     (struct AllocOnlyPool *) gMatStack[gMatStackIndex]);

        if (list != 0) {
            geo_append_display_list((void *) VIRTUAL_TO_PHYSICAL(list), node->fnNode.node.flags >> 8);
        }
    }
    if (node->fnNode.node.children != NULL) {
        geo_process_node_and_siblings(node->fnNode.node.children);
    }
}

/**
 * Process a background node. Tries to retrieve a background display list from
 * the function of the node. If that function is null or returns null, a black
 * rectangle is drawn instead.
 */
static void geo_process_background(struct GraphNodeBackground *node) {
    Gfx *list = NULL;

    if (node->fnNode.func != NULL) {
        list = node->fnNode.func(GEO_CONTEXT_RENDER, &node->fnNode.node,
                                 (struct AllocOnlyPool *) gMatStack[gMatStackIndex]);
    }
    if (list != 0) {
        geo_append_display_list((void *) VIRTUAL_TO_PHYSICAL(list), node->fnNode.node.flags >> 8);
    } else if (gCurGraphNodeMasterList != NULL) {
#ifndef F3DEX_GBI_2E
        Gfx *gfxStart = alloc_display_list(sizeof(Gfx) * 7);
#else
        Gfx *gfxStart = alloc_display_list(sizeof(Gfx) * 8);
#endif
        Gfx *gfx = gfxStart;

        gDPPipeSync(gfx++);
        gDPSetCycleType(gfx++, G_CYC_FILL);
        gDPSetFillColor(gfx++, node->background);
        gDPFillRectangle(gfx++, GFX_DIMENSIONS_RECT_FROM_LEFT_EDGE(0), BORDER_HEIGHT,
        GFX_DIMENSIONS_RECT_FROM_RIGHT_EDGE(0) - 1, SCREEN_HEIGHT - BORDER_HEIGHT - 1);
        gDPPipeSync(gfx++);
        gDPSetCycleType(gfx++, G_CYC_1CYCLE);
        gSPEndDisplayList(gfx++);

        geo_append_display_list((void *) VIRTUAL_TO_PHYSICAL(gfxStart), 0);
    }
    if (node->fnNode.node.children != NULL) {
        geo_process_node_and_siblings(node->fnNode.node.children);
    }
}

/**
 * Render an animated part. The current animation state is not part of the node
 * but set in global variables. If an animated part is skipped, everything afterwards desyncs.
 */
static void geo_process_animated_part(struct GraphNodeAnimatedPart *node) {
    Mat4 matrix;
    Vec3s rotation;
    Vec3f translation;
    Mtx *matrixPtr = alloc_display_list(sizeof(*matrixPtr));
    f32 animX;
    f32 animY;
    f32 animZ;

    vec3s_copy(rotation, gVec3sZero);
    vec3f_set(translation, node->translation[0], node->translation[1], node->translation[2]);
    if (gCurAnimType == ANIM_TYPE_TRANSLATION) {
        animX = sample_animation_value(&gCurrAnimAttribute, FALSE) * gCurAnimTranslationMultiplier;
        animY = sample_animation_value(&gCurrAnimAttribute, FALSE) * gCurAnimTranslationMultiplier;
        animZ = sample_animation_value(&gCurrAnimAttribute, FALSE) * gCurAnimTranslationMultiplier;

        if (gCurDisableMarioAnimHorizontalRootTranslation) {
            translation[1] += animY;
        } else {
            translation[0] += animX;
            translation[1] += animY;
            translation[2] += animZ;
        }
        gCurAnimType = ANIM_TYPE_ROTATION;
    } else {
        if (gCurAnimType == ANIM_TYPE_LATERAL_TRANSLATION) {
            animX = sample_animation_value(&gCurrAnimAttribute, FALSE) * gCurAnimTranslationMultiplier;
            gCurrAnimAttribute += 2;
            animZ = sample_animation_value(&gCurrAnimAttribute, FALSE) * gCurAnimTranslationMultiplier;
            if (!gCurDisableMarioAnimHorizontalRootTranslation) {
                translation[0] += animX;
                translation[2] += animZ;
            }
            gCurAnimType = ANIM_TYPE_ROTATION;
        } else {
            if (gCurAnimType == ANIM_TYPE_VERTICAL_TRANSLATION) {
                gCurrAnimAttribute += 2;
                translation[1] += sample_animation_value(&gCurrAnimAttribute, FALSE)
                                  * gCurAnimTranslationMultiplier;
                gCurrAnimAttribute += 2;
                gCurAnimType = ANIM_TYPE_ROTATION;
            } else if (gCurAnimType == ANIM_TYPE_NO_TRANSLATION) {
                gCurrAnimAttribute += 6;
                gCurAnimType = ANIM_TYPE_ROTATION;
            }
        }
    }

    if (gCurAnimType == ANIM_TYPE_ROTATION) {
        rotation[0] = (s16) round_float(sample_animation_value(&gCurrAnimAttribute, TRUE));
        rotation[1] = (s16) round_float(sample_animation_value(&gCurrAnimAttribute, TRUE));
        rotation[2] = (s16) round_float(sample_animation_value(&gCurrAnimAttribute, TRUE));
    }
    mtxf_rotate_xyz_and_translate(matrix, translation, rotation);
    mtxf_mul(gMatStack[gMatStackIndex + 1], matrix, gMatStack[gMatStackIndex]);
    gMatStackIndex++;
    mtxf_to_mtx(matrixPtr, gMatStack[gMatStackIndex]);
    gMatStackFixed[gMatStackIndex] = matrixPtr;
    if (node->displayList != NULL) {
        geo_append_display_list(node->displayList, node->node.flags >> 8);
    }
    if (node->node.children != NULL) {
        geo_process_node_and_siblings(node->node.children);
    }
    gMatStackIndex--;
}

/**
 * Initialize the animation-related global variables for the currently drawn
 * object's animation.
 */
void geo_set_animation_globals(struct GraphNodeObject_sub *node, struct Object *ownerObj, s32 hasAnimation) {
    struct Animation *anim = node->curAnim;
    s32 objectIndex =
        (ownerObj != NULL && ownerObj >= gObjectPool && ownerObj < &gObjectPool[OBJECT_POOL_CAPACITY])
            ? (s32) (ownerObj - gObjectPool)
            : -1;
    UNUSED s32 unusedHasAnimation = hasAnimation;

    if (anim->flags & ANIM_FLAG_HOR_TRANS) {
        gCurAnimType = ANIM_TYPE_VERTICAL_TRANSLATION;
    } else if (anim->flags & ANIM_FLAG_VERT_TRANS) {
        gCurAnimType = ANIM_TYPE_LATERAL_TRANSLATION;
    } else if (anim->flags & ANIM_FLAG_6) {
        gCurAnimType = ANIM_TYPE_NO_TRANSLATION;
    } else {
        gCurAnimType = ANIM_TYPE_TRANSLATION;
    }

    gCurDisableMarioAnimHorizontalRootTranslation =
        (ownerObj == gMarioObject && should_disable_mario_anim_root_translation());

    gCurrAnimFrameFixed = get_anim_frame_fixed(node);
    gPrevAnimFrame = node->animFrame;
    gPrevAnimFrameFixed = gCurrAnimFrameFixed;
    gRenderAnimFrameFixed = gCurrAnimFrameFixed;
    gCurrAnimFrame = GET_HIGH_S16_OF_32(gRenderAnimFrameFixed);
    gCurAnimInterpolation = 0.0f;
    gCurAnimCrossBlend = FALSE;
    gPrevAnimAttribute = NULL;
    gPrevAnimData = NULL;

    if (should_interpolate_object_render_state(ownerObj) && objectIndex >= 0
        && objectIndex < OBJECT_POOL_CAPACITY) {
        gPrevAnimFrame = sPrevObjectAnimFrame[objectIndex];
        gPrevAnimFrameFixed = sPrevObjectAnimFrameFixed[objectIndex];

        if (sRenderObjectAnimId[objectIndex] == node->animID) {
            gRenderAnimFrameFixed = interpolate_anim_frame_fixed(node, gPrevAnimFrameFixed,
                                                                 gCurrAnimFrameFixed,
                                                                 gRenderInterpolationFactor);
            gCurrAnimFrame = GET_HIGH_S16_OF_32(gRenderAnimFrameFixed);
            gCurAnimInterpolation = 1.0f;
        } else if (sPrevObjectAnim[objectIndex] != NULL) {
            gCurAnimInterpolation = 1.0f;
            gCurAnimCrossBlend = TRUE;
            gPrevAnimAttribute = segmented_to_virtual((void *) sPrevObjectAnim[objectIndex]->index);
            gPrevAnimData = segmented_to_virtual((void *) sPrevObjectAnim[objectIndex]->values);
        }
    }

    gCurAnimEnabled = (anim->flags & ANIM_FLAG_5) == 0;
    gCurrAnimAttribute = segmented_to_virtual((void *) anim->index);
    gCurAnimData = segmented_to_virtual((void *) anim->values);

    if (anim->unk02 == 0) {
        gCurAnimTranslationMultiplier = 1.0f;
    } else {
        gCurAnimTranslationMultiplier = (f32) node->animYTrans / (f32) anim->unk02;
    }
}

/**
 * Process a shadow node. Renders a shadow under an object offset by the
 * translation of the first animated component and rotated according to
 * the floor below it.
 */
static void geo_process_shadow(struct GraphNodeShadow *node) {
    Gfx *shadowList;
    Mat4 mtxf;
    Vec3f shadowPos;
    Vec3f animOffset;
    Vec3s shadowAngle;
    f32 objScale;
    f32 shadowScale;
    f32 sinAng;
    f32 cosAng;
    struct GraphNode *geo;
    Mtx *mtx;

    if (gCurGraphNodeCamera != NULL && gCurGraphNodeObject != NULL) {
        if (gCurGraphNodeHeldObject != NULL) {
            get_pos_from_transform_mtx(shadowPos, gMatStack[gMatStackIndex],
                                       *gCurGraphNodeCamera->matrixPtr);
            shadowScale = node->shadowScale;
        } else if (gCurGraphNodeObject == (struct GraphNodeObject *) gMarioObject
                   && should_use_high_refresh_gameplay_path()) {
            get_interpolated_mario_root_transform(shadowPos, shadowAngle);
            shadowScale = node->shadowScale * gCurGraphNodeObject->scale[0];
        } else {
            vec3f_copy(shadowPos, gCurGraphNodeObject->pos);
            shadowScale = node->shadowScale * gCurGraphNodeObject->scale[0];
        }

        objScale = 1.0f;
        if (gCurAnimEnabled != 0) {
            if (gCurAnimType == ANIM_TYPE_TRANSLATION
                || gCurAnimType == ANIM_TYPE_LATERAL_TRANSLATION) {
                geo = node->node.children;
                if (geo != NULL && geo->type == GRAPH_NODE_TYPE_SCALE) {
                    objScale = ((struct GraphNodeScale *) geo)->scale;
                }
                animOffset[0] =
                    sample_animation_value(&gCurrAnimAttribute, FALSE) * gCurAnimTranslationMultiplier
                    * objScale;
                animOffset[1] = 0.0f;
                gCurrAnimAttribute += 2;
                animOffset[2] =
                    sample_animation_value(&gCurrAnimAttribute, FALSE) * gCurAnimTranslationMultiplier
                    * objScale;
                gCurrAnimAttribute -= 6;

                // simple matrix rotation so the shadow offset rotates along with the object
                if (gCurGraphNodeObject == (struct GraphNodeObject *) gMarioObject
                    && should_use_high_refresh_gameplay_path()) {
                    sinAng = sins(shadowAngle[1]);
                    cosAng = coss(shadowAngle[1]);
                } else {
                    sinAng = sins(gCurGraphNodeObject->angle[1]);
                    cosAng = coss(gCurGraphNodeObject->angle[1]);
                }

                if (!(gCurGraphNodeObject == (struct GraphNodeObject *) gMarioObject
                      && (gCurDisableMarioAnimHorizontalRootTranslation
                          || (gMarioState->action & ACT_FLAG_RIDING_SHELL)))) {
                    shadowPos[0] += animOffset[0] * cosAng + animOffset[2] * sinAng;
                    shadowPos[2] += -animOffset[0] * sinAng + animOffset[2] * cosAng;
                }
            }
        }

        shadowList = create_shadow_below_xyz(shadowPos[0], shadowPos[1], shadowPos[2], shadowScale,
                                             node->shadowSolidity, node->shadowType);
        if (shadowList != NULL) {
            mtx = alloc_display_list(sizeof(*mtx));
            gMatStackIndex++;
            mtxf_translate(mtxf, shadowPos);
            mtxf_mul(gMatStack[gMatStackIndex], mtxf, *gCurGraphNodeCamera->matrixPtr);
            mtxf_to_mtx(mtx, gMatStack[gMatStackIndex]);
            gMatStackFixed[gMatStackIndex] = mtx;
            if (gShadowAboveWaterOrLava == 1) {
                geo_append_display_list((void *) VIRTUAL_TO_PHYSICAL(shadowList), 4);
            } else if (gMarioOnIceOrCarpet == 1) {
                geo_append_display_list((void *) VIRTUAL_TO_PHYSICAL(shadowList), 5);
            } else {
                geo_append_display_list((void *) VIRTUAL_TO_PHYSICAL(shadowList), 6);
            }
            gMatStackIndex--;
        }
    }
    if (node->node.children != NULL) {
        geo_process_node_and_siblings(node->node.children);
    }
}

/**
 * Check whether an object is in view to determine whether it should be drawn.
 * This is known as frustum culling.
 * It checks whether the object is far away, very close / behind the camera,
 * or horizontally out of view. It does not check whether it is vertically
 * out of view. It assumes a sphere of 300 units around the object's position
 * unless the object has a culling radius node that specifies otherwise.
 *
 * The matrix parameter should be the top of the matrix stack, which is the
 * object's transformation matrix times the camera 'look-at' matrix. The math
 * is counter-intuitive, but it checks column 3 (translation vector) of this
 * matrix to determine where the origin (0,0,0) in object space will be once
 * transformed to camera space (x+ = right, y+ = up, z = 'coming out the screen').
 * In 3D graphics, you typically model the world as being moved in front of a
 * static camera instead of a moving camera through a static world, which in
 * this case simplifies calculations. Note that the perspective matrix is not
 * on the matrix stack, so there are still calculations with the fov to compute
 * the slope of the lines of the frustum.
 *
 *        z-
 *
 *  \     |     /
 *   \    |    /
 *    \   |   /
 *     \  |  /
 *      \ | /
 *       \|/
 *        C       x+
 *
 * Since (0,0,0) is unaffected by rotation, columns 0, 1 and 2 are ignored.
 */
static int obj_is_in_view(struct GraphNodeObject *node, Mat4 matrix) {
    s16 cullingRadius;
    s16 halfFov; // half of the fov in in-game angle units instead of degrees
    struct GraphNode *geo;
    f32 hScreenEdge;

    if (node->node.flags & GRAPH_RENDER_INVISIBLE) {
        return FALSE;
    }

    geo = node->sharedChild;

    // ! @bug The aspect ratio is not accounted for. When the fov value is 45,
    // the horizontal effective fov is actually 60 degrees, so you can see objects
    // visibly pop in or out at the edge of the screen.
    halfFov = (gCurGraphNodeCamFrustum->fov / 2.0f + 1.0f) * 32768.0f / 180.0f + 0.5f;

    hScreenEdge = -matrix[3][2] * sins(halfFov) / coss(halfFov);
    // -matrix[3][2] is the depth, which gets multiplied by tan(halfFov) to get
    // the amount of units between the center of the screen and the horizontal edge
    // given the distance from the object to the camera.

    // This multiplication should really be performed on 4:3 as well,
    // but the issue will be more apparent on widescreen.
    hScreenEdge *= GFX_DIMENSIONS_ASPECT_RATIO;

    if (geo != NULL && geo->type == GRAPH_NODE_TYPE_CULLING_RADIUS) {
        cullingRadius =
            (f32)((struct GraphNodeCullingRadius *) geo)->cullingRadius; //! Why is there a f32 cast?
    } else {
        cullingRadius = 300;
    }

    // Don't render if the object is close to or behind the camera
    if (matrix[3][2] > -100.0f + cullingRadius) {
        return FALSE;
    }

    //! This makes the HOLP not update when the camera is far away, and it
    //  makes PU travel safe when the camera is locked on the main map.
    //  If Mario were rendered with a depth over 65536 it would cause overflow
    //  when converting the transformation matrix to a fixed point matrix.
    if (matrix[3][2] < -20000.0f - cullingRadius) {
        return FALSE;
    }

    // Check whether the object is horizontally in view
    if (matrix[3][0] > hScreenEdge + cullingRadius) {
        return FALSE;
    }
    if (matrix[3][0] < -hScreenEdge - cullingRadius) {
        return FALSE;
    }
    return TRUE;
}

/**
 * Process an object node.
 */
static void geo_process_object(struct Object *node) {
    Mat4 mtxf;
    Mat4 interpolatedMarioThrowMatrix;
    Mat4 interpolatedObjectThrowMatrix;
    s32 hasAnimation = (node->header.gfx.node.flags & GRAPH_RENDER_HAS_ANIMATION) != 0;
    s32 objectIndex = (s32) (node - gObjectPool);
    s32 useRenderAnimClock = FALSE;
    s32 useMarioRootSnapshots = FALSE;
    Vec3f interpolatedPos;
    Vec3f interpolatedScale;
    Vec3s interpolatedAngle;
    s16 yawDelta;
    f32 renderT = gRenderInterpolationFactor;

    if (node->header.gfx.unk18 == gCurGraphNodeRoot->areaIndex) {
        if (hasAnimation && node->header.gfx.unk38.curAnim != NULL
            && should_use_forward_animation_prediction(&node->header.gfx.unk38,
                                                       node->header.gfx.unk38.curAnim, objectIndex)) {
            useRenderAnimClock = TRUE;
        }

        if (should_use_high_refresh_gameplay_path()) {
            if (!should_interpolate_object_render_state(node)) {
                vec3f_copy(interpolatedPos, node->header.gfx.pos);
                vec3s_copy(interpolatedAngle, node->header.gfx.angle);
            } else if (objectIndex >= 0 && objectIndex < OBJECT_POOL_CAPACITY) {
                if (node == gMarioObject && sMarioRootSnapshotValid && should_use_mario_root_snapshots()) {
                    vec3f_lerp(interpolatedPos, sPrevMarioRootPos, sCurrMarioRootPos, renderT);
                    vec3s_lerp_angle(interpolatedAngle, sPrevMarioRootAngle, sCurrMarioRootAngle, renderT);
                    useMarioRootSnapshots = TRUE;
                } else if (should_disable_object_transform_interpolation(node)) {
                    vec3f_copy(interpolatedPos, node->header.gfx.pos);
                    vec3s_copy(interpolatedAngle, node->header.gfx.angle);
                } else {
                    yawDelta = (s16) (node->header.gfx.angle[1] - sPrevObjectAngle[objectIndex][1]);

                    if (!should_force_object_interpolation(node)
                        && (vec3f_dist_sq(sPrevObjectPos[objectIndex], node->header.gfx.pos) > 2500.0f
                            || abs(yawDelta) > 0x2000)) {
                        vec3f_copy(interpolatedPos, node->header.gfx.pos);
                        vec3s_copy(interpolatedAngle, node->header.gfx.angle);
                    } else {
                        vec3f_lerp(interpolatedPos, sPrevObjectPos[objectIndex], node->header.gfx.pos, renderT);
                        vec3s_lerp_angle(interpolatedAngle, sPrevObjectAngle[objectIndex],
                                         node->header.gfx.angle, renderT);
                    }
                }
            } else {
                vec3f_copy(interpolatedPos, node->header.gfx.pos);
                vec3s_copy(interpolatedAngle, node->header.gfx.angle);
            }
        } else if (objectIndex >= 0 && objectIndex < OBJECT_POOL_CAPACITY) {
            yawDelta = (s16) (node->header.gfx.angle[1] - sPrevObjectAngle[objectIndex][1]);
            if (useRenderAnimClock
                || vec3f_dist_sq(sPrevObjectPos[objectIndex], node->header.gfx.pos) > 2500.0f
                || abs(yawDelta) > 0x2000) {
                vec3f_copy(interpolatedPos, node->header.gfx.pos);
                vec3s_copy(interpolatedAngle, node->header.gfx.angle);
            } else {
                vec3f_lerp(interpolatedPos, sPrevObjectPos[objectIndex], node->header.gfx.pos, renderT);
                vec3s_lerp_angle(interpolatedAngle, sPrevObjectAngle[objectIndex], node->header.gfx.angle,
                                 renderT);
            }
        } else {
            vec3f_copy(interpolatedPos, node->header.gfx.pos);
            vec3s_copy(interpolatedAngle, node->header.gfx.angle);
        }

        if (should_interpolate_object_render_state(node)
            && !should_disable_object_transform_interpolation(node)
            && objectIndex >= 0 && objectIndex < OBJECT_POOL_CAPACITY) {
            vec3f_lerp(interpolatedScale, sPrevObjectScale[objectIndex], node->header.gfx.scale, renderT);
        } else {
            vec3f_copy(interpolatedScale, node->header.gfx.scale);
        }

        if (node == gMarioObject && should_use_high_refresh_gameplay_path()) {
            interpolatedPos[1] += get_interpolated_mario_root_y_offset();
        }

        if (node->header.gfx.throwMatrix != NULL
            && !(node == gMarioObject && !should_use_mario_throw_matrix_for_render())) {
            if (objectIndex >= 0 && objectIndex < OBJECT_POOL_CAPACITY) {
                mtxf_copy(sCurrObjectThrowMatrix[objectIndex], *node->header.gfx.throwMatrix);
                sCurrObjectThrowMatrixValid[objectIndex] = TRUE;
            }
            if (useMarioRootSnapshots && sPrevMarioThrowMatrixValid && sCurrMarioThrowMatrixValid) {
                mat4_lerp(interpolatedMarioThrowMatrix, sPrevMarioThrowMatrix, sCurrMarioThrowMatrix,
                          renderT);
                mtxf_mul(gMatStack[gMatStackIndex + 1], interpolatedMarioThrowMatrix,
                         gMatStack[gMatStackIndex]);
            } else if (should_interpolate_object_render_state(node)
                       && objectIndex >= 0 && objectIndex < OBJECT_POOL_CAPACITY
                       && sPrevObjectThrowMatrixValid[objectIndex]) {
                mat4_lerp(interpolatedObjectThrowMatrix, sPrevObjectThrowMatrix[objectIndex],
                          *node->header.gfx.throwMatrix, renderT);
                mtxf_mul(gMatStack[gMatStackIndex + 1], interpolatedObjectThrowMatrix,
                         gMatStack[gMatStackIndex]);
            } else {
                mtxf_mul(gMatStack[gMatStackIndex + 1], *node->header.gfx.throwMatrix,
                         gMatStack[gMatStackIndex]);
            }
        } else if (node->header.gfx.node.flags & GRAPH_RENDER_CYLBOARD) {
            mtxf_cylboard(gMatStack[gMatStackIndex + 1], gMatStack[gMatStackIndex],
                          interpolatedPos, gCurGraphNodeCamera->roll);
        } else if (node->header.gfx.node.flags & GRAPH_RENDER_BILLBOARD) {
            mtxf_billboard(gMatStack[gMatStackIndex + 1], gMatStack[gMatStackIndex],
                           interpolatedPos, gCurGraphNodeCamera->roll);
        } else {
            mtxf_rotate_zxy_and_translate(mtxf, interpolatedPos, interpolatedAngle);
            mtxf_mul(gMatStack[gMatStackIndex + 1], mtxf, gMatStack[gMatStackIndex]);
        }

        mtxf_scale_vec3f(gMatStack[gMatStackIndex + 1], gMatStack[gMatStackIndex + 1],
                         interpolatedScale);
        node->header.gfx.throwMatrix = &gMatStack[++gMatStackIndex];
        node->header.gfx.cameraToObject[0] = gMatStack[gMatStackIndex][3][0];
        node->header.gfx.cameraToObject[1] = gMatStack[gMatStackIndex][3][1];
        node->header.gfx.cameraToObject[2] = gMatStack[gMatStackIndex][3][2];

        // FIXME: correct types
        if (node->header.gfx.unk38.curAnim != NULL) {
            geo_set_animation_globals(&node->header.gfx.unk38, node, hasAnimation);
        }
        if (obj_is_in_view(&node->header.gfx, gMatStack[gMatStackIndex])) {
            Mtx *mtx = alloc_display_list(sizeof(*mtx));

            mtxf_to_mtx(mtx, gMatStack[gMatStackIndex]);
            gMatStackFixed[gMatStackIndex] = mtx;
            if (node->header.gfx.sharedChild != NULL) {
                gCurGraphNodeObject = (struct GraphNodeObject *) node;
                node->header.gfx.sharedChild->parent = &node->header.gfx.node;
                geo_process_node_and_siblings(node->header.gfx.sharedChild);
                node->header.gfx.sharedChild->parent = NULL;
                gCurGraphNodeObject = NULL;
            }
            if (node->header.gfx.node.children != NULL) {
                geo_process_node_and_siblings(node->header.gfx.node.children);
            }
        }

        gMatStackIndex--;
        gCurAnimType = ANIM_TYPE_NONE;
        node->header.gfx.throwMatrix = NULL;
    }
}

/**
 * Process an object parent node. Temporarily assigns itself as the parent of
 * the subtree rooted at 'sharedChild' and processes the subtree, after which the
 * actual children are be processed. (in practice they are null though)
 */
static void geo_process_object_parent(struct GraphNodeObjectParent *node) {
    if (node->sharedChild != NULL) {
        node->sharedChild->parent = (struct GraphNode *) node;
        geo_process_node_and_siblings(node->sharedChild);
        node->sharedChild->parent = NULL;
    }
    if (node->node.children != NULL) {
        geo_process_node_and_siblings(node->node.children);
    }
}

/**
 * Process a held object node.
 */
void geo_process_held_object(struct GraphNodeHeldObject *node) {
    Mat4 mat;
    Vec3f translation;
    Mtx *mtx = alloc_display_list(sizeof(*mtx));

#ifdef F3DEX_GBI_2
    gSPLookAt(gDisplayListHead++, &lookAt);
#endif

    if (node->fnNode.func != NULL) {
        node->fnNode.func(GEO_CONTEXT_RENDER, &node->fnNode.node, gMatStack[gMatStackIndex]);
    }
    if (node->objNode != NULL && node->objNode->header.gfx.sharedChild != NULL) {
        s32 hasAnimation = (node->objNode->header.gfx.node.flags & GRAPH_RENDER_HAS_ANIMATION) != 0;

        translation[0] = node->translation[0] / 4.0f;
        translation[1] = node->translation[1] / 4.0f;
        translation[2] = node->translation[2] / 4.0f;

        mtxf_translate(mat, translation);
        mtxf_copy(gMatStack[gMatStackIndex + 1], *gCurGraphNodeObject->throwMatrix);
        gMatStack[gMatStackIndex + 1][3][0] = gMatStack[gMatStackIndex][3][0];
        gMatStack[gMatStackIndex + 1][3][1] = gMatStack[gMatStackIndex][3][1];
        gMatStack[gMatStackIndex + 1][3][2] = gMatStack[gMatStackIndex][3][2];
        mtxf_mul(gMatStack[gMatStackIndex + 1], mat, gMatStack[gMatStackIndex + 1]);
        mtxf_scale_vec3f(gMatStack[gMatStackIndex + 1], gMatStack[gMatStackIndex + 1],
                         node->objNode->header.gfx.scale);
        if (node->fnNode.func != NULL) {
            node->fnNode.func(GEO_CONTEXT_HELD_OBJ, &node->fnNode.node,
                              (struct AllocOnlyPool *) gMatStack[gMatStackIndex + 1]);
        }
        gMatStackIndex++;
        mtxf_to_mtx(mtx, gMatStack[gMatStackIndex]);
        gMatStackFixed[gMatStackIndex] = mtx;
        gGeoTempState.type = gCurAnimType;
        gGeoTempState.enabled = gCurAnimEnabled;
        gGeoTempState.frame = gCurrAnimFrame;
        gGeoTempState.prevFrame = gPrevAnimFrame;
        gGeoTempState.frameFixed = gCurrAnimFrameFixed;
        gGeoTempState.prevFrameFixed = gPrevAnimFrameFixed;
        gGeoTempState.interpolation = gCurAnimInterpolation;
        gGeoTempState.translationMultiplier = gCurAnimTranslationMultiplier;
        gGeoTempState.attribute = gCurrAnimAttribute;
        gGeoTempState.data = gCurAnimData;
        gGeoTempState.crossBlend = gCurAnimCrossBlend;
        gGeoTempState.prevAttribute = gPrevAnimAttribute;
        gGeoTempState.prevData = gPrevAnimData;
        gCurAnimType = 0;
        gCurGraphNodeHeldObject = (void *) node;
        if (node->objNode->header.gfx.unk38.curAnim != NULL) {
            geo_set_animation_globals(&node->objNode->header.gfx.unk38, node->objNode, hasAnimation);
        }

        geo_process_node_and_siblings(node->objNode->header.gfx.sharedChild);
        gCurGraphNodeHeldObject = NULL;
        gCurAnimType = gGeoTempState.type;
        gCurAnimEnabled = gGeoTempState.enabled;
        gCurrAnimFrame = gGeoTempState.frame;
        gPrevAnimFrame = gGeoTempState.prevFrame;
        gCurrAnimFrameFixed = gGeoTempState.frameFixed;
        gPrevAnimFrameFixed = gGeoTempState.prevFrameFixed;
        gCurAnimInterpolation = gGeoTempState.interpolation;
        gCurAnimTranslationMultiplier = gGeoTempState.translationMultiplier;
        gCurrAnimAttribute = gGeoTempState.attribute;
        gCurAnimData = gGeoTempState.data;
        gCurAnimCrossBlend = gGeoTempState.crossBlend;
        gPrevAnimAttribute = gGeoTempState.prevAttribute;
        gPrevAnimData = gGeoTempState.prevData;
        gMatStackIndex--;
    }

    if (node->fnNode.node.children != NULL) {
        geo_process_node_and_siblings(node->fnNode.node.children);
    }
}

/**
 * Processes the children of the given GraphNode if it has any
 */
void geo_try_process_children(struct GraphNode *node) {
    if (node->children != NULL) {
        geo_process_node_and_siblings(node->children);
    }
}

/**
 * Process a generic geo node and its siblings.
 * The first argument is the start node, and all its siblings will
 * be iterated over.
 */
void geo_process_node_and_siblings(struct GraphNode *firstNode) {
    s16 iterateChildren = TRUE;
    struct GraphNode *curGraphNode = firstNode;
    struct GraphNode *parent = curGraphNode->parent;

    // In the case of a switch node, exactly one of the children of the node is
    // processed instead of all children like usual
    if (parent != NULL) {
        iterateChildren = (parent->type != GRAPH_NODE_TYPE_SWITCH_CASE);
    }

    do {
        if (curGraphNode->flags & GRAPH_RENDER_ACTIVE) {
            if (curGraphNode->flags & GRAPH_RENDER_CHILDREN_FIRST) {
                geo_try_process_children(curGraphNode);
            } else {
                switch (curGraphNode->type) {
                    case GRAPH_NODE_TYPE_ORTHO_PROJECTION:
                        geo_process_ortho_projection((struct GraphNodeOrthoProjection *) curGraphNode);
                        break;
                    case GRAPH_NODE_TYPE_PERSPECTIVE:
                        geo_process_perspective((struct GraphNodePerspective *) curGraphNode);
                        break;
                    case GRAPH_NODE_TYPE_MASTER_LIST:
                        geo_process_master_list((struct GraphNodeMasterList *) curGraphNode);
                        break;
                    case GRAPH_NODE_TYPE_LEVEL_OF_DETAIL:
                        geo_process_level_of_detail((struct GraphNodeLevelOfDetail *) curGraphNode);
                        break;
                    case GRAPH_NODE_TYPE_SWITCH_CASE:
                        geo_process_switch((struct GraphNodeSwitchCase *) curGraphNode);
                        break;
                    case GRAPH_NODE_TYPE_CAMERA:
                        geo_process_camera((struct GraphNodeCamera *) curGraphNode);
                        break;
                    case GRAPH_NODE_TYPE_TRANSLATION_ROTATION:
                        geo_process_translation_rotation(
                            (struct GraphNodeTranslationRotation *) curGraphNode);
                        break;
                    case GRAPH_NODE_TYPE_TRANSLATION:
                        geo_process_translation((struct GraphNodeTranslation *) curGraphNode);
                        break;
                    case GRAPH_NODE_TYPE_ROTATION:
                        geo_process_rotation((struct GraphNodeRotation *) curGraphNode);
                        break;
                    case GRAPH_NODE_TYPE_OBJECT:
                        geo_process_object((struct Object *) curGraphNode);
                        break;
                    case GRAPH_NODE_TYPE_ANIMATED_PART:
                        geo_process_animated_part((struct GraphNodeAnimatedPart *) curGraphNode);
                        break;
                    case GRAPH_NODE_TYPE_BILLBOARD:
                        geo_process_billboard((struct GraphNodeBillboard *) curGraphNode);
                        break;
                    case GRAPH_NODE_TYPE_DISPLAY_LIST:
                        geo_process_display_list((struct GraphNodeDisplayList *) curGraphNode);
                        break;
                    case GRAPH_NODE_TYPE_SCALE:
                        geo_process_scale((struct GraphNodeScale *) curGraphNode);
                        break;
                    case GRAPH_NODE_TYPE_SHADOW:
                        geo_process_shadow((struct GraphNodeShadow *) curGraphNode);
                        break;
                    case GRAPH_NODE_TYPE_OBJECT_PARENT:
                        geo_process_object_parent((struct GraphNodeObjectParent *) curGraphNode);
                        break;
                    case GRAPH_NODE_TYPE_GENERATED_LIST:
                        geo_process_generated_list((struct GraphNodeGenerated *) curGraphNode);
                        break;
                    case GRAPH_NODE_TYPE_BACKGROUND:
                        geo_process_background((struct GraphNodeBackground *) curGraphNode);
                        break;
                    case GRAPH_NODE_TYPE_HELD_OBJ:
                        geo_process_held_object((struct GraphNodeHeldObject *) curGraphNode);
                        break;
                    default:
                        geo_try_process_children((struct GraphNode *) curGraphNode);
                        break;
                }
            }
        } else {
            if (curGraphNode->type == GRAPH_NODE_TYPE_OBJECT) {
                ((struct GraphNodeObject *) curGraphNode)->throwMatrix = NULL;
            }
        }
    } while (iterateChildren && (curGraphNode = curGraphNode->next) != firstNode);
}

/**
 * Process a root node. This is the entry point for processing the scene graph.
 * The root node itself sets up the viewport, then all its children are processed
 * to set up the projection and draw display lists.
 */
void geo_process_root(struct GraphNodeRoot *node, Vp *b, Vp *c, s32 clearColor) {
    UNUSED s32 unused;

    if (node->node.flags & GRAPH_RENDER_ACTIVE) {
        Mtx *initialMatrix;
        Vp *viewport = alloc_display_list(sizeof(*viewport));

        gDisplayListHeap = alloc_only_pool_init(main_pool_available() - sizeof(struct AllocOnlyPool),
                                                MEMORY_POOL_LEFT);
        initialMatrix = alloc_display_list(sizeof(*initialMatrix));
        gMatStackIndex = 0;
        gCurAnimType = 0;
        vec3s_set(viewport->vp.vtrans, node->x * 4, node->y * 4, 511);
        vec3s_set(viewport->vp.vscale, node->width * 4, node->height * 4, 511);
        if (b != NULL) {
            clear_frame_buffer(clearColor);
            make_viewport_clip_rect(b);
            *viewport = *b;
        }

        else if (c != NULL) {
            clear_frame_buffer(clearColor);
            make_viewport_clip_rect(c);
        }

        mtxf_identity(gMatStack[gMatStackIndex]);
        mtxf_to_mtx(initialMatrix, gMatStack[gMatStackIndex]);
        gMatStackFixed[gMatStackIndex] = initialMatrix;
        gSPViewport(gDisplayListHead++, VIRTUAL_TO_PHYSICAL(viewport));
        gSPMatrix(gDisplayListHead++, VIRTUAL_TO_PHYSICAL(gMatStackFixed[gMatStackIndex]),
                  G_MTX_MODELVIEW | G_MTX_LOAD | G_MTX_NOPUSH);
        gCurGraphNodeRoot = node;
        if (node->node.children != NULL) {
            geo_process_node_and_siblings(node->node.children);
        }
        gCurGraphNodeRoot = NULL;
        if (gShowDebugText) {
            print_text_fmt_int(180, 36, "MEM %d",
                               gDisplayListHeap->totalSpace - gDisplayListHeap->usedSpace);
        }
        main_pool_free(gDisplayListHeap);
    }
}
