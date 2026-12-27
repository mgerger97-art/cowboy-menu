#include <math.h>
#include <orbis/libkernel.h>
#include "offsets.h"
#include "natives.h"
#include "ui.h"
#include <stdio.h>
#include "items.h"
#include "vomit.h"

// gauge positions on a 1920x1080 screen (above the core icons)
enum { HUNGER, SLEEP, THIRST, TOILET, COUNT };

static const float POS[COUNT][2] = { { 104, 640 }, { 170, 612 }, { 244, 612 }, { 312, 640 } };
// real minutes of play for a gauge to go from one end to the other
static const int MINUTES[COUNT] = { 25, 48, 20, 30 };

// HUNGER, SLEEP, THIRST drain from 100 to 0. TOILET fills from 0 to 100.
static int s_value[COUNT] = { 100, 100, 100, 0 };
static uint64_t s_time[COUNT];
static uint64_t s_punish;
static float s_x, s_y;      // centre of the gauge being drawn

#define LOCK_US 45000000ULL      // no food or drink after vomiting

extern uint64_t g_off_item_count, g_off_playing;
const FoodItem *items_poll(uint64_t ped);
void items_resolve(void);

static uint64_t s_lock;          // microseconds left of the vomit lock
static uint64_t s_warn;          // how long the warning stays on screen
static uint64_t s_info;          // how long the "you ate" line stays
static uint64_t s_item_quiet;    // ignore core gains right after an item
static uint64_t s_core_wait;     // campfire meals: core gain waiting to be counted
static int s_core_pool;
static char s_text[96];

static uint64_t fbit(float f) {
    union { float f; uint32_t u; } v;
    v.f = f;
    return v.u;
}

// rectangle in pixels, relative to the gauge centre
static void px(float x, float y, float w, float h, int r, int g, int b, int a) {
    uint64_t s[10] = { fbit((s_x + x) / 1920.0f), fbit((s_y + y) / 1080.0f),
                       fbit(w / 1920.0f), fbit(h / 1080.0f),
                       (uint32_t)r, (uint32_t)g, (uint32_t)b, (uint32_t)a, 0, 1 };
    nat_call(g_base, OFF_DRAW_RECT, s, 10);
}
#define B(x, y, w, h) px(x, y, w, h, 255, 255, 255, 255)

static int is_bad(int n) {
    return n == TOILET ? s_value[n] >= 75 : s_value[n] <= 25;
}

static void draw_ring(int n) {
    for (int y = -24; y <= 24; y += 3) {             // dark round background
        float w = 2.0f * sqrtf(26.0f * 26.0f - (float)(y * y));
        px(0, y, w, 3, 0, 0, 0, 190);
    }
    int filled = (s_value[n] * 48 + 99) / 100;
    int bad = is_bad(n);
    for (int i = 0; i < 48; i++) {                   // fills clockwise
        float t = i * 6.2831853f / 48.0f;
        float x = 23.0f * sinf(t), y = -23.0f * cosf(t);
        if (i < filled) px(x, y, 4, 4, bad ? 190 : 235, bad ? 30 : 235, bad ? 30 : 235, 255);
        else          px(x, y, 3, 3, 90, 90, 90, 170);
    }
}

static void draw_icon(int n) {
    if (n == HUNGER) {
        B(-10, -8, 2, 10); B(-6, -8, 2, 10); B(-2, -8, 2, 10);   // fork
        B(-6, -2, 10, 3);  B(-6, 6, 3, 14);
        B(8, -4, 6, 16);   B(7, 9, 3, 10);                       // knife
    } else if (n == SLEEP) {
        // three Z, small to large
        const int z[3][3] = { { -10, 10, 6 }, { -2, 1, 8 }, { 8, -9, 10 } };
        for (int k = 0; k < 3; k++) {
            int x = z[k][0], y = z[k][1], g = z[k][2], h = g / 2;
            B(x, y - h, g, 2); B(x, y + h, g, 2);
            for (int d = -h + 2; d < h; d += 2) B(x - d, y + d, 2, 2);
        }
    } else if (n == THIRST) {
        px(0, 4, 14, 14, 235, 200, 40, 255);                      // liquid
        B(-8, -1, 2, 24); B(8, -1, 2, 24); B(0, 12, 18, 2);       // glass
    } else {
        // W
        B(-11, 0, 2, 16); B(-3, 0, 2, 16); B(-7, 3, 2, 10); B(-9, 7, 2, 2); B(-5, 7, 2, 2);
        // C
        B(3, 0, 2, 12); B(8, -7, 9, 2); B(8, 7, 9, 2);
    }
}

static uint64_t ped_id(void) { return nat_call(g_base, OFF_PLAYER_PED_ID, 0, 0); }

static int core_value(uint64_t ped, int i) {
    uint64_t a[2] = { ped, (uint64_t)i };
    return (int)nat_call(g_base, OFF__GET_ATTRIBUTE_CORE_VALUE, a, 2);
}

static void drain_core(int i) {                  // 0 = health, 1 = stamina
    uint64_t ped = ped_id();
    int v = core_value(ped, i);
    if (v <= 5) return;
    uint64_t a[3] = { ped, (uint64_t)i, (uint32_t)(v - 5) };
    nat_call(g_base, OFF__SET_ATTRIBUTE_CORE_VALUE, a, 3);
}

