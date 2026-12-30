#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ember_client.h"
#include "config_store.h"
#include "bot_style.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "music_moment.h"
#include "nowplaying_client.h"
#include "np_cover.h"
#include "pomo_client.h"
#include "rom/tjpgd.h"
#include "wx_moment.h"

static int failures;
#define CHECK(cond, ...) do { if (!(cond)) { failures++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

typedef enum { ANS_GOOD, ANS_OVER, ANS_UNDECODABLE, ANS_500 } answer_t;

static int64_t s_us = 1000000;
static answer_t s_cover = ANS_GOOD, s_artist = ANS_GOOD;
static int s_cover_gets, s_artist_gets, s_jpg_allocs, s_jpg_live;
static bool s_jpg_fail;
static long s_room = -1;
static char s_bad_art[NP_ARTV_MAX + 1];
static UINT s_px;
static JRESULT s_jd;

int64_t esp_timer_get_time(void) { return s_us; }
void timing_add(int span, int64_t us) { (void)span; (void)us; }
int host_heap_fail(size_t n)
{
    if (s_room >= 0 && (long)n > s_room) return 1;
    if (s_room >= 0) s_room -= (long)n;
    if (n != NP_JPEG_MAX) return 0;
    s_jpg_allocs++;
    if (!s_jpg_fail) s_jpg_live++;
    return s_jpg_fail;
}

void host_heap_freed(void *p)
{
    if (p) s_jpg_live--;
}
void esp_log_host(esp_log_level_t level, const char *tag, const char *fmt, ...) { (void)level, (void)tag, (void)fmt; }
uint32_t esp_random(void) { return 4; }
void ember_client_wake(void) {}
ember_link_t ember_client_link(void) { return (ember_link_t)0; }
bool config_store_has_device(void) { return true; }
double pomo_client_now(void) { return s_us / 1e6; }
bool pomo_client_srv_offset(double *offset) { (void)offset; return false; }

int http_conn_req_opts(http_conn_t *c, const char *url, const http_req_opts_t *o, char *buf, int cap)
{
    (void)c, (void)buf;
    bool cover = strstr(url, "kind=cover") != NULL;
    const char *sz = strstr(url, "size=");
    s_px = sz ? (UINT)atoi(sz + 5) : 0;
    s_jd = JDR_OK;
    answer_t a = ANS_GOOD;
    if (cover) {
        s_cover_gets++;
        a = s_cover;
    } else {
        s_artist_gets++;
        a = s_bad_art[0] && strstr(url, s_bad_art) ? ANS_500 : s_artist;
    }
    if (a == ANS_500) return 500;
    if (o->on_header) o->on_header("Cache-Control", "public, max-age=86400, immutable", o->hdr_ctx);
    *o->body_len = a == ANS_OVER ? cap + 1000 : 2000;
    if (a == ANS_UNDECODABLE) s_jd = JDR_FMT1;
    return 200;
}

JRESULT jd_prepare(JDEC *jd, UINT (*in)(JDEC *, BYTE *, UINT), void *work, UINT n, void *dev)
{
    (void)in, (void)work, (void)n;
    jd->width = jd->height = s_px;
    jd->device = dev;
    return s_jd;
}

JRESULT jd_decomp(JDEC *jd, UINT (*out)(JDEC *, void *, JRECT *), BYTE scale)
{
    (void)jd, (void)out, (void)scale;
    return JDR_OK;
}

static np_info_t block(const char *cover_version)
{
    np_info_t np = {.state = NP_PLAYING, .volume = -1, .duration_ms = 200000, .artist_art = true};
    strcpy(np.title, cover_version);
    strcpy(np.art_version, "a1b2c3d4e5f6");
    strcpy(np.cover_version, cover_version);
    return np;
}

static http_conn_t s_conn;

static void service_at(int64_t ms)
{
    s_us += ms * 1000;
    np_client_service(&s_conn, "http://ember");
    CHECK(s_jpg_live == 0, "every JPEG buffer freed after the pass (%d live)", s_jpg_live);
}

