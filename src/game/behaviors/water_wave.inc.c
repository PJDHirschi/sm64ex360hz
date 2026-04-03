// water_wave.c.inc
// TODO: Rename to avoid confusion with water_splashes_and_waves

void bhv_object_water_wave_init(void) {
    o->oPosY = find_water_level(o->oPosX, o->oPosZ);
}

void bhv_object_water_wave_loop(void) {
    u32 nextTimer = obj_increment_timer_u32(o->oTimer, 0xFFFFFFFF);
    if (nextTimer >= 16)
        o->activeFlags = ACTIVE_FLAG_DEACTIVATED;
}
