// white_puff.c.inc

void bhv_white_puff_1_loop(void) {
    f32 sp1C = 0.1f;
    f32 sp18 = 0.5f;
    u32 nextTimer = obj_increment_timer_u32(o->oTimer, 0xFFFFFFFF);
    if (o->oTimer == 0) {
        obj_translate_xz_random(o, 40.0f);
        o->oPosY += 30.0f;
    }
    cur_obj_scale((f32) nextTimer * sp18 + sp1C);
    o->oOpacity = 50;
    cur_obj_move_using_fvel_and_gravity();
    if (nextTimer > 4)
        obj_mark_for_deletion(o);
}

void bhv_white_puff_2_loop(void) {
    if (o->oTimer == 0)
        obj_translate_xz_random(o, 40.0f);
}