static bool take(np_art_set_t *set)
{
    memset(set, 0, sizeof *set);
    return np_client_take_art(set);
}

static void test_give_up(void)
{
    np_art_set_t set;
    np_info_t a = block("bad0-r1");
    np_client_feed(&a, false);
    np_client_set_visible(true);
    s_cover = ANS_OVER;
    service_at(0);
    CHECK(s_cover_gets == 1 && !take(&set), "first over-cap cover: nothing published");
    service_at(1000);
    CHECK(s_cover_gets == 1, "backoff holds the retry");
    service_at(5000);
    CHECK(s_cover_gets == 2 && !take(&set), "second try after 5 s");
    s_cover = ANS_UNDECODABLE;
    service_at(10000);
    CHECK(s_cover_gets == 3, "third try after 10 s more: %d", s_cover_gets);
    CHECK(take(&set) && set.no_cover && set.is_cover && !set.cover && set.avatar && strcmp(set.version, "bad0-r1") == 0,
          "third bad answer: a no_cover set with the avatar");
    np_art_set_free(&set);
    service_at(1000);
    CHECK(s_cover_gets == 3 && !take(&set), "given up and shown: nothing more");

    np_info_t none = {.state = NP_NONE, .volume = -1};
    np_client_feed(&none, false);
    service_at(1000);
    if (take(&set)) np_art_set_free(&set);
    np_client_feed(&a, false);
    np_client_forget_art();
    int artist = s_artist_gets;
    service_at(10);
    CHECK(s_cover_gets == 3 && s_artist_gets == artist + 1, "back from idle: no cover download (%d)", s_cover_gets);
    CHECK(take(&set) && set.no_cover && !set.cover && set.avatar, "and the no_cover set at once, with no wait");
    np_art_set_free(&set);
    service_at(120000);
    CHECK(s_cover_gets == 3 && !np_client_pending(), "given up: no more downloads");

    s_cover = ANS_GOOD;
    np_info_t b = block("good-r1");
    np_client_feed(&b, false);
    service_at(10);
    CHECK(take(&set) && set.cover && !set.no_cover, "a new cover_version fetches again");
    np_art_set_free(&set);
}

static void test_success_resets(void)
{
    np_art_set_t set;
    np_info_t c = block("flaky-r1");
    np_client_feed(&c, false);
    s_cover = ANS_OVER;
    service_at(10);
    service_at(5000);
    int gets = s_cover_gets;
    s_cover = ANS_GOOD;
    service_at(10000);
    CHECK(s_cover_gets == gets + 1 && take(&set) && set.cover && !set.no_cover, "two bad, then a good answer: shown");
    np_art_set_free(&set);
    np_client_forget_art();
    s_cover = ANS_OVER;
    service_at(10);
    service_at(5000);
    CHECK(!take(&set), "a success of the version clears its count: two more bad answers do not give up");
    service_at(10000);
    CHECK(take(&set) && set.no_cover, "the third does");
    np_art_set_free(&set);

    np_info_t d = block("busy-r1");
    np_client_feed(&d, false);
    s_cover = ANS_500;
    for (int i = 0; i < 8; i++) {
        service_at(60000);
        CHECK(!take(&set), "server errors never give up (%d)", i);
    }
    s_cover = ANS_GOOD;
    service_at(60000);
    CHECK(take(&set) && set.cover, "and the cover comes when the server does");
    np_art_set_free(&set);
}

static void give_up(const np_info_t *np)
{
    np_art_set_t set;
    np_client_feed(np, false);
    s_cover = ANS_OVER;
    service_at(60000);
    service_at(5000);
    service_at(10000);
    CHECK(take(&set) && set.no_cover, "given up on %s", np->cover_version);
    np_art_set_free(&set);
}

