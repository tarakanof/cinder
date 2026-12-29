#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "lvgl.h"
#include "sol_sample.h"

#define N BOT_SOL_SIZE
#define GAP 14

static uint16_t s_panel[N * N], s_inc[N * N];
static uint32_t s_tick;
static long s_flushed;
static bot_sol_t s_sol;
static lv_obj_t *s_face, *s_top, *s_sub;
static uint8_t *s_sheet;
static int s_cols, s_rows;

static uint32_t tick(void)
{
    return s_tick;
}

static void flush(lv_display_t *d, const lv_area_t *a, uint8_t *px)
{
    const uint16_t *p = (const uint16_t *)px;
    int w = lv_area_get_width(a);
    for (int y = a->y1; y <= a->y2; y++, p += w) memcpy(&s_panel[y * N + a->x1], p, (size_t)w * 2);
    s_flushed += (long)w * lv_area_get_height(a);
    lv_display_flush_ready(d);
}

static void face_event(lv_event_t *e)
{
    lv_area_t at;
    lv_obj_get_coords(lv_event_get_target_obj(e), &at);
    if (lv_event_get_code(e) == LV_EVENT_COVER_CHECK) {
        const lv_area_t *a = lv_event_get_cover_area(e);
        if (a->x1 >= at.x1 && a->y1 >= at.y1 && a->x2 <= at.x2 && a->y2 <= at.y2) lv_event_set_cover_res(e, LV_COVER_RES_COVER);
        return;
    }
    lv_layer_t *l = lv_event_get_layer(e);
    bot_sol_target_t dst = { (uint16_t *)l->draw_buf->data, (int)l->draw_buf->header.stride / 2, l->buf_area.x1 - at.x1,
                             l->buf_area.y1 - at.y1, lv_area_get_width(&l->buf_area), lv_area_get_height(&l->buf_area) };
    bot_sol_box_t clip = { l->_clip_area.x1 - at.x1, l->_clip_area.y1 - at.y1, lv_area_get_width(&l->_clip_area),
                           lv_area_get_height(&l->_clip_area) };
    bot_sol_draw(&s_sol, &dst, &clip);
}

static lv_obj_t *label(const lv_font_t *font)
{
    lv_obj_t *o = lv_label_create(lv_screen_active());
    lv_obj_set_style_text_font(o, font, 0);
    lv_obj_set_style_text_color(o, lv_color_hex(0x451B12), 0);
    lv_obj_set_style_text_opa(o, 0, 0);
    return o;
}

static void fade_label(lv_obj_t *o, float alpha)
{
    int opa = (int)lroundf(alpha * 255);
    if (lv_obj_get_style_text_opa(o, 0) != opa) lv_obj_set_style_text_opa(o, (lv_opa_t)opa, 0);
}

static void set_label(lv_obj_t *o, const char *text, const lv_font_t *font, int cy)
{
    if (strcmp(lv_label_get_text(o), text)) lv_label_set_text(o, text);
    if (lv_obj_get_style_text_font(o, 0) != font) lv_obj_set_style_text_font(o, font, 0);
    if (lv_obj_get_style_y(o, 0) != cy - N / 2) lv_obj_align(o, LV_ALIGN_CENTER, 0, cy - N / 2);
}

static bot_sol_dirty_t step(const bot_sol_input_t *in)
{
    static const char *NAME[] = { "Idle", "Sleep", "Working", "Waiting", "Error", "Done" };
    bot_sol_dirty_t d = bot_sol_step(&s_sol, in);
    for (int i = 0; i < d.n; i++) {
        lv_area_t a = { d.box[i].x, d.box[i].y, d.box[i].x + d.box[i].w - 1, d.box[i].y + d.box[i].h - 1 };
        lv_obj_invalidate_area(s_face, &a);
    }
    float alpha = bot_sol_label_alpha(&s_sol);
    if (in->pose == BOT_SOL_ALERT) {
        set_label(s_top, "Check the", &lv_font_montserrat_48, 265);
        set_label(s_sub, "printer", &lv_font_montserrat_48, 319);
    } else if (in->pose == BOT_SOL_STATUS) {
        set_label(s_top, NAME[in->mood], &lv_font_montserrat_48, 269);
        set_label(s_sub, "M4 \xE2\x80\xA2 cinder", &lv_font_montserrat_30, 325);
    }
    fade_label(s_top, alpha);
    fade_label(s_sub, alpha);
    lv_refr_now(NULL);
    return d;
}

