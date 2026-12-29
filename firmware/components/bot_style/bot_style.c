#include "bot_style.h"

#include <stdio.h>
#include <string.h>

bot_style_t bot_style_from(int stored) { return stored > 0 && stored < BOT_STYLES ? (bot_style_t)stored : BOT_STYLE_CLASSIC; }

const char *bot_style_name(bot_style_t s)
{
    static const char *const NAMES[BOT_STYLES] = {"Classic", "Sol", "Comet"};
    return NAMES[bot_style_from((int)s)];
}

bot_style_t bot_style_step(bot_style_t s, int steps)
{
    int i = ((int)bot_style_from((int)s) + steps % BOT_STYLES + BOT_STYLES) % BOT_STYLES;
    return (bot_style_t)i;
}

void bot_style_save_init(bot_style_save_t *s, bot_style_t saved) { *s = (bot_style_save_t){.saved = saved, .want = saved}; }

void bot_style_save_want(bot_style_save_t *s, bot_style_t want, double t)
{
    s->want = want;
    s->at = t + BOT_STYLE_SAVE_S;
}

bool bot_style_save_due(bot_style_save_t *s, double t, bool now)
{
    if (s->want == s->saved || (!now && t < s->at)) return false;
    s->saved = s->want;
    return true;
}

static const char *status_word(bot_mood_t m)
{
    switch (m) {
    case BOT_WORKING: return "Working";
    case BOT_WAITING: return "Waiting";
    case BOT_ERROR: return "Error";
    case BOT_DONE: return "Done";
    default: return NULL;
    }
}

void bot_msg_pick(const bot_msg_in_t *in, bot_msg_t *out)
{
    memset(out, 0, sizeof *out);
    if (in->moment && in->moment[0]) {
        out->kind = in->attention ? BOT_MSG_ALERT : BOT_MSG_NOTE;
        snprintf(out->top, sizeof out->top, "%s", in->attention ? "Check the printer" : in->moment);
        return;
    }
    if (in->music) return;
    const char *word = in->offline ? "Offline" : status_word(in->face);
    if (!word) return;
    out->kind = BOT_MSG_STATUS;
    snprintf(out->top, sizeof out->top, "%s", word);
    if (in->offline) {
        snprintf(out->sub, sizeof out->sub, "%s", in->age ? in->age : "");
        return;
    }
    if (!in->show_host || !in->host) return;
    if (in->host->sub[0] && in->host->text[0]) snprintf(out->sub, sizeof out->sub, "%s \xE2\x80\xA2 %s", in->host->sub, in->host->text);
    else snprintf(out->sub, sizeof out->sub, "%s", in->host->text);
    snprintf(out->brief, sizeof out->brief, "%s", in->host->text);
}
