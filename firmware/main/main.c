#include <assert.h>
#include <math.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_attr.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "diag.h"
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lvgl.h"
#include "display/lv_display_private.h"
#include "cJSON.h"

#include "app_mods.h"
#include "bot_behavior.h"
#include "bot_face.h"
#include "bot_view.h"
#include "chase_ctl.h"
#include "bot_shape.h"
#include "panel_check.h"
#include "esp_random.h"
#include "config_store.h"
#include "dim.h"
#include "dim_ctl.h"
#include "ember_client.h"
#include "ember_host.h"
#include "http_conn.h"
#include "input_route.h"
#include "iris.h"
#include "iris_fx.h"
#include "join_view.h"
#include "link_task.h"
#include "claim_client.h"
#include "controls_view.h"
#include "day_client.h"
#include "day_view.h"
#include "pomo_client.h"
#include "pomo_view.h"
#include "print_client.h"
#include "print_view.h"
#include "room_page.h"
#include "nowplaying_client.h"
#include "nowplaying_view.h"
#include "ota_client.h"
#include "ota_face.h"
#include "overlays.h"
#include "page_canvas.h"
#include "page_frame.h"
#include "page_fx.h"
#include "timing.h"
#include "touch_swipe.h"
#include "two_core.h"
#include "page_ops.h"
#include "pages.h"
#include "provision_usb.h"
#include "screen_snap.h"
#include "reset_gesture.h"
#include "scene.h"
#include "stats_task.h"
#include "weather_client.h"
#include "temp_face.h"
#include "usage_client.h"
#include "usage_view.h"
#include "moment_view.h"
#include "moments.h"
#include "print_jump_ctl.h"
#include "room_mod.h"
#include "music_view.h"
#include "shown.h"
#include "wx_shift.h"
#include "bsp_knob_15_md50et.h"

static const char *TAG = "cinder";

#define DEGREES_PER_DETENT 15.0
#define LIDS_OFF_S 0.012

static bool s_setup;
static join_label_t s_join_shown;
static int s_join_code = -1;
static pages_nav_t s_nav = {.n = 1};
static uint32_t s_settings_gen;
static uint32_t s_pages_visible;
static knob_settings_t *s_ks_lv;
static lv_obj_t *s_bot_page;
static double s_last_frame_t;

static bot_t s_bot;
static bot_pose_t s_last_pose;
static bool s_drawn;
static EXT_RAM_BSS_ATTR bool s_usage_on;
static EXT_RAM_BSS_ATTR wx_shift_t s_bot_shift;
static double s_ring_deg;
static int s_demo_index;
static double s_demo_until;
static double s_demo_hold_s = 20.0;

static bool s_bot_shown;
static bool s_lids_opening;
static EXT_RAM_BSS_ATTR double s_lids_at;
static ember_host_info_t s_wait_host;
static double s_pose_drawn_at;
static atomic_int s_frames;
static atomic_int s_cur_mood;

static const bot_mood_t DEMO_MOODS[] = {BOT_IDLE, BOT_WORKING, BOT_WAITING, BOT_DONE, BOT_ERROR};

static double now_s(void) { return esp_timer_get_time() / 1e6; }

