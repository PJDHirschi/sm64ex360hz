#ifndef RENDERING_GRAPH_NODE_H
#define RENDERING_GRAPH_NODE_H

#include <PR/ultratypes.h>

#include "engine/graph_node.h"

extern struct GraphNodeRoot *gCurGraphNodeRoot;
extern struct GraphNodeMasterList *gCurGraphNodeMasterList;
extern struct GraphNodePerspective *gCurGraphNodeCamFrustum;
extern struct GraphNodeCamera *gCurGraphNodeCamera;
extern struct GraphNodeObject *gCurGraphNodeObject;
extern struct GraphNodeHeldObject *gCurGraphNodeHeldObject;
extern u16 gAreaUpdateCounter;

// after processing an object, the type is reset to this
#define ANIM_TYPE_NONE                  0

// Not all parts have full animation: to save space, some animations only
// have xz, y, or no translation at all. All animations have rotations though
#define ANIM_TYPE_TRANSLATION           1
#define ANIM_TYPE_VERTICAL_TRANSLATION  2
#define ANIM_TYPE_LATERAL_TRANSLATION   3
#define ANIM_TYPE_NO_TRANSLATION        4

// Every animation includes rotation, after processing any of the above
// translation types the type is set to this
#define ANIM_TYPE_ROTATION              5

void geo_process_node_and_siblings(struct GraphNode *firstNode);
void geo_process_root(struct GraphNodeRoot *node, Vp *b, Vp *c, s32 clearColor);
void geo_prepare_frame_interpolation(void);
void geo_capture_current_mario_root_state(void);
void geo_sync_animation_frame_assists(void);
void geo_finalize_animation_states(void);
void geo_advance_render_animation_time(f32 renderDeltaFrames);
void geo_sync_visual_animation_state(struct GraphNodeObject_sub *animInfo);
s16 geo_get_prev_object_anim_frame(struct Object *obj);
s16 geo_get_interpolated_object_anim_frame(struct Object *obj);
s32 geo_get_prev_object_anim_state(struct Object *obj);
void geo_sync_object_interpolation_state(struct Object *obj);
void geo_get_interpolated_camera(Vec3f outPos, Vec3f outFocus, s16 *outRoll);

#endif // RENDERING_GRAPH_NODE_H
