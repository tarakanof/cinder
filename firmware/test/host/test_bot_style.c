#include <stdio.h>
#include <string.h>

#include "bot_style.h"

static int failures;
#define CHECK(cond, ...) do { if (!(cond)) { failures++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static void test_step(void)
{
    CHECK(BOT_STYLE_CLASSIC == 0 && BOT_STYLE_SOL == 1 && BOT_STYLE_COMET == 2 && BOT_STYLES == 3, "the stored values are fixed");
    static const int BAD[] = {-1, 3, 7, 255, -2147483647};
    for (int i = 0; i < 5; i++) CHECK(bot_style_from(BAD[i]) == BOT_STYLE_CLASSIC, "%d falls back to Classic", BAD[i]);
    for (int s = 0; s < BOT_STYLES; s++) {
        CHECK(bot_style_from(s) == (bot_style_t)s, "%d is kept", s);
        CHECK(bot_style_step(s, 1) == (bot_style_t)((s + 1) % 3) && bot_style_step(s, -1) == (bot_style_t)((s + 2) % 3), "one step from %d", s);
        CHECK(bot_style_step(s, 3) == (bot_style_t)s && bot_style_step(s, -3000) == (bot_style_t)s, "a whole lap from %d", s);
        for (int n = -20; n <= 20; n++) {
            bot_style_t one = s;
            for (int k = 0; k < (n < 0 ? -n : n); k++) one = bot_style_step(one, n < 0 ? -1 : 1);
            CHECK(bot_style_step(s, n) == one, "%d swipes at once from %d", n, s);
        }
    }
    CHECK(!strcmp(bot_style_name(BOT_STYLE_CLASSIC), "Classic") && !strcmp(bot_style_name(BOT_STYLE_SOL), "Sol") &&
          !strcmp(bot_style_name(BOT_STYLE_COMET), "Comet") && !strcmp(bot_style_name((bot_style_t)9), "Classic"), "names");
}

static void test_save(void)
{
    bot_style_save_t s;
    bot_style_save_init(&s, BOT_STYLE_CLASSIC);
    CHECK(!bot_style_save_due(&s, 100, true), "nothing to save at boot");
    int saves = 0;
    for (int i = 0; i < 40; i++) {
        bot_style_save_want(&s, bot_style_step(BOT_STYLE_CLASSIC, i + 1), 10 + i * 0.1);
        saves += bot_style_save_due(&s, 10 + i * 0.1 + 0.05, false);
    }
    CHECK(!saves, "no write while the swipes go on (%d)", saves);
    CHECK(!bot_style_save_due(&s, 13.9 + BOT_STYLE_SAVE_S - 0.01, false) && bot_style_save_due(&s, 13.9 + BOT_STYLE_SAVE_S + 0.01, false) &&
          s.saved == BOT_STYLE_SOL, "one write after the rest, of the last face");
    CHECK(!bot_style_save_due(&s, 1000, false), "and only one");
    bot_style_save_want(&s, BOT_STYLE_COMET, 20);
    bot_style_save_want(&s, BOT_STYLE_SOL, 20.2);
    CHECK(!bot_style_save_due(&s, 30, false), "back on the saved face writes nothing");
    bot_style_save_want(&s, BOT_STYLE_COMET, 40);
    CHECK(bot_style_save_due(&s, 40, true) && s.saved == BOT_STYLE_COMET, "the OTA face does not wait");
}

static bot_msg_t pick(bot_msg_in_t in)
{
    static bot_msg_t m;
    memset(&m, 0x55, sizeof m);
    bot_msg_pick(&in, &m);
    return m;
}

static void test_msg(void)
{
    ember_host_info_t two = {.color = -1}, one = {.color = -1};
    ember_host_lead_info("", "m4", 2, "cinder", 2, 0, &two);
    ember_host_lead_info("", "m4", 1, "cinder", 1, 0, &one);
    static const struct { bot_mood_t face; const char *top; } M[] = {
        {BOT_IDLE, NULL}, {BOT_SLEEPY, NULL}, {BOT_WORKING, "Working"}, {BOT_WAITING, "Waiting"}, {BOT_ERROR, "Error"}, {BOT_DONE, "Done"}};
    for (int i = 0; i < 6; i++) {
        bot_msg_t m = pick((bot_msg_in_t){.face = M[i].face, .host = &two, .show_host = true});
        if (!M[i].top) {
            CHECK(m.kind == BOT_MSG_NONE && !m.top[0] && !m.sub[0], "mood %d says nothing", M[i].face);
            continue;
        }
        CHECK(m.kind == BOT_MSG_STATUS && !strcmp(m.top, M[i].top), "mood %d says %s", M[i].face, m.top);
        CHECK(!strcmp(m.sub, "M4 \xE2\x80\xA2 cinder +1") && !strcmp(m.brief, "cinder +1"), "host and project: %s, %s", m.sub, m.brief);
    }
    bot_msg_t m = pick((bot_msg_in_t){.face = BOT_WAITING, .host = &one, .show_host = true});
    CHECK(!strcmp(m.sub, "cinder"), "one host shows the project alone: %s", m.sub);
    m = pick((bot_msg_in_t){.face = BOT_WORKING, .host = &two});
    CHECK(m.kind == BOT_MSG_STATUS && !strcmp(m.top, "Working") && !m.sub[0], "source_label off drops the second line only");
    m = pick((bot_msg_in_t){.face = BOT_IDLE, .offline = true, .age = "5 min ago", .host = &two, .show_host = true});
    CHECK(m.kind == BOT_MSG_STATUS && !strcmp(m.top, "Offline") && !strcmp(m.sub, "5 min ago"), "offline: %s, %s", m.top, m.sub);
    m = pick((bot_msg_in_t){.face = BOT_SLEEPY, .offline = true});
    CHECK(m.kind == BOT_MSG_STATUS && !m.sub[0], "offline without an age");
    m = pick((bot_msg_in_t){.face = BOT_WORKING, .host = &two, .show_host = true, .moment = "Rain until 18:30", .music = true});
    CHECK(m.kind == BOT_MSG_NOTE && !strcmp(m.top, "Rain until 18:30") && !m.sub[0], "a moment takes the text rows");
    m = pick((bot_msg_in_t){.face = BOT_WAITING, .moment = "Printer needs you", .attention = true, .offline = true});
    CHECK(m.kind == BOT_MSG_ALERT && !strcmp(m.top, "Check the printer"), "the printer alert: %s", m.top);
    m = pick((bot_msg_in_t){.face = BOT_DONE, .host = &two, .show_host = true, .music = true});
    CHECK(m.kind == BOT_MSG_NONE, "the headphones get the whole face");
}

int main(void)
{
    test_step();
    test_save();
    test_msg();
    if (failures) return 1;
    printf("bot style: ok\n");
    return 0;
}