static void add(int n, int amount) {
    s_value[n] += amount;
    if (s_value[n] > 100) s_value[n] = 100;
    if (s_value[n] < 0) s_value[n] = 0;
}

static uint64_t less(uint64_t v, uint64_t dt) { return v > dt ? v - dt : 0; }

// true = the player may not eat or drink now (and gets warned)
static int locked(void) {
    if (!s_lock) return 0;
    s_warn = 3000000;
    return 1;
}

static void throw_up(void) {
    if (s_value[HUNGER] > 10) s_value[HUNGER] = 10;
    if (s_value[THIRST] > 15) s_value[THIRST] = 15;
    s_lock = LOCK_US;
    s_core_pool = 0;
}

static void vomit_check(uint64_t ped) {
    static int frame, was;
    if (!g_off_playing || ++frame % 15) return;
    int now = 0;
    for (int i = 0; i < VOMIT_COUNT && !now; i++) {
        uint64_t a[4] = { ped, (uint64_t)(uintptr_t)VOMIT[i][0], (uint64_t)(uintptr_t)VOMIT[i][1], 3 };
        now = (uint32_t)nat_call(g_base, g_off_playing, a, 4) & 0xff;
    }
    if (now && !was) throw_up();
    if (now) s_lock = LOCK_US;          // the 45 seconds start when vomiting ends
    was = now;
}

// satchel items are recognised by name. meals eaten straight from the campfire
// never enter the satchel, so those are still measured by how much the cores rise.
static void food_check(uint64_t ped, uint64_t dt) {
    static uint64_t last_ped;
    static int prev[3];
    int gain[3];
    for (int i = 0; i < 3; i++) {
        int now = core_value(ped, i);
        gain[i] = (ped == last_ped && now > prev[i]) ? now - prev[i] : 0;
        prev[i] = now;
    }
    last_ped = ped;

    const FoodItem *f = items_poll(ped);
    if (f) {
        s_item_quiet = 6000000;
        s_core_pool = 0;
        if (locked()) return;
        add(HUNGER, f->hunger);
        add(THIRST, f->thirst);
        snprintf(s_text, sizeof s_text, "%s  hunger +%d  thirst +%d",
                 f->name + 11, f->hunger, f->thirst);      // + 11 skips "CONSUMABLE_"
        s_info = 3000000;
        return;
    }
    if ((gain[0] || gain[1]) && !s_item_quiet) {
        s_core_pool += gain[0] + gain[1] + gain[2];
        s_core_wait = 4000000;
    } else if (s_core_pool && !s_core_wait) {
        if (!locked()) add(HUNGER, s_core_pool / 4);
        s_core_pool = 0;
    }
}

void needs_tick(void) {
    static uint64_t last;
    uint64_t t = sceKernelGetProcessTime();     // microseconds
    uint64_t dt = last ? t - last : 0;
    last = t;
    if (dt > 500000) dt = 0;                    // pause or loading screen

    s_lock = less(s_lock, dt);
    s_warn = less(s_warn, dt);
    s_info = less(s_info, dt);
    s_item_quiet = less(s_item_quiet, dt);
    s_core_wait = less(s_core_wait, dt);

    uint64_t ped = ped_id();
    vomit_check(ped);
    food_check(ped, dt);
    for (int n = 0; n < COUNT; n++) {
        uint64_t step = (uint64_t)MINUTES[n] * 60 * 1000000 / 100;
        s_time[n] += dt;
        if (s_time[n] >= step) {
            s_time[n] -= step;
            add(n, n == TOILET ? 1 : -1);
        }
    }
    s_punish += dt;
    if (s_punish >= 5000000) {                  // every 5 seconds
        s_punish = 0;
        if (!s_value[HUNGER] || !s_value[THIRST]) drain_core(0);
        if (!s_value[SLEEP] || s_value[TOILET] == 100) drain_core(1);
    }
    for (int n = 0; n < COUNT; n++) {
        s_x = POS[n][0];
        s_y = POS[n][1];
        draw_ring(n);
        draw_icon(n);
    }

    if (s_warn && s_lock) {
        char msg[96];
        snprintf(msg, sizeof msg, "You threw up! you can't eat and drink for %d seconds",
                 (int)((s_lock + 999999) / 1000000));
        ui_hud_text(msg);
    } else if (s_info) {
        ui_hud_text(s_text);
    }
}

static void eat(void)    { if (locked()) return; add(HUNGER, 40); ui_notify("You ate"); }
static void drink(void)  { if (locked()) return; add(THIRST, 40); ui_notify("You drank"); }
static void test_vomit(void) { throw_up(); }
static void status(void) {
    if (!g_off_item_count && !g_off_playing) items_resolve();
    ui_notify(g_off_item_count && g_off_playing ? "Item and vomit detection: ON"
                                                : "Detection NOT available");
}
static void rest(void)   { add(SLEEP, 100);  ui_notify("You feel rested"); }
static void toilet(void) { add(TOILET, -100); ui_notify("You feel relieved"); }

void needs_page(void) {
    ui_title("Needs");
    ui_action("Eat food", eat);
    ui_action("Drink water", drink);
    ui_action("Sleep", rest);
    ui_action("Use toilet", toilet);
    ui_action("Test vomit", test_vomit);
    ui_action("Enable detection", status);
}
