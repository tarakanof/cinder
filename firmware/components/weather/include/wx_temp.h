#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "weather_face.h"
#include "wx_air.h"
#include "wx_cast.h"
#include "wx_days.h"
#include "wx_faces.h"
#include "wx_rain.h"
#include "wx_shift.h"
#include "wx_sun.h"
#include "wx_wind.h"

#ifdef __cplusplus
extern "C" {
#endif

#define WX_FACE 466
#define WX_FACE_C 233.0f
#define WX_RING_R 222.0f
#define WX_RING_HW 6.0f
#define WX_ARRIVE_S 1.32
#define WX_SCALE_LO (-20)
#define WX_SCALE_HI 40
#define WX_COUNT_MAX 30
#define WX_MERC_BOTTOM 184.0f
#define WX_THERMO_DY (-14.0f)
#define WX_BAND_HYST 5
#define WX_ILLUM_STEP 5

typedef enum { WX_HERO_NONE, WX_HERO_SUN, WX_HERO_MOON, WX_HERO_MOON_SMALL } wx_hero_t;
typedef enum { WX_TONE_WHITE, WX_TONE_LIGHT, WX_TONE_DARK, WX_TONE_NIGHT } wx_tone_t;

typedef struct {
    float x, y, r;
} wx_circle_t;

typedef struct {
    bool back;
    float base;
    int n;
    wx_circle_t c[4];
} wx_cloud_t;

#define WX_CLOUDS_MAX 4

typedef struct {
    int n;
    wx_tone_t tone;
    float fade_from;
    wx_cloud_t cl[WX_CLOUDS_MAX];
} wx_clouds_t;

typedef struct {
    bool have;
    bool still;
    int value;
    bool has_range;
    int lo, hi;
    bool night;
    int cloud_band; /* 0 none, 1 one cloud, 2 two, 3 light grey, 4 overcast */
    wx_hero_t hero;
    int moon_phase, moon_illum;
    bool stars;
    char sub[24];
    uint32_t sub_rgb;
    wx_rain_t rain; /* rain.on: the Rain now face instead */
    wx_cast_t cast; /* cast.on: the Rain forecast face */
    wx_wind_t wind; /* wind.on: the Wind face */
    wx_days_t days; /* days.on: the Next days face */
    wx_sun_t sun;   /* sun.on: the Sun face */
    wx_air_t air;   /* air.on: the Air face */
    int face;       /* WXF_*: rain.on exactly when WXF_RAIN, cast.on when WXF_CAST, wind.on when WXF_WIND, days.on when WXF_DAYS,
                       sun.on when WXF_SUN, air.on when WXF_AIR */
    int dots_n;     /* the face dots (wx_temp_listed): 0 draws one per face in wx_face_id_t order, else the list's length */
    int dots_k;     /* the lit dot when dots_n > 0, -1 when the face is not listed */
} wx_temp_t;

uint32_t wx_temp_rgb(float c);
uint32_t wx_uv_rgb(int uv);
/* NULL below UV 3. */
const char *wx_uv_advice(int uv);

enum { WX_BAKE_RING = 1, WX_BAKE_HERO = 2, WX_BAKE_SCENE = 4, WX_BAKE_FULL = 7 };

/* Where t's value belongs on the ring baked for ring, 0..1; past its ends the nearer end. */
float wx_temp_frac(const wx_temp_t *t, const wx_temp_t *ring);
/* obs NULL or without a temperature: have false. */
void wx_temp_from(const wx_obs_t *obs, wx_temp_t *out);
/* The auto face (face: Rain now while wet, else Rain forecast when wx_cast_soon, else Wind when wx_wind_strong, else Air
   when wx_air_poor, else Temperature). shown: the face on screen or NULL; a cloud cover within WX_BAND_HYST % of its band keeps that band, a
   wet face its rain intensity (wx_rain_keep, wx_cast_from), the Wind face its level (wx_wind_level_keep), the Air face its
   flower (wx_air_wilted). */
void wx_temp_from_shown(const wx_obs_t *obs, const wx_temp_t *shown, wx_temp_t *out);
/* wx_temp_from_shown for a face: WXF_AUTO (or any id outside the list) is the auto face; WXF_TEMP shows the temperature
   even while wet; WXF_RAIN shows Rain now, dry (wx_rain_dry) when nothing falls; WXF_CAST the forecast, WXF_WIND the wind and
   WXF_DAYS the next days, WXF_SUN the sun and WXF_AIR the air on any weather; Next days and Sun are never the auto face. */
void wx_temp_face(const wx_obs_t *obs, const wx_temp_t *shown, int face, wx_temp_t *out);
/* wx_temp_face for a user's face list (wx_faces.h): face WXF_AUTO whose auto face is not listed shows the list's first
   face instead; sets dots_n and dots_k, so a one-face list draws no dots. A face picked outside the list (a demo) shows,
   with no dot lit. */
void wx_temp_listed(const wx_obs_t *obs, const wx_temp_t *shown, int face, const wx_face_list_t *list, wx_temp_t *out);
/* The sky word of t's look ("Partly cloudy", "Clear", "Rain"), whatever t->sub shows; NULL without data. */
const char *wx_temp_sky(const wx_obs_t *obs, const wx_temp_t *t);
/* WX_BAKE_* parts that differ from shown: RING the range (or the forecast dial), HERO the hero sprite, SCENE background
   and clouds (or the rain, forecast, wind, days, sun or air layers); 0 none. A change between the faces is FULL. */
int wx_temp_bake_kind(const wx_temp_t *t, const wx_temp_t *shown);
bool wx_temp_same_bake(const wx_temp_t *a, const wx_temp_t *b);

/* Count-up: n steps (0..n), value of step k, step shown t s after the page showed. */
int wx_count_n(int v);
int wx_count_value(int v, int k);
int wx_count_step(int n, double t);
/* Ease-out over the arrival: 0 at t 0, 1 from WX_ARRIVE_S. */
double wx_arrive(double t);

/* Gauge point at frac 0..1 (225 to 495 degrees clockwise from 12 o'clock), face coordinates. */
void wx_gauge_xy(float frac, float *x, float *y);
/* Mercury top for a temperature, before WX_THERMO_DY. */
float wx_merc_top(float c);

void wx_clouds_for(int band, bool night, wx_clouds_t *out);
int wx_cloud_band(int cloud);
/* shown: the band on screen or -1. */
int wx_cloud_band_keep(int cloud, int shown);

#define WX_DRIFT_X 6
#define WX_DRIFT_Y 1
#define WX_DRIFT_MIN_S 7.0f
#define WX_DRIFT_MAX_S 13.0f
#define WX_DRIFT_RAMP_S 2.0
#define WX_DRIFT_FPS 15
#define WX_DRIFT_BACK 0.6f

typedef struct {
    int n, turn;
    long frame;
    uint32_t starts;
    double t;   /* s since the start, only wx_drift_tick advances it */
    float period[WX_CLOUDS_MAX], phase_x[WX_CLOUDS_MAX], phase_y[WX_CLOUDS_MAX], depth[WX_CLOUDS_MAX];
    int dx[WX_CLOUDS_MAX], dy[WX_CLOUDS_MAX];
} wx_drift_t;

/* n clouds at rest on a new set of paths (back[i]: a back cloud, swings less; NULL: all front); seeded from entropy and the start count. */
void wx_drift_start(wx_drift_t *d, int n, const bool *back, uint32_t entropy);
/* Cloud i's path t s after the start: depth * ±WX_DRIFT_X across, depth * ±WX_DRIFT_Y bob, 0 at t 0. */
void wx_drift_path(const wx_drift_t *d, int i, double t, int *dx, int *dy);
/* Advances the drift clock; a non-finite or negative dt counts as 0. */
void wx_drift_tick(wx_drift_t *d, double dt);
/* On a new WX_DRIFT_FPS frame of the clock, the next cloud off its path steps 1 px per axis toward it; returns it, else -1. */
int wx_drift_step(wx_drift_t *d);

#ifdef __cplusplus
}
#endif
