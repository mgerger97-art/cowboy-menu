#include <math.h>
#include "offsets.h"
#include "natives.h"
#include "ui.h"

// CAN halkasinin ekrandaki yeri (1920x1080). Diger halkalar buna gore dizilir.
#define CAN_X 96.0f
#define CAN_Y 853.0f
#define FPS   30

enum { ACLIK, UYKU, SU, WC, ADET };

// dolu gostergenin bosalma suresi (dakika)
static const int SURE[ADET] = { 25, 48, 20, 30 };
// halkalarin CAN halkasina gore yeri (ekran goruntusundeki yay)
static const float YER[ADET][2] = { { 60, -79 }, { 122, -95 }, { 186, -79 }, { 246, -59 } };

static int s_deger[ADET] = { 100, 100, 100, 100 };
static int s_sayac[ADET];
static int s_hasar;
static float s_x, s_y;      // cizilen halkanin merkezi

static uint64_t fbit(float f) {
    union { float f; uint32_t u; } v;
    v.f = f;
    return v.u;
}

// merkeze gore piksel cinsinden kutu
static void px(float x, float y, float w, float h, int r, int g, int b, int a) {
    uint64_t s[10] = { fbit((s_x + x) / 1920.0f), fbit((s_y + y) / 1080.0f),
                       fbit(w / 1920.0f), fbit(h / 1080.0f),
                       (uint32_t)r, (uint32_t)g, (uint32_t)b, (uint32_t)a, 0, 1 };
    nat_call(g_base, OFF_DRAW_RECT, s, 10);
}
#define B(x, y, w, h) px(x, y, w, h, 255, 255, 255, 255)

static void halka(int n) {
    for (int y = -24; y <= 24; y += 3) {             // koyu yuvarlak zemin
        float w = 2.0f * sqrtf(26.0f * 26.0f - (float)(y * y));
        px(0, y, w, 3, 0, 0, 0, 190);
    }
    int dolu = (s_deger[n] * 48 + 99) / 100;
    int az = s_deger[n] <= 25;
    for (int i = 0; i < 48; i++) {                   // saat yonunde doluluk
        float t = i * 6.2831853f / 48.0f;
        float x = 23.0f * sinf(t), y = -23.0f * cosf(t);
        if (i < dolu) px(x, y, 4, 4, az ? 190 : 235, az ? 30 : 235, az ? 30 : 235, 255);
        else          px(x, y, 3, 3, 90, 90, 90, 170);
    }
}

static void sembol(int n) {
    if (n == ACLIK) {
        B(-10, -8, 2, 10); B(-6, -8, 2, 10); B(-2, -8, 2, 10);   // catal
        B(-6, -2, 10, 3);  B(-6, 6, 3, 14);
        B(8, -4, 6, 16);   B(7, 9, 3, 10);                       // bicak
    } else if (n == UYKU) {
        // uc tane Z, kucukten buyuge
        const int z[3][3] = { { -10, 10, 6 }, { -2, 1, 8 }, { 8, -9, 10 } };
        for (int k = 0; k < 3; k++) {
            int x = z[k][0], y = z[k][1], g = z[k][2], h = g / 2;
            B(x, y - h, g, 2); B(x, y + h, g, 2);
            for (int d = -h + 2; d < h; d += 2) B(x - d, y + d, 2, 2);
        }
    } else if (n == SU) {
        px(0, 4, 14, 14, 235, 200, 40, 255);                      // icecek
        B(-8, -1, 2, 24); B(8, -1, 2, 24); B(0, 12, 18, 2);       // bardak
    } else {
        // W
        B(-11, 0, 2, 16); B(-3, 0, 2, 16); B(-7, 3, 2, 10); B(-9, 7, 2, 2); B(-5, 7, 2, 2);
        // C
        B(3, 0, 2, 12); B(8, -7, 9, 2); B(8, 7, 9, 2);
    }
}

static uint64_t ped_id(void) { return nat_call(g_base, OFF_PLAYER_PED_ID, 0, 0); }

static int cekirdek(uint64_t ped, int i) {
    uint64_t a[2] = { ped, (uint64_t)i };
    return (int)nat_call(g_base, OFF__GET_ATTRIBUTE_CORE_VALUE, a, 2);
}

static void cekirdek_azalt(int i) {                  // 0 = can, 1 = dayaniklilik
    uint64_t ped = ped_id();
    int v = cekirdek(ped, i);
    if (v <= 5) return;
    uint64_t a[3] = { ped, (uint64_t)i, (uint32_t)(v - 5) };
    nat_call(g_base, OFF__SET_ATTRIBUTE_CORE_VALUE, a, 3);
}

static void ekle(int n, int miktar) {
    s_deger[n] += miktar;
    if (s_deger[n] > 100) s_deger[n] = 100;
}

// oyunda yenen yemek: can veya dayaniklilik cekirdegi yukselirse say
static void yemek_kontrol(void) {
    static int onceki[2] = { -1, -1 };
    static int bekle;
    uint64_t ped = ped_id();
    int yedi = 0;
    for (int i = 0; i < 2; i++) {
        int v = cekirdek(ped, i);
        if (onceki[i] >= 0 && v > onceki[i]) yedi = 1;
        onceki[i] = v;
    }
    if (bekle > 0) { bekle--; return; }
    if (yedi) { ekle(ACLIK, 30); bekle = 90; }
}

void needs_tick(void) {
    yemek_kontrol();
    for (int n = 0; n < ADET; n++) {
        if (++s_sayac[n] >= SURE[n] * 60 * FPS / 100) {
            s_sayac[n] = 0;
            if (s_deger[n] > 0) s_deger[n]--;
        }
    }
    if (++s_hasar >= 5 * FPS) {                      // 5 saniyede bir ceza
        s_hasar = 0;
        if (!s_deger[ACLIK] || !s_deger[SU]) cekirdek_azalt(0);
        if (!s_deger[UYKU] || !s_deger[WC]) cekirdek_azalt(1);
    }
    for (int n = 0; n < ADET; n++) {
        s_x = CAN_X + YER[n][0];
        s_y = CAN_Y + YER[n][1];
        halka(n);
        sembol(n);
    }
}

static void yemek_ye(void) { ekle(ACLIK, 40); ui_notify("Yemek yedin"); }
static void su_ic(void)    { ekle(SU, 40);    ui_notify("Su ictin"); }
static void uyu(void)      { ekle(UYKU, 100); ui_notify("Dinlendin"); }
static void tuvalet(void)  { ekle(WC, 100);   ui_notify("Rahatladin"); }

void needs_page(void) {
    ui_title("Ihtiyaclar");
    ui_action("Yemek ye", yemek_ye);
    ui_action("Su ic", su_ic);
    ui_action("Uyu", uyu);
    ui_action("Tuvalete git", tuvalet);
}