static void back_from_idle(const np_info_t *np)
{
    np_art_set_t set;
    np_info_t none = {.state = NP_NONE, .volume = -1};
    np_client_feed(&none, false);
    service_at(1000);
    if (take(&set)) np_art_set_free(&set);
    np_client_feed(np, false);
    np_client_forget_art();
}

static void test_avatar_retry(void)
{
    np_art_set_t set;
    np_info_t a = block("bad1-r1");
    give_up(&a);
    back_from_idle(&a);
    s_artist = ANS_500;
    int artist = s_artist_gets, cover = s_cover_gets, allocs = s_jpg_allocs;
    service_at(10);
    CHECK(s_artist_gets == artist + 1 && s_jpg_allocs == allocs + 1, "given up: the avatar fetch uses the JPEG buffer");
    CHECK(take(&set) && set.no_cover && !set.avatar && !set.cover, "the avatar fails: no_cover at once, without it");
    np_art_set_free(&set);
    service_at(1000);
    CHECK(s_artist_gets == artist + 1 && !take(&set), "the avatar retry backs off");

    back_from_idle(&a);
    service_at(10);
    CHECK(s_artist_gets == artist + 1 && s_cover_gets == cover, "back from idle in the backoff: no download");
    CHECK(take(&set) && set.no_cover && !set.avatar, "and no_cover at once");
    np_art_set_free(&set);
    service_at(10);
    CHECK(s_artist_gets == artist + 1 && !take(&set), "then the backoff holds");
    np_client_set_visible(false);
    np_client_set_visible(true);
    service_at(10);
    CHECK(s_artist_gets == artist + 1 && take(&set) && set.no_cover, "a hidden page too: no_cover at once, no download");
    np_art_set_free(&set);

    service_at(4000);
    CHECK(s_artist_gets == artist + 2 && !take(&set), "after 5 s the avatar fails again: the no_cover on screen stays");
    service_at(5000);
    CHECK(s_artist_gets == artist + 2, "the backoff grows to 10 s");
    s_artist = ANS_GOOD;
    service_at(5000);
    CHECK(s_artist_gets == artist + 3 && take(&set) && set.no_cover && set.avatar && !set.cover, "the avatar comes: no_cover with it");
    np_art_set_free(&set);
    service_at(120000);
    CHECK(s_cover_gets == cover && s_artist_gets == artist + 3 && !np_client_pending(), "then nothing more");

    back_from_idle(&a);
    s_jpg_fail = true;
    service_at(10);
    CHECK(take(&set) && set.no_cover && !set.avatar, "given up, no JPEG buffer: no_cover without the avatar");
    np_art_set_free(&set);
    allocs = s_jpg_allocs;
    service_at(5000);
    CHECK(s_jpg_allocs == allocs + 1 && !take(&set), "no buffer again after 5 s");
    service_at(5000);
    CHECK(s_jpg_allocs == allocs + 1, "then a 10 s backoff");
    s_jpg_fail = false;
    service_at(5000);
    CHECK(take(&set) && set.no_cover && set.avatar, "the avatar on the retry");
    np_art_set_free(&set);
    back_from_idle(&a);
    service_at(10);
    CHECK(take(&set) && set.no_cover && set.avatar, "back from idle: no_cover at once");
    np_art_set_free(&set);
}

static void test_skip_back_while_held(void)
{
    np_art_set_t set;
    np_info_t v = block("bad3-r1");
    give_up(&v);
    back_from_idle(&v);
    s_artist = ANS_500;
    service_at(10);
    CHECK(take(&set) && set.no_cover && !set.avatar, "V given up, the avatar fails: no_cover");
    np_art_set_free(&set);
    s_artist = ANS_GOOD;
    s_cover = ANS_GOOD;
    np_info_t w = block("good3-r1");
    np_client_feed(&w, false);
    service_at(10);
    CHECK(take(&set) && set.cover, "skip to W: its cover");
    np_art_set_free(&set);
    int gets = s_cover_gets + s_artist_gets;
    np_client_feed(&v, false);
    service_at(10);
    CHECK(s_cover_gets + s_artist_gets == gets && take(&set) && set.no_cover && !set.cover, "back to V in its backoff: no_cover at once");
    np_art_set_free(&set);
    np_client_feed(&w, false);
    service_at(10);
    CHECK(take(&set) && set.cover && !set.no_cover, "and to W again: its cover, not V's grey disc");
    np_art_set_free(&set);
    np_client_feed(&v, false);
    service_at(10);
    CHECK(take(&set) && set.no_cover, "and V again: no_cover");
    np_art_set_free(&set);
    service_at(5000);
    CHECK(take(&set) && set.no_cover && set.avatar, "and the avatar after the backoff");
    np_art_set_free(&set);
}

