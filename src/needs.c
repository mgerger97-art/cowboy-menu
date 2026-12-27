#include "offsets.h"
#include "natives.h"
#include "ui.h"

#define KARE_PER_PUAN 90        // 30 FPS: her 3 saniyede 1 puan (100 puan = 5 dk)
#define CAN_KARE      150       // aclik 0 iken 5 saniyede bir can cekirdegi azalir

static int s_aclik = 100;       // 100 = tok, 0 = cok ac
static int s_sayac, s_hasar;

static uint64_t fbit(float f) {
    union { float f; uint32_t u; } v;
    v.f = f;
    return v.u;
}

static void kutu(float x, float y, float w, float h, int r, int g, int b, int a) {
    uint64_t s[10] = { fbit(x), fbit(y), fbit(w), fbit(h),
                       (uint32_t)r, (uint32_t)g, (uint32_t)b, (uint32_t)a, 0, 1 };
    nat_call(g_base, OFF_DRAW_RECT, s, 10);
}

static void can_azalt(void) {
    uint64_t ped = nat_call(g_base, OFF_PLAYER_PED_ID, 0, 0);
    uint64_t al[2] = { ped, 0 };                       // 0 = can cekirdegi
    int can = (int)nat_call(g_base, OFF__GET_ATTRIBUTE_CORE_VALUE, al, 2);
    if (can <= 5) return;                              // cekirdek 5'in altina inmesin
    uint64_t yaz[3] = { ped, 0, (uint32_t)(can - 5) };
    nat_call(g_base, OFF__SET_ATTRIBUTE_CORE_VALUE, yaz, 3);
}

void needs_tick(void) {
    if (++s_sayac >= KARE_PER_PUAN) {
        s_sayac = 0;
        if (s_aclik > 0) s_aclik--;
    }
    if (s_aclik == 0 && ++s_hasar >= CAN_KARE) {
        s_hasar = 0;
        can_azalt();
    }

    // sol ustte aclik cubugu (x,y kutunun merkezi)
    const float sol = 0.030f, y = 0.050f, gen = 0.120f;
    float dolu = gen * s_aclik / 100.0f;
    kutu(sol + gen / 2, y, gen + 0.004f, 0.018f, 0, 0, 0, 180);
    if (s_aclik > 0)
        kutu(sol + dolu / 2, y, dolu, 0.012f,
             s_aclik > 25 ? 214 : 190, s_aclik > 25 ? 158 : 30, 40, 255);
}

static void yemek_ye(void) {
    s_aclik += 40;
    if (s_aclik > 100) s_aclik = 100;
    ui_notify("Yemek yedin");
}

void needs_page(void) {
    ui_title("Ihtiyaclar");
    ui_action("Yemek ye", yemek_ye);
}
