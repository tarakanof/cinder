#pragma once

#include <stdbool.h>

#include "weather_face.h"

/* Call once at boot. */
void weather_client_init(void);

/* Ember task. */
void weather_client_legacy(bool on);

/* Ember task. obs: the real view's weather, kept through a demo. demo_on: a demo's view stands in, with the weather demo (NULL
   without any). server_now: the server's Unix time now, 0 unknown. */
void weather_client_feed(const wx_obs_t *obs, bool demo_on, const wx_obs_t *demo, double server_now);

/* Any task. The demo's weather only while the demo plays. */
bool weather_client_get(wx_obs_t *out);