static void test_handover_table(void)
{
    static const struct {
        const char *steps, *want, *gets;
    } T[] = {
        {"VW", "gc", "02"},       {"VWV", "gcg", "020"},     {"VWVW", "gcgc", "0202"}, {"VI", "gg", "00"},
        {"VIW", "ggc", "002"},    {"VWIV", "gccg", "0220"},  {"VH", "gg", "00"},       {"VHW", "ggc", "002"},
        {"HV", "cg", "20"},       {"I", "c", "2"},           {"IV", "cg", "20"},       {"VT", "gn", "01"},
        {"VTW", "gnc", "012"},    {"VWT", "gcn", "020"},     {"VWTV", "gcng", "0201"}, {"VITW", "ggnc", "0012"},
        {"WV", "ng", "00"},       {"Vi", "gg", "00"},        {"ViW", "ggc", "002"},    {"VWiV", "gccg", "0220"},
        {"i", "c", "2"},          {"iV", "cg", "20"},        {"ViTW", "ggnc", "0012"},
    };
    np_info_t none = {.state = NP_NONE, .volume = -1};
    np_art_set_t set;
    for (size_t r = 0; r < sizeof T / sizeof T[0]; r++) {
        char name[NP_COVERV_MAX + 1];
        snprintf(name, sizeof name, "tv%zu-r1", r);
        np_info_t v = block(name);
        snprintf(v.art_version, sizeof v.art_version, "dead%08zx", r);
        snprintf(name, sizeof name, "tw%zu-r1", r);
        np_info_t w = block(name);
        s_bad_art[0] = 0;
        s_artist = ANS_GOOD;
        give_up(&v);
        strcpy(s_bad_art, v.art_version);
        back_from_idle(&v);
        service_at(10);
        CHECK(take(&set) && set.no_cover && !set.avatar, "row %zu: V given up, its avatar failing", r);
        np_art_set_free(&set);
        s_cover = ANS_GOOD;
        np_client_feed(&w, false);
        service_at(10);
        CHECK(take(&set) && set.cover, "row %zu: W on screen", r);
        np_art_set_free(&set);
        const np_info_t *cur = &w;
        for (int k = 0; T[r].steps[k]; k++) {
            char st = T[r].steps[k];
            int gets = s_cover_gets + s_artist_gets;
            if (st == 'V' || st == 'W') {
                cur = st == 'V' ? &v : &w;
                np_client_feed(cur, false);
                service_at(10);
            } else if (st == 'I') {
                back_from_idle(cur);
                service_at(10);
            } else if (st == 'i') {
                np_client_feed(&none, false);
                service_at(1000);
                if (take(&set)) np_art_set_free(&set);
                np_client_feed(cur, false);
                service_at(10);
            } else if (st == 'H') {
                np_client_set_visible(false);
                np_client_set_visible(true);
                service_at(10);
            } else {
                service_at(5000);
            }
            bool got = take(&set);
            char saw = !got ? 'n' : set.cover && !set.no_cover ? 'c' : set.no_cover && !set.cover ? 'g' : '?';
            if (got) np_art_set_free(&set);
            CHECK(saw == T[r].want[k], "row %zu (%s) step %d '%c': want %c, saw %c", r, T[r].steps, k, st, T[r].want[k], saw);
            gets = s_cover_gets + s_artist_gets - gets;
            CHECK(gets == T[r].gets[k] - '0', "row %zu (%s) step %d '%c': want %c downloads, saw %d", r, T[r].steps, k, st,
                  T[r].gets[k], gets);
        }
    }
    s_bad_art[0] = 0;
}