static void check_labels(void)
{
    lv_obj_t *each[2] = { s_top, s_sub };
    lv_obj_update_layout(lv_screen_active());
    for (int i = 0; i < 2; i++) {
        lv_area_t a;
        lv_obj_get_coords(each[i], &a);
        const lv_font_t *f = lv_obj_get_style_text_font(each[i], 0);
        int base = a.y2 + 1 - f->base_line, half = fmax(N / 2 - a.x1, a.x2 + 1 - N / 2);
        int top = base - f->line_height * 3 / 4, bottom = base + f->line_height / 5;
        if (bot_sol_label_half_width(top) < half || bot_sol_label_half_width(bottom - 1) < half) {
            printf("FAIL \"%s\" needs %d px at rows %d-%d\n", lv_label_get_text(each[i]), half, top, bottom);
            exit(1);
        }
    }
}

static void sequence(double fps)
{
    static const struct {
        bot_mood_t mood;
        bot_sol_pose_t pose;
    } LEG[] = { { BOT_IDLE, BOT_SOL_FACE },      { BOT_WORKING, BOT_SOL_STATUS }, { BOT_WAITING, BOT_SOL_STATUS },
                { BOT_ERROR, BOT_SOL_STATUS },   { BOT_DONE, BOT_SOL_STATUS },   { BOT_WAITING, BOT_SOL_ALERT },
                { BOT_SLEEPY, BOT_SOL_FACE },    { BOT_IDLE, BOT_SOL_FACE } };
    bot_sol_init(&s_sol, NULL, 0);
    s_flushed = 0;
    int frames = (int)(fps * 8), quiet = 0;
    long quiet_px = 0;
    for (int n = 0; n < frames; n++) {
        int leg = (int)(n / fps);
        s_tick = (uint32_t)(n * 1000 / fps);
        bot_sol_input_t in = sol_scene(LEG[leg].mood, LEG[leg].pose, 11 + n / fps);
        in.push = bot_sol_push(fmod(n / fps, 3) - 0.6);
        in.level = leg == 0 || leg == 7 ? sol_sample(SAMPLE_SPEECH, in.t) : 0;
        long was = s_flushed;
        int top = lv_obj_get_style_y(s_top, 0), sub = lv_obj_get_style_y(s_sub, 0);
        bot_sol_dirty_t d = step(&in);
        if (in.pose == BOT_SOL_FACE && (lv_obj_get_style_y(s_top, 0) != top || lv_obj_get_style_y(s_sub, 0) != sub)) {
            printf("FAIL labels move while they fade out\n");
            exit(1);
        }
        if (d.n <= BOT_SOL_AREAS_CALM && d.box[0].w < N) quiet++, quiet_px += s_flushed - was;
        memcpy(s_inc, s_panel, sizeof s_inc);
        lv_obj_invalidate(lv_screen_active());
        lv_refr_now(NULL);
        s_flushed = was;
        for (int i = 0; i < N * N; i++) {
            if (s_inc[i] == s_panel[i]) continue;
            printf("FAIL LVGL at %g fps, frame %d: pixel %d,%d is %04x, full refresh %04x\n", fps, n, i % N, i / N, s_inc[i],
                   s_panel[i]);
            exit(1);
        }
        if (bot_sol_label_alpha(&s_sol) > 0 && LEG[leg].pose != BOT_SOL_FACE) check_labels();
    }
    printf("sol LVGL: %d frames at %g fps match full refreshes, calm frames flush %ld px on average\n", frames, fps,
           quiet_px / (quiet ? quiet : 1));
}

static void paste(int cell, float light)
{
    int ox = GAP + cell % s_cols * (N + GAP), oy = GAP + cell / s_cols * (N + GAP), w = s_cols * (N + GAP) + GAP;
    for (int y = 0; y < N; y++)
        for (int x = 0; x < N; x++) {
            float dx = x + 0.5f - N / 2, dy = y + 0.5f - N / 2;
            if (dx * dx + dy * dy > N / 2 * (N / 2)) continue;
            uint16_t p = s_panel[y * N + x];
            uint8_t *o = &s_sheet[3 * ((oy + y) * w + ox + x)];
            o[0] = (uint8_t)((p >> 11) * 255 / 31 * light);
            o[1] = (uint8_t)((p >> 5 & 63) * 255 / 63 * light);
            o[2] = (uint8_t)((p & 31) * 255 / 31 * light);
        }
}

