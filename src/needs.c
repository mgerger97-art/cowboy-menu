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
extern uint64_t g_off_cine, g_off_control, g_off_faded;
const FoodItem *items_poll(uint64_t ped);
void items_resolve(void);

static uint64_t s_lock;          // microseconds left of the vomit lock
static uint64_t s_warn;          // how long the warning stays on screen
static uint64_t s_info;          // how long the "you ate" line stays
static uint64_t s_meal_wait;     // one campfire meal is counted once
static int s_meal = 45;          // points of the last meat put on the fire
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
}

static int playing(uint64_t ped, const char *const *anim) {
    uint64_t a[4] = { ped, (uint64_t)(uintptr_t)anim[0], (uint64_t)(uintptr_t)anim[1], 3 };
    return (uint32_t)nat_call(g_base, g_off_playing, a, 4) & 0xff;
}

// checks a few animations per frame; "active" lasts until a full round finds nothing
static void anim_check(uint64_t ped) {
    static int next, seen_vomit, seen_meal, vomiting, eating;
    if (!g_off_playing) return;
    for (int k = 0; k < 8; k++) {
        if (next < VOMIT_COUNT) seen_vomit |= playing(ped, VOMIT[next]);
        else seen_meal |= playing(ped, MEAL[next - VOMIT_COUNT]);
        if (++next == VOMIT_COUNT + MEAL_COUNT) {
            if (seen_vomit && !vomiting) throw_up();
            vomiting = seen_vomit;
            if (seen_meal && !eating && !s_meal_wait && !locked()) {
                add(HUNGER, s_meal);
                s_meal_wait = 20000000;
                snprintf(s_text, sizeof s_text, "campfire meal  hunger +%d", s_meal);
                s_info = 3000000;
            }
            eating = seen_meal;
            next = seen_vomit = seen_meal = 0;
            break;
        }
    }
    if (vomiting) s_lock = LOCK_US;      // the 45 seconds start when vomiting ends
}

static void food_check(uint64_t ped) {
    const FoodItem *f = items_poll(ped);
    if (!f) return;
    if (f->name[0] == 'P') { s_meal = f->hunger; return; }    // raw meat, not eaten yet
    if (locked()) return;
    add(HUNGER, f->hunger);
    add(THIRST, f->thirst);
    snprintf(s_text, sizeof s_text, "%s  hunger +%d  thirst +%d",
             f->name + 11, f->hunger, f->thirst);      // + 11 skips "CONSUMABLE_"
    s_info = 3000000;
}

static void player_coords(uint64_t ped, float *x, float *y) {
    uint64_t ret[4] = { 0 };                 // the game writes a whole vector here
    uint64_t args[4] = { ped, 1, 1, 0 };
    NativeCtx ctx = { ret, 3, 0, args };
    ((native_fn)(g_base + OFF_GET_ENTITY_COORDS))(&ctx);
    memcpy(x, &ret[0], 4);
    memcpy(y, &ret[1], 4);
}

// sleeping = the clock jumps forward while the player stays in the same place
static void sleep_check(uint64_t ped, uint64_t dt) {
    enum { N = 30 };                         // seconds of history
    static int hour[N], pos, filled;
    static float px_[N], py_[N];
    static uint64_t acc;
    acc += dt;
    if (acc < 1000000) return;
    acc = 0;
    int now = (int)(uint32_t)nat_call(g_base, OFF_GET_CLOCK_HOURS, 0, 0);
    float x, y;
    player_coords(ped, &x, &y);
    if (filled) {
        int old = filled < N ? 0 : pos;
        int passed = (now - hour[old] + 24) % 24;
        float dx = x - px_[old], dy = y - py_[old];
        if (passed >= 2 && dx * dx + dy * dy < 900.0f) {     // moved less than 30 m
            add(SLEEP, passed * 100 / 8);                    // 8 hours = fully rested
            snprintf(s_text, sizeof s_text, "slept %d hours  rest +%d", passed, passed * 100 / 8);
            s_info = 3000000;
            filled = pos = 0;
        }
    }
    hour[pos] = now; px_[pos] = x; py_[pos] = y;
    pos = (pos + 1) % N;
    if (filled < N) filled++;
}

static int yes(uint64_t off) {
    uint64_t player = 0;
    return off && ((uint32_t)nat_call(g_base, off, &player, 1) & 0xff);
}

// cinematic camera, cutscenes and black screens
static int hud_hidden(void) {
    return yes(g_off_cine) || yes(g_off_faded) || (g_off_control && !yes(g_off_control));
}

void needs_tick(void) {
    static uint64_t last;
    static uint64_t up;
    static int scanned;
    uint64_t t = sceKernelGetProcessTime();     // microseconds
    uint64_t dt = last ? t - last : 0;
    last = t;
    if (dt > 500000) dt = 0;                    // pause or loading screen

    up += dt;
    if (!scanned && up > 15000000) { scanned = 1; items_resolve(); }   // once, 15 s into play

    s_lock = less(s_lock, dt);
    s_warn = less(s_warn, dt);
    s_info = less(s_info, dt);
    s_meal_wait = less(s_meal_wait, dt);

    uint64_t ped = ped_id();
    anim_check(ped);
    food_check(ped);
    sleep_check(ped, dt);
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

    if (hud_hidden()) return;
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
    ui_action("Detection status", status);
}