static void test_forget_dropped(void)
{
    np_art_set_t set;
    s_cover = s_artist = ANS_GOOD;
    np_info_t v = block("fdv-r1"), x = block("fdx-r1");
    np_client_feed(&v, false);
    service_at(10);
    CHECK(take(&set) && set.cover, "V's cover handed over");
    np_art_set_free(&set);
    int gets = s_cover_gets + s_artist_gets;
    np_client_forget_dropped(v.cover_version);
    service_at(10);
    CHECK(s_cover_gets + s_artist_gets == gets + 2 && take(&set) && set.cover, "V's finished set was dropped: fetched again");
    np_art_set_free(&set);

    np_client_forget_dropped(v.cover_version);
    gets = s_cover_gets + s_artist_gets;
    service_at(10);
    np_client_forget_dropped(v.cover_version);
    CHECK(take(&set) && set.cover, "a set published before the forget is kept");
    np_art_set_free(&set);
    service_at(10);
    CHECK(s_cover_gets + s_artist_gets == gets + 2 && !take(&set) && !np_client_pending(), "and the record with it: no third pass");

    np_client_feed(&x, false);
    service_at(10);
    CHECK(take(&set) && set.cover, "X handed over");
    np_art_set_free(&set);
    gets = s_cover_gets + s_artist_gets;
    np_client_forget_dropped(v.cover_version);
    service_at(10);
    CHECK(s_cover_gets + s_artist_gets == gets && !take(&set) && !np_client_pending(), "the record moved on to X: V's forget is ignored");

    np_info_t h = block("fdh-r1");
    snprintf(h.art_version, sizeof h.art_version, "deadfd00");
    give_up(&h);
    strcpy(s_bad_art, h.art_version);
    back_from_idle(&h);
    service_at(10);
    CHECK(take(&set) && set.no_cover && !set.avatar, "H held");
    np_art_set_free(&set);
    gets = s_cover_gets + s_artist_gets;
    np_client_forget_dropped(h.cover_version);
    service_at(10);
    CHECK(s_cover_gets + s_artist_gets == gets && take(&set) && set.no_cover && !set.avatar, "H's held set dropped: handed over again, no download");
    np_art_set_free(&set);
    service_at(10);
    CHECK(!take(&set) && !np_client_pending(), "then the backoff holds");
    s_bad_art[0] = 0;
}

static void test_no_buffer_when_nothing_to_fetch(void)
{
    np_art_set_t set;
    np_info_t a = block("bad2-r1");
    a.artist_art = false;
    give_up(&a);
    back_from_idle(&a);
    int allocs = s_jpg_allocs, gets = s_cover_gets + s_artist_gets;
    service_at(10);
    CHECK(take(&set) && set.no_cover && !set.avatar, "given up, no artist picture: no_cover");
    CHECK(s_jpg_allocs == allocs && s_cover_gets + s_artist_gets == gets, "and no JPEG buffer (%d allocs)", s_jpg_allocs - allocs);
    np_art_set_free(&set);
}

