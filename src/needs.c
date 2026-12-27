#include <math.h>
#include <orbis/libkernel.h>
#include "offsets.h"
#include "natives.h"
#include "ui.h"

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

// hunger fill follows how much the food raised the cores:
// all three fully restored (big game) = +75, half health and stamina (beans) = +25
static void food_check(void) {
    static uint64_t last_ped;
    static int prev[3];
    static int pool;
    uint64_t ped = ped_id();
    int now[3], gain[3];
    for (int i = 0; i < 3; i++) {
        now[i] = core_value(ped, i);
        gain[i] = (ped == last_ped && now[i] > prev[i]) ? now[i] - prev[i] : 0;
        prev[i] = now[i];
    }
    last_ped = ped;
    if (!gain[0] && !gain[1]) return;       // dead eye only (tobacco etc.) is not food
    pool += gain[0] + gain[1] + gain[2];
    add(HUNGER, pool / 4);
    pool %= 4;
}

void needs_tick(void) {
    static uint64_t last;
    uint64_t t = sceKernelGetProcessTime();     // microseconds
    uint64_t dt = last ? t - last : 0;
    last = t;
    if (dt > 500000) dt = 0;                    // pause or loading screen

    food_check();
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
}

static void eat(void)    { add(HUNGER, 40);  ui_notify("You ate"); }
static void drink(void)  { add(THIRST, 40);  ui_notify("You drank"); }
static void rest(void)   { add(SLEEP, 100);  ui_notify("You feel rested"); }
static void toilet(void) { add(TOILET, -100); ui_notify("You feel relieved"); }

void needs_page(void) {
    ui_title("Needs");
    ui_action("Eat food", eat);
    ui_action("Drink water", drink);
    ui_action("Sleep", rest);
    ui_action("Use toilet", toilet);
}