static void sheet_open(int cols, int rows)
{
    s_cols = cols;
    s_rows = rows;
    size_t n = 3 * (size_t)(cols * (N + GAP) + GAP) * (size_t)(rows * (N + GAP) + GAP);
    s_sheet = malloc(n);
    if (!s_sheet) exit(1);
    memset(s_sheet, 0x30, n);
}

static void sheet_save(const char *dir, const char *name)
{
    char path[1024];
    snprintf(path, sizeof path, "%s/%s.ppm", dir, name);
    FILE *f = fopen(path, "wb");
    if (!f) {
        perror(path);
        exit(1);
    }
    int w = s_cols * (N + GAP) + GAP, h = s_rows * (N + GAP) + GAP;
    fprintf(f, "P6\n%d %d\n255\n", w, h);
    fwrite(s_sheet, 3, (size_t)w * h, f);
    fclose(f);
    free(s_sheet);
}

static void run_to(bot_mood_t mood, bot_sol_pose_t pose, sample_t sound, double t, double push_at)
{
    bot_sol_init(&s_sol, NULL, 0);
    for (int n = 60; n >= 0; n--) {
        double at = t - n / 60.0;
        s_tick += 16;
        bot_sol_input_t in = sol_scene(mood, pose, at);
        in.level = sol_sample(sound, at);
        in.push = bot_sol_push(at - push_at);
        step(&in);
    }
}

static void sheets(const char *dir)
{
    static const bot_mood_t MOODS[] = { BOT_IDLE, BOT_WORKING, BOT_WAITING, BOT_DONE, BOT_ERROR, BOT_SLEEPY };
    for (int dim = 0; dim < 2; dim++) {
        sheet_open(4, 2);
        for (int i = 0; i < 8; i++) {
            if (i < 6) run_to(MOODS[i], i && i < 5 ? BOT_SOL_STATUS : BOT_SOL_FACE, SAMPLE_SILENCE, 9.6, 1e9);
            else if (i == 6) run_to(BOT_WAITING, BOT_SOL_ALERT, SAMPLE_SILENCE, 9.6, 1e9);
            else run_to(BOT_IDLE, BOT_SOL_FACE, SAMPLE_SPEECH, 10.25, 1e9);
            paste(i, dim ? 0.25f : 1);
        }
        sheet_save(dir, dim ? "moods-dimmed" : "moods");
    }
    sheet_open(4, 2);
    for (int i = 0; i < 4; i++) {
        run_to(BOT_IDLE, BOT_SOL_FACE, SAMPLE_SPEECH, 9.8 + i * 0.15, 1e9);
        paste(i, 1);
    }
    run_to(BOT_IDLE, BOT_SOL_FACE, SAMPLE_PEAKS, 10.05, 1e9);
    paste(4, 1);
    run_to(BOT_IDLE, BOT_SOL_FACE, SAMPLE_PEAKS, 10.4, 1e9);
    paste(5, 1);
    run_to(BOT_IDLE, BOT_SOL_FACE, SAMPLE_SILENCE, 9.6, 9.25);
    paste(6, 1);
    run_to(BOT_WAITING, BOT_SOL_FACE, SAMPLE_SILENCE, 9.6, 1e9);
    paste(7, 1);
    sheet_save(dir, "motion");
}

int main(int argc, char **argv)
{
    static uint8_t buf[2][N * 60 * 2] __attribute__((aligned(64)));
    lv_init();
    lv_tick_set_cb(tick);
    lv_display_t *d = lv_display_create(N, N);
    lv_display_set_color_format(d, LV_COLOR_FORMAT_RGB565);
    lv_display_set_flush_cb(d, flush);
    lv_display_set_buffers(d, buf[0], buf[1], sizeof buf[0], LV_DISPLAY_RENDER_MODE_PARTIAL);
    s_face = lv_obj_create(lv_screen_active());
    lv_obj_remove_style_all(s_face);
    lv_obj_set_size(s_face, N, N);
    lv_obj_add_event_cb(s_face, face_event, LV_EVENT_COVER_CHECK, NULL);
    lv_obj_add_event_cb(s_face, face_event, LV_EVENT_DRAW_MAIN, NULL);
    s_top = label(&lv_font_montserrat_48);
    s_sub = label(&lv_font_montserrat_30);
    if (argc > 2) sheets(argv[2]);
    else sequence(argc > 1 ? atof(argv[1]) : 60);
    lv_deinit();
    return 0;
}