static void test_demo_block(void)
{
    np_snapshot_t sn;
    uint32_t gen = 0;
    np_info_t real = block("real-r1"), demo = block("demo-r1");
    np_client_feed(&real, false);
    CHECK(np_client_get(&sn, &gen) && sn.have && !sn.demo, "a real block has no demo bit");
    np_client_feed(&demo, true);
    CHECK(np_client_get(&sn, &gen) && sn.have && sn.demo && strcmp(sn.info.title, "demo-r1") == 0,
          "a demo block and its demo bit come in one snapshot");
    np_client_feed(&demo, false);
    CHECK(np_client_get(&sn, &gen) && sn.have && !sn.demo, "the same block from the real view: a new gen without the bit");
    np_client_feed(&demo, true);
    CHECK(np_client_get(&sn, &gen) && sn.demo, "the bit back on: a new gen");
    np_client_drop_demo();
    CHECK(np_client_get(&sn, &gen) && !sn.have && !sn.demo && !sn.info.title[0], "dropping a demo block clears it");
    np_client_drop_demo();
    CHECK(!np_client_get(&sn, &gen), "dropping twice: no new gen");
    np_client_feed(&real, false);
    CHECK(np_client_get(&sn, &gen), "real block again");
    np_client_drop_demo();
    CHECK(!np_client_get(&sn, &gen), "dropping leaves a real block alone");
    np_client_feed(NULL, true);
    CHECK(np_client_get(&sn, &gen) && !sn.have && sn.demo, "a demo view without np: no block, the bit set");
    np_client_drop_demo();
    CHECK(np_client_get(&sn, &gen) && !sn.have && !sn.demo, "and dropping it clears the bit");
}

typedef struct {
    mm_trigger_t tr;
    np_snapshot_t sn;
    uint32_t gen;
    double t;
    int fired;
} mm_rig_t;

static void rig_init(mm_rig_t *r)
{
    memset(r, 0, sizeof *r);
    mm_init(&r->tr);
    r->t = 1000;
    np_client_get(&r->sn, &r->gen);
}

static void rig_frame(mm_rig_t *r, bool view_on, bool gated)
{
    np_client_get(&r->sn, &r->gen);
    bool on = gated ? mm_block_on(!view_on, r->sn.demo) : !view_on;
    uint32_t key = mm_track_key(r->sn.info.title, r->sn.info.artist, r->sn.info.album, r->sn.info.source);
    mm_in_t in = {.t = r->t, .have = r->sn.have && on, .playing = r->sn.have && r->sn.info.state == NP_PLAYING, .track = key,
                  .bot_mood = 0, .rest = true, .shown = true, .blocked = !on, .other_at = -INFINITY};
    if (mm_tick(&r->tr, &in)) {
        r->fired++;
        mm_shown(&r->tr, r->t);
    }
    r->t += 0.5;
}

static void rig_run(mm_rig_t *r, bool view_on, bool gated, double s)
{
    for (double end = r->t + s; r->t < end;) rig_frame(r, view_on, gated);
}

static int rig_stale_frame(bool gated)
{
    mm_rig_t r;
    np_info_t real = block("rig-real"), demo = block("rig-demo");
    np_client_feed(&real, false);
    rig_init(&r);
    rig_run(&r, false, gated, 30);
    np_client_feed(&demo, true);
    rig_frame(&r, false, gated);
    rig_run(&r, true, gated, 10);
    np_client_feed(&real, false);
    rig_frame(&r, true, gated);
    rig_run(&r, false, gated, 30);
    np_info_t none = {.state = NP_NONE, .volume = -1};
    np_client_feed(&none, false);
    return r.fired;
}

static int rig_early_return(bool fixed, bool *cleared)
{
    mm_rig_t r;
    np_info_t real = block("rig-real"), demo = block("rig-demo");
    np_client_feed(&real, false);
    rig_init(&r);
    rig_run(&r, false, fixed, 30);
    np_client_feed(&demo, true);
    rig_run(&r, true, fixed, 10);
    if (fixed) np_client_drop_demo();
    np_client_get(&r.sn, &r.gen);
    *cleared = !r.sn.have && !r.sn.demo && !r.sn.info.title[0];
    rig_run(&r, false, fixed, 30);
    np_client_feed(&real, false);
    rig_run(&r, false, fixed, 30);
    np_info_t none = {.state = NP_NONE, .volume = -1};
    np_client_feed(&none, false);
    return r.fired;
}