void page_bot_show(bool on)
{
    if (!s_bot_page) return;
    if (!on) {
        usage_view_close();
        s_usage_on = false;
        bot_face_leave();
    }
    if (on && s_usage_on) return;
    if (on && lv_obj_has_flag(s_bot_page, LV_OBJ_FLAG_HIDDEN)) s_bot_shown = true;
    if (on) lv_obj_remove_flag(s_bot_page, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_add_flag(s_bot_page, LV_OBJ_FLAG_HIDDEN);
    if (on) s_drawn = false;
}

static bool s_ota_paused;
static bool ota_frame(void)
{
    if (ota_face_frame()) {
        print_jump_ctl_hold(now_s());
        if (!s_ota_paused) {
            s_ota_paused = true;
            ember_client_demo_input();
            if (scene_on()) scene_end(now_s());
            scene_resume_cancel();
            pages_hide_all();
            page_fx_pause();
            overlays_pause();
            bot_face_tick(now_s(), true);
            bot_view_rim_hold(true);
            moment_view_hold(true);
            moment_unact(now_s());
            music_view_hold(true);
            music_unact(now_s());
        }
        temp_face_hold(true);
        input_route_reset_clear();
        input_route_drop();
        return true;
    }
    if (s_ota_paused) {
        s_ota_paused = false;
        bot_view_rim_hold(false);
        moment_view_hold(false);
        music_view_hold(false);
        temp_face_hold(false);
        pages_resume(&s_nav);
    }
    return false;
}

static void settings_frame(double t)
{
    uint32_t gen = config_store_settings_gen();
    uint32_t visible = pages_visible();
    bool moved = visible != s_pages_visible;
    s_pages_visible = visible;
    if (gen == s_settings_gen) {
        if (!moved || !s_settings_gen) return;
        pages_settings(&s_nav, s_ks_lv, false);
        dots_refresh(&s_nav);
        return;
    }
    bool first = s_settings_gen == 0;
    s_settings_gen = gen;
    config_store_settings(s_ks_lv);
    pages_settings(&s_nav, s_ks_lv, first);
    dots_refresh(&s_nav);
    bot_set_sleep_after(&s_bot, s_ks_lv->sleepy_after_s);
    s_demo_hold_s = s_ks_lv->demo_hold_s;
    bot_view_set_options(s_ks_lv->source_label, s_ks_lv->working_ring);
    bot_set_ring(&s_bot, s_ks_lv->working_ring);
    bsp_knob_15_md50et_set_rotation(s_ks_lv->rotation);
    temp_face_set_list(s_ks_lv->wx_faces, s_ks_lv->n_wx_faces);
    pomo_view_set_colors(s_ks_lv->pomo_focus_rgb, s_ks_lv->pomo_break_rgb);
    np_view_set_dim_after(s_ks_lv->np_dim_after_s);
    if (s_demo_until > t + s_demo_hold_s) s_demo_until = t + s_demo_hold_s;
}

static void join_frame(void)
{
    join_in_t in = {
        .setup = s_setup,
        .online = ember_client_online(),
        .join_failures = ember_client_join_failures(),
        .unauthorized = ember_client_link() == EMBER_LINK_UNAUTHORIZED,
        .has_url = config_store_has_ember_url(),
        .has_device = config_store_has_device(),
        .update_knob = ember_client_view_compat() == EMBER_VIEW_UPDATE_KNOB,
        .update_ember = ember_client_view_compat() == EMBER_VIEW_UPDATE_EMBER,
    };
    join_label_t show = join_label_pick(&in);
    int code = show == JOIN_NOT_PAIRED ? claim_client_code() : -1;
    if (show == s_join_shown && code == s_join_code) return;
    s_join_shown = show;
    s_join_code = code;
    char detail[CFG_SSID_MAX + 1] = "";
    if (show == JOIN_CANT_JOIN) config_store_ssid(detail, sizeof detail);
    else if (code >= 0) snprintf(detail, sizeof detail, "%06d", code);
    join_view_show(show, detail);
}

static bool reset_frame(double t)
{
    int progress;
    rg_state_t st = input_route_reset_tick(t, &progress);
    if (overlays_reset_frame(st, progress)) s_drawn = false;
    return st != RG_IDLE;
}

static void render_freeze(lv_display_t *disp)
{
    static bool frozen;
    bool want = ota_client_render_frozen();
    if (want == frozen) return;
    frozen = want;
    lv_display_enable_invalidation(disp, !want);
    if (want) ESP_LOGW(TAG, "OTA test fault: screen frozen");
    else lv_obj_invalidate(lv_screen_active());
}

void page_bot_input(const page_input_t *in, double t)
{
    usage_in_t u = {.taps = in->touches, .pushes = in->pushes, .longs = in->longs, .detents = in->detents,
                    .hswipes = in->hswipes, .wakes = in->wakes};
    if (usage_view_input(&u, t)) return;
    if (in->hswipes) {
        bot_face_swipe(in->hswipes, t);
        s_drawn = false;
    }
    if (in->detents) {
        s_ring_deg += in->detents * DEGREES_PER_DETENT;
        double a = s_ring_deg * M_PI / 180;
        bot_look(&s_bot, sin(a) * 0.85, cos(a) * 0.85, t);
    }
    if (in->pushes + in->touches > 0 && !s_bot.acting) bot_face_push(t);
    for (int n = in->pushes + in->touches; n > 0; n--) bot_push(&s_bot, t);
    for (int n = in->longs; n > 0; n--) {
        s_demo_index = (s_demo_index + 1) % (int)(sizeof DEMO_MOODS / sizeof DEMO_MOODS[0]);
        bot_set_mood_user(&s_bot, DEMO_MOODS[s_demo_index], t);
        s_demo_until = t + s_demo_hold_s;
    }
}

static void bot_under_usage(bool under)
{
    if (under == s_usage_on) return;
    s_usage_on = under;
    if (under) {
        lv_obj_add_flag(s_bot_page, LV_OBJ_FLAG_HIDDEN);
        return;
    }
    lv_obj_remove_flag(s_bot_page, LV_OBJ_FLAG_HIDDEN);
    s_drawn = false;
    s_bot_shown = true;
}

static void bot_shift_root(void)
{
    int dx, dy;
    wx_shift_xy(&s_bot_shift, &WX_SHIFT_ORBIT, &dx, &dy);
    lv_obj_set_style_translate_x(s_bot_page, dx, 0);
    lv_obj_set_style_translate_y(s_bot_page, dy, 0);
    join_view_shift(dx, dy);
}

static void clip_wipe(lv_event_t *e)
{
    lv_display_t *d = lv_event_get_current_target(e);
    d->inv_p = page_fx_clip_areas(d->inv_areas, d->inv_area_joined, d->inv_p, LV_INV_BUF_SIZE);
}

typedef enum { REFRESH_AUTO, REFRESH_NOW, REFRESH_GLINT, REFRESH_RESUME } refresh_plan_t;
static refresh_plan_t s_refresh;
static bool s_refresh_pending;
static unsigned s_resume_ticks;

static void restore_refresh_period(lv_event_t *e)
{
    if (!s_refresh_pending) return;
    lv_timer_set_period(lv_display_get_refr_timer(lv_event_get_current_target(e)), LV_DEF_REFR_PERIOD);
    s_refresh_pending = false;
}

static void schedule_refresh(lv_display_t *disp, double t, refresh_plan_t plan)
{
    if (plan == REFRESH_AUTO) return;
    lv_timer_t *timer = lv_display_get_refr_timer(disp);
    int budget = plan == REFRESH_GLINT ? 9 : 0;
    if (plan == REFRESH_RESUME) budget = page_fx_resume_budget_ms(t);
    int delay = budget - (int)lround((now_s() - t) * 1000);
    if (delay <= 0 || s_refresh_pending) {
        lv_timer_ready(timer);
        return;
    }
    s_refresh_pending = true;
    lv_timer_set_period(timer, delay);
    lv_timer_reset(timer);
}

static void styled_frame(const page_frame_t *f, const ember_host_info_t *host)
{
    double t = f->t;
    bool offline = join_glyph_shown(f->offline, s_join_shown);
    char age[24] = "";
    if (offline && s_join_shown == JOIN_NONE) ember_client_age_text(age, sizeof age);
    bot_face_in_t in = {.t = t,
                        .pose = &f->pose,
                        .lid = s_lids_opening ? page_fx_lid(t) : 0,
                        .revealing = page_fx_wipe_start() || page_fx_finishing(t),
                        .iris_at = page_fx_iris_at(),
                        .gaze = s_bot.acting || s_bot.tracking || s_bot.gaze_hold > t,
                        .act_eyes = s_bot.acting ? s_bot.act_eyes : -1,
                        .turn = s_ring_deg * M_PI / 180,
                        .offline = offline,
                        .age = age,
                        .host = host,
                        .show_host = s_ks_lv->source_label,
                        .music = music_view_busy()};
    if (bot_face_frame(&in)) {
        s_refresh = REFRESH_NOW;
        atomic_fetch_add(&s_frames, 1);
        stats_note_frame_kind(1);
    }
    s_last_pose = f->pose;
    s_drawn = false;
}

void page_bot_frame(const page_frame_t *f)
{
    double t = f->t;
    int64_t bind = page_fx_wipe_start() ? timing_now() : 0;
    bot_under_usage(usage_view_frame(t));
    if (s_usage_on) return;
    if (wx_shift_tick(&s_bot_shift, &WX_SHIFT_ORBIT, page_fx_drift_dt(f->dt))) bot_shift_root();
    bot_pose_t shown = f->pose;
    const bot_pose_t *p = &shown;
    const gc_out_t *chase = &f->chase;
    ember_host_info_t host;
    ember_client_host(&host);
    if (ember_host_lead_new(&s_wait_host, &host)) bot_wait_restart(&s_bot, t, true);
    else if (s_bot_shown) bot_wait_restart(&s_bot, t, false);
    s_bot_shown = false;
    s_wait_host = host;
    if (bot_face_styled()) {
        styled_frame(f, &host);
        music_view_frame(t);
        moment_view_frame(t);
        return;
    }
    bool revealing = (bind && page_fx_wipe_start() != t) || page_fx_finishing(t);
    bool hold_label = revealing && p->mood == BOT_WORKING &&
                      s_last_pose.mood == BOT_WORKING && !chase->chasing;
    if (!hold_label) bot_view_set_host(&host);
    bot_view_set_offline(join_glyph_shown(f->offline, s_join_shown));
    char age[24] = "";
    if (join_glyph_shown(f->offline, s_join_shown) && s_join_shown == JOIN_NONE) ember_client_age_text(age, sizeof age);
    bot_view_set_age(age);
    bool caught_up = s_lids_opening && page_fx_lid(t) <= 0;
    bool still = revealing && !caught_up && p->face == s_last_pose.face && p->mood == s_last_pose.mood &&
                 p->eyes == s_last_pose.eyes && p->asleep == s_last_pose.asleep && p->lap == s_last_pose.lap &&
                 !p->hide && !s_last_pose.hide && !p->hop_dy && !s_last_pose.hop_dy && !chase->chasing;
    if (still) shown = s_last_pose;
    if (s_lids_opening) {
        double at = fabs(t - s_lids_at) < LIDS_OFF_S ? s_lids_at : t;
        bot_arrive_lids(&shown, &f->pose, page_fx_lid(t) > 0 ? page_fx_lid(at) : 0);
    }
    bool pose = !s_drawn || !bot_pose_same(p, &s_last_pose, bot_view_radius_px());
    if (pose && s_drawn && chase->chasing && p->face == s_last_pose.face && t - s_pose_drawn_at < 0.75 / chase_ctl_fps())
        pose = false;
    int open;
    uint16_t *frame = iris_fx_frame(&open);
    bot_view_direct(s_join_shown == JOIN_NONE ? frame : NULL, open, page_fx_painted, iris_fx_later);
    lv_area_t dots;
    bool bare = !page_fx_wipe_start() && page_fx_clear(&dots);
    bot_view_sweep(bare ? iris_fx_sweep : NULL, &dots);
    bot_view_chase(chase->chasing || moment_view_busy() || music_view_busy(), chase->chasing && chase->label_opa > 0);
    bool opening = !s_drawn && page_fx_wipe_start() == t;
    int64_t start = bind ? timing_now() : 0;
    if (bind) timing_add(opening ? SPAN_BOT_BIND : SPAN_MID_BIND, start - bind);
    if (opening) timing_add(SPAN_BOT_SETUP, start - (int64_t)(t * 1e6));
    if (pose) s_pose_drawn_at = t;
    if (pose) {
        int32_t y1 = 0, y2 = TS_H - 1;
        if (!page_fx_clip_rows(&y1, &y2)) y1 = 0, y2 = -1;
        if (!s_drawn && page_fx_wipe_start())
            s_drawn = bot_view_update_rows(p, t, y1, y2);
        else {
            bot_view_update(p, t);
            s_drawn = true;
        }
        s_last_pose = *p;
        atomic_fetch_add(&s_frames, 1);
        stats_note_frame_kind(1);
    }
    if (s_lids_opening && still && s_drawn && page_fx_wipe_start()) {
        bot_pose_t next = shown;
        s_lids_at = t + fmin(f->dt, 0.03);
        bot_arrive_lids(&next, &f->pose, page_fx_lid(s_lids_at));
        if (!bot_pose_same(&next, p, bot_view_radius_px())) bot_view_prepare(&next);
    }
    bot_view_set_hint(usage_view_hint());
    int64_t tick = bind ? timing_now() : 0;
    bool changed = bot_view_tick(t, page_fx_wipe_start() && !chase->chasing);
    if (bind) {
        timing_add(opening ? SPAN_BOT_POSE : SPAN_MID_POSE, tick - start);
        timing_add(opening ? SPAN_BOT_TICK : SPAN_MID_TICK, timing_now() - tick);
    }
    if (changed) stats_note_frame_kind(2);
    if (changed && p->mood == BOT_WORKING) s_refresh = pose ? REFRESH_NOW : REFRESH_GLINT;
    if (s_resume_ticks && (pose || changed)) {
        s_refresh = pose ? REFRESH_NOW : REFRESH_RESUME;
        s_resume_ticks = 0;
    }
    int64_t fx = bind && !opening ? timing_now() : 0;
    bot_view_label_fx(chase->label_opa, chase->shift_x, chase->shift_y);
    music_view_frame(t);
    moment_view_frame(t);
    if (fx) timing_add(SPAN_MID_FX, timing_now() - fx);
}

static __attribute__((noinline)) int page_tick(double t, double dt)
{
    bool opening = page_fx_wipe_start() == t;
    int64_t stage = page_fx_wipe_start() ? timing_now() : 0;
    if (stage && !opening) timing_add(SPAN_MID_START, stage - (int64_t)(t * 1e6));
    const page_desc_t *pg = pages_current(&s_nav);
    page_input_t in;
    long long held = input_route_take(&in);
    overlays_hold_tick(pg, held);
    if (held >= 0 || in.detents || in.pushes || in.longs || in.touches || in.wakes || in.hswipes) print_jump_ctl_input(t);
    usage_view_poll();

    bool offline = ember_client_offline();
    usage_view_set_offline(offline);
    wx_obs_t wx;
    bool have_wx = weather_client_get(&wx);
    if (temp_face_update(have_wx ? &wx : NULL, offline, dt)) s_refresh = REFRESH_NOW;
    if (!page_fx_wipe_start()) ember_client_shown(shown_page(pg->id, usage_view_open()), temp_face_resolved());

    if (stage) {
        int64_t now = timing_now();
        timing_add(opening ? SPAN_POLL : SPAN_MID_POLL, now - stage);
        stage = now;
    }
    ember_demo_status_t ds;
    ember_client_demo_status(&ds);
    bool calm = demo_calm(ds.playing, ds.view_on, ds.quiet, ember_client_quiet(), s_ks_lv->quiet_calm);
    bot_set_calm(&s_bot, calm, t);
    if (scene_gate(t, in.detents || in.pushes || in.touches || in.longs || in.wakes || in.hswipes)) in = (page_input_t){0};
    pages_dispatch(&s_nav, in, t);
    bool real = scene_real(ds.view_on);
    if (print_jump_ctl_frame(t, real && !offline)) pg = pages_current(&s_nav);
    if (stage) {
        int64_t now = timing_now();
        timing_add(opening ? SPAN_DISPATCH : SPAN_MID_INPUT, now - stage);
        stage = now;
    }
    bool bot_page = pg->frame == page_bot_frame && !usage_view_open();
    bot_mood_t em;
    bot_wait_scene(&s_bot, scene_on() ? scene_n() : 0, t);
    if (scene_on() && scene_act_kind() == DEMO_ACT_ASLEEP) bot_sleep(&s_bot, t);
    else if (scene_on() && scene_act_kind() == DEMO_ACT_SLEEPY) bot_set_mood(&s_bot, BOT_SLEEPY, t);
    else if (t >= s_demo_until && offline) bot_set_mood(&s_bot, BOT_IDLE, t);
    else if (t >= s_demo_until && ember_client_mood(&em)) bot_set_mood(&s_bot, em, t);
    if (scene_on()) scene_act(t, have_wx ? &wx : NULL, bot_page);
    else if (real) moments_tick(t, have_wx ? &wx : NULL, calm, bot_page);
    bot_read_moment(&s_bot, moment_view_busy(), t);
    moments_music_tick(t, calm, offline, bot_page, real);
    if (!scene_on() || scene_act_kind() == DEMO_ACT_NONE)
        moments_print_tick(t, calm, bot_page, real && !offline, scene_on());

    if (stage) {
        int64_t now = timing_now();
        timing_add(opening ? SPAN_MOMENTS : SPAN_MID_MOMENTS, now - stage);
        stage = now;
    }
    float gdeg;
    bool glint = (pg->flags & PAGE_GLINT) && !usage_view_open() && !bot_face_styled() && bot_view_glint_deg(t, &gdeg);
    chase_ctl_in_t ci = {.t = t, .glint = glint, .calm = calm, .scene = scene_on(), .scene_req = scene_chase_take(), .eyes = s_last_pose.eyes};
    page_frame_t f = {.t = t, .dt = dt, .offline = offline};
    f.chase = chase_ctl_frame(&s_bot, &ci);
    const gc_out_t *chase = &f.chase;

    if (bot_page && page_fx_wipe_start() == t)
        s_lids_at = 0, s_lids_opening = page_fx_lid(t) > 0 && !scene_on() && !chase->chasing && bot_arrive(&s_bot, t, t + IRIS_S);
    else if (s_bot.acting || chase->chasing || !(page_fx_wipe_start() || page_fx_finishing(t)))
        s_lids_opening = false;
    bot_rim_ready(&s_bot, bot_view_rim_feed(s_bot.mood, s_bot.asleep, bot_page && !bot_face_styled()) || bot_face_styled());
    f.pose = bot_pose(&s_bot, t);
    bot_view_rim_pose(&f.pose, t);
    f.pose.eye_dy -= music_view_eye_px(t) / bot_view_radius_px();
    f.pose.orbit = chase->chasing ? chase->orbit : 0;
    atomic_store(&s_cur_mood, f.pose.mood);
    if (stage) {
        int64_t now = timing_now();
        timing_add(opening ? SPAN_POSE_CALC : SPAN_MID_CALC, now - stage);
        stage = now;
    }
    pages_frame(&s_nav, &f);
    bot_face_tick(t, false);
    return glint ? bot_view_glint_delay_ms(t) : 16;
}

static bool idle_frame(lv_display_t *disp)
{
    static bool held;
    ember_demo_status_t ds;
    ember_client_demo_status(&ds);
    if (ota_face_requested()) dim_ctl_wake(DIM_WAKE_OTA_FACE);
    else if (ds.playing || ds.view_on || scene_on()) dim_ctl_wake(DIM_WAKE_DEMO);
    bool off = dim_ctl_off();
    if (off != held) {
        held = off;
        lv_display_enable_invalidation(disp, !off);
        if (!off) print_jump_ctl_input(now_s());
        if (!off) lv_obj_invalidate(lv_screen_active());
        ESP_LOGI(TAG, "screen %s", off ? "off: rendering paused" : "on: rendering resumed");
    }
    if (off) s_last_frame_t = 0;
    if (off) print_jump_ctl_hold(now_s());
    return off;
}

static void frame_cb(lv_timer_t *timer)
{
    dim_ctl_frame();
    panel_check_frame();
    bsp_knob_15_md50et_rotation_frame();
    screen_snap_reap();
    render_freeze(lv_timer_get_user_data(timer));
    if (ota_client_render_frozen()) return;
    ota_client_note_loop();
    stats_note_loop();
    if (idle_frame(lv_timer_get_user_data(timer))) return;
    double t = now_s();
    double dt = s_last_frame_t > 0 ? t - s_last_frame_t : 0;
    s_last_frame_t = t;
    join_frame();
    screen_snap_frame();
    if (!s_setup && ota_frame()) return;
    if (reset_frame(t) || s_setup) {
        print_jump_ctl_hold(now_s());
        input_route_drop();
        return;
    }

    settings_frame(t);
    app_mods_frame(&APP_MODS, t);
    scene_frame(t);
    int steps, swipes;
    input_route_take_steps(&steps, &swipes);
    if (steps || swipes) print_jump_ctl_input(t);
    if (scene_gate(t, steps || swipes)) steps = swipes = 0;
    if (s_ks_lv->swipe_pages) steps += swipes;
    int64_t nav = steps ? timing_now() : 0;
    if (steps) page_go(&s_nav, steps, t);
    int64_t fx = steps ? timing_now() : 0;
    page_fx_frame(t, temp_face_loading());
    if (steps && page_fx_wipe_start() == t) {
        timing_add(SPAN_PRE_NAV, nav - (int64_t)(t * 1e6));
        timing_add(SPAN_NAV, fx - nav);
        timing_add(SPAN_FX, timing_now() - fx);
    }
    s_refresh = REFRESH_AUTO;
    int period = page_tick(t, dt);
    if (page_fx_wipe_start()) {
        period = LV_DEF_REFR_PERIOD;
        if (pages_current(&s_nav)->frame == page_bot_frame && !usage_view_open())
            period = page_fx_bot_period_ms(period);
        s_refresh = REFRESH_NOW;
    }
    if (s_resume_ticks || page_fx_finishing(t)) {
        bool bot = pages_current(&s_nav)->frame == page_bot_frame && !usage_view_open() && !bot_face_styled();
        if (!bot || page_fx_wipe_start()) s_resume_ticks = 0;
        else if (page_fx_finishing(t)) {
            s_resume_ticks = s_last_pose.mood == BOT_WORKING ? 3 : 0;
            if (s_resume_ticks) period = 3;
        } else if (--s_resume_ticks) period = 5;
        if (bot) s_refresh = REFRESH_NOW;
    }
    stats_frame_prepared(t, page_fx_wipe_start() || page_fx_finishing(t), page_fx_resting() && temp_face_arriving());
    schedule_refresh(lv_timer_get_user_data(timer), t, s_refresh);
    lv_timer_set_period(timer, period);
}

static void setup_view_create(lv_obj_t *scr)
{
    lv_obj_t *ring = lv_obj_create(scr);
    lv_obj_remove_style_all(ring);
    lv_obj_set_size(ring, 300, 300);
    lv_obj_center(ring);
    lv_obj_set_style_radius(ring, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_border_width(ring, 4, 0);
    lv_obj_set_style_border_color(ring, lv_color_hex(0x3A3A3A), 0);
    lv_obj_remove_flag(ring, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);

    lv_obj_t *msg = lv_label_create(scr);
    lv_obj_set_style_text_font(msg, &lv_font_montserrat_24, 0);
    lv_obj_set_style_text_color(msg, lv_color_hex(0xBDBDBD), 0);
    lv_obj_set_style_text_align(msg, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_text(msg, "Connect to a Mac\nwith Ember");
    lv_obj_center(msg);

    char id[7], line[16];
    config_store_short_id(id);
    snprintf(line, sizeof line, "ID %s", id);
    lv_obj_t *idl = lv_label_create(scr);
    lv_obj_set_style_text_font(idl, &lv_font_montserrat_24, 0);
    lv_obj_set_style_text_color(idl, lv_color_hex(0x6E6E6E), 0);
    lv_label_set_text(idl, line);
    lv_obj_align(idl, LV_ALIGN_CENTER, 0, 185);
}

bool input_route_classify_touch(void) { return s_ks_lv->swipe_pages || (pages_current(&s_nav)->flags & PAGE_TOUCH_RAW); }

stats_sample_t stats_app_sample(void)
{
    chase_ctl_sample_t c = chase_ctl_sample();
    return (stats_sample_t){.frames = atomic_exchange(&s_frames, 0),
                            .mood = atomic_load(&s_cur_mood),
                            .page = s_nav.page,
                            .chase_phase = c.phase,
                            .chase_laps = c.laps,
                            .chase_fps = c.fps,
                            .chase_work_s = c.work_s,
                            .chase_wait_s = c.wait_s};
}

static void *json_malloc(size_t n) { return heap_caps_malloc_prefer(n, 2, MALLOC_CAP_SPIRAM, MALLOC_CAP_DEFAULT); }

void app_main(void)
{
    cJSON_InitHooks(&(cJSON_Hooks){.malloc_fn = json_malloc, .free_fn = free});
    ESP_LOGI(TAG, "cinder starting");
    http_conn_quiet_idf_logs();
    config_store_init();
    diag_boot();
    stats_refr_init();
    ota_client_boot();
    s_setup = !config_store_provisioned();
    s_ks_lv = heap_caps_calloc(1, sizeof *s_ks_lv, MALLOC_CAP_SPIRAM);
    assert(s_ks_lv);
    input_route_init();

    /* Wi-Fi starts before the display: its RX buffers need internal DMA RAM (docs/features.md, internal RAM budget). */
    if (!s_setup) {
        char url[CFG_URL_MAX + 1];
        config_store_ember_url(url, sizeof url);
        if (url[0]) {
            pomo_client_init();
            day_client_init();
            print_client_init();
            weather_client_init();
            np_client_init();
            usage_client_init();
        }
    }
    ember_client_start();

    ESP_LOGI(TAG, "before display: free internal %u B, largest DMA block %u B",
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA));
    config_store_settings(s_ks_lv);
    bsp_knob_15_md50et_set_qspi_fast(s_ks_lv->fast_link);
    bsp_knob_15_md50et_set_rotation(s_ks_lv->rotation);
    bsp_knob_15_md50et_handles_t handles = {0};
    ESP_ERROR_CHECK(bsp_knob_15_md50et_init(&handles));
    bsp_knob_15_md50et_register_knob_cb(input_route_knob_cb);
    bsp_knob_15_md50et_register_button_cb(input_route_button_cb);
    panel_check_init(handles.panel, handles.panel_io);

    bot_init(&s_bot, 0x454D4252ULL, now_s());
    stats_fps_start();

    ESP_ERROR_CHECK(bsp_knob_15_md50et_lock(-1));
    lv_obj_t *scr = lv_screen_active();
    lv_obj_set_style_bg_color(scr, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
    lv_obj_remove_flag(scr, LV_OBJ_FLAG_SCROLLABLE);
    if (s_setup) {
        setup_view_create(scr);
    } else {
        void *page_canvas = heap_caps_malloc(PAGE_CANVAS_BYTES, MALLOC_CAP_SPIRAM);
        assert(page_canvas);
        page_canvas_init(page_canvas, PAGE_CANVAS_BYTES);
        s_bot_page = lv_obj_create(scr);
        lv_obj_remove_style_all(s_bot_page);
        lv_obj_set_size(s_bot_page, lv_pct(100), lv_pct(100));
        lv_obj_remove_flag(s_bot_page, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
        bot_view_create(bot_face_create(s_bot_page));
        moment_view_create(s_bot_page);
        music_view_create(s_bot_page);
        pomo_view_create(scr);
        day_view_create(scr);
        temp_face_create(scr);
        np_view_create(scr);
        controls_view_create(scr);
        print_view_create(scr);
        room_page_init(scr);
        usage_view_create(scr);
        pages_show(&s_nav, 0);
        lv_obj_add_flag(scr, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_event_cb(scr, input_route_touch_cb, LV_EVENT_PRESSED, NULL);
        lv_obj_add_event_cb(scr, input_route_touch_cb, LV_EVENT_PRESSING, NULL);
        lv_obj_add_event_cb(scr, input_route_touch_cb, LV_EVENT_RELEASED, NULL);
        lv_obj_add_event_cb(scr, input_route_touch_cb, LV_EVENT_PRESS_LOST, NULL);
        page_fx_create();
    }
    overlays_create();
    join_view_create();
    if (!s_setup) bot_face_start(config_store_bot_style(), now_s());
    chase_ctl_init(esp_random());
    moments_init(&(moments_ctx_t){.bot = &s_bot, .ks = s_ks_lv, .room_air = ROOM_MOD_AIR});
    scene_init(&(scene_ctx_t){.bot = &s_bot, .nav = &s_nav});
    print_jump_ctl_init(&(print_jump_ctx_t){.nav = &s_nav, .nav_gen = &s_settings_gen});
    lv_timer_create(frame_cb, 16, handles.disp);
    if (!s_setup) two_core_init();
    if (!s_setup) iris_fx_init(handles.disp);
    lv_display_add_event_cb(handles.disp, clip_wipe, LV_EVENT_RENDER_START, NULL);
    lv_display_add_event_cb(handles.disp, restore_refresh_period, LV_EVENT_REFR_START, NULL);
    lv_display_add_event_cb(handles.disp, stats_refr_cb, LV_EVENT_REFR_START, NULL);
    lv_display_add_event_cb(handles.disp, stats_refr_cb, LV_EVENT_RENDER_START, NULL);
    lv_display_add_event_cb(handles.disp, stats_refr_cb, LV_EVENT_FLUSH_WAIT_START, NULL);
    lv_display_add_event_cb(handles.disp, stats_refr_cb, LV_EVENT_FLUSH_WAIT_FINISH, NULL);
    lv_display_add_event_cb(handles.disp, stats_refr_cb, LV_EVENT_FLUSH_START, NULL);
    lv_display_add_event_cb(handles.disp, stats_refr_cb, LV_EVENT_FLUSH_FINISH, NULL);
    lv_display_add_event_cb(handles.disp, stats_refr_cb, LV_EVENT_REFR_READY, NULL);
    bsp_knob_15_md50et_unlock();

    config_store_settings(s_ks_lv);
    uint8_t startup = s_ks_lv->startup;
    panel_check_brightness(startup);
    if (!s_setup) dim_ctl_enable(startup);
    if (!s_setup) chase_ctl_orbit_start();
    stats_task_start();
    link_task_start();
    provision_usb_start();
    ESP_LOGI(TAG, "%s ready; free internal %u KB (largest %u KB); main task stack headroom %u B",
             s_setup ? "setup face" : "bot face", (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024),
             (unsigned)(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA) / 1024),
             (unsigned)uxTaskGetStackHighWaterMark(NULL));
}