static void test_demo_music_moment(void)
{
    CHECK(rig_stale_frame(false) > 0, "control, no gate: a frame with a stale view_on=false and the demo block fires");
    CHECK(rig_stale_frame(true) == 0, "the gate: a frame that read view_on=false before the demo snapshot does not fire");
    bool cleared;
    CHECK(rig_early_return(false, &cleared) > 0 && !cleared, "control, the old early return: the demo block stays and the real view fires");
    int fired = rig_early_return(true, &cleared);
    CHECK(cleared, "the early return drops the demo block: no block and no bit, nothing left for a face");
    CHECK(fired == 0, "and the real view after it is a baseline, no fire (%d)", fired);

    mm_rig_t r;
    np_info_t real = block("rig-keep"), next = block("rig-next");
    np_client_feed(&real, false);
    rig_init(&r);
    rig_run(&r, false, true, 30);
    np_client_drop_demo();
    CHECK(!np_client_get(&r.sn, &r.gen), "the drop keeps a real block: no new gen");
    rig_run(&r, false, true, 30);
    CHECK(r.fired == 0 && r.sn.have && strcmp(r.sn.info.title, "rig-keep") == 0, "the real block is still there, no fire");
    np_client_feed(&next, false);
    rig_run(&r, false, true, 30);
    CHECK(r.fired == 1, "and a real next track still fires (%d)", r.fired);
    np_info_t none = {.state = NP_NONE, .volume = -1};
    np_client_feed(&none, false);
}

/* PSRAM in bytes. The reading is Classic on the bot page with the Soft iris, before the faces (docs/features.md, Memory beside other pages). */
enum {
    PSRAM_READ = 1273 * 1024,
    PSRAM_STATIC_SINCE = 203020 - 198524,
    PSRAM_HEAP_SINCE = (16 - 8) * 1024 + (4096 - 2560),
    PSRAM_FREE = PSRAM_READ - PSRAM_STATIC_SINCE - PSRAM_HEAP_SINCE
};

static void test_cover_change_memory(void)
{
    static const struct { const char *face; long held; bool fits; } FACES[] = {
        {"Classic", 0, true}, {"Sol or Comet at the limit", BOT_STYLE_HEAP_MAX, true}, {"a face with a 454 KB cache", 461756, false}};
    const long shown = NP_COVER_PX * NP_COVER_PX * 2L + 2 * 3L * NP_AVATAR_PX * NP_AVATAR_PX, moments = WXM_ARENA + 5120;
    s_cover = ANS_GOOD;
    for (int i = 0; i < 3; i++) {
        np_art_set_t old, set;
        np_info_t a = block(i ? i > 1 ? "mem2-r1" : "mem1-r1" : "mem0-r1"), b = block(i ? i > 1 ? "mem2-r2" : "mem1-r2" : "mem0-r2");
        np_client_feed(&a, false);
        service_at(60000);
        CHECK(take(&old) && old.cover, "%s: the first cover", FACES[i].face);
        np_client_feed(&b, false);
        for (int n = 0; n < (FACES[i].fits ? 1 : 6); n++) {
            s_room = PSRAM_FREE - FACES[i].held - shown - moments;
            service_at(60000);
            bool got = take(&set);
            CHECK(got == FACES[i].fits && (!got || (set.cover && set.avatar)), "%s: try %d of the next cover, %ld B left", FACES[i].face, n, s_room);
            if (n == 0) printf("cover change beside %s: %s, %ld B left\n", FACES[i].face, got ? "ok" : "no memory", s_room);
            np_art_set_free(&set);
        }
        s_room = -1;
        np_art_set_free(&old);
    }
}

int main(void)
{
    np_client_init();
    test_give_up();
    test_success_resets();
    test_avatar_retry();
    test_skip_back_while_held();
    test_handover_table();
    test_forget_dropped();
    test_no_buffer_when_nothing_to_fetch();
    test_demo_block();
    test_demo_music_moment();
    test_cover_change_memory();
    if (failures) {
        printf("np_client: %d failure(s)\n", failures);
        return 1;
    }
    printf("np_client: all tests passed\n");
    return 0;
}
