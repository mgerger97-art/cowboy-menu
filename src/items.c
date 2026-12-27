// finds two extra natives in memory and watches the satchel for eaten items
#include <GoldHEN/Common.h>
#include <stdio.h>
#include <string.h>
#include "offsets.h"
#include "natives.h"
#include "items.h"

#define HASH_FRAME_COUNT 0x77DFA958FCF100C1ULL
#define HASH_ITEM_COUNT  0xE787F05DFC977BDEULL
#define HASH_PLAYING     0xDEE49D5CA6C49148ULL
#define PLAYER_INVENTORY 1
#define PER_FRAME        16

extern uint64_t g_base;
uint64_t g_off_item_count, g_off_playing;    // 0 = not found
uint64_t g_off_cine, g_off_control, g_off_faded;

// writes each step to a file, so a crash shows where it happened
void items_log(const char *msg, uint64_t a, uint64_t b) {
    FILE *f = fopen("/data/GoldHEN/needs.log", "a");
    if (!f) return;
    fprintf(f, "%s %llx %llx\n", msg, (unsigned long long)a, (unsigned long long)b);
    fclose(f);
}

// same pattern offsets.h was built from: mov rcx,<hash> ; lea rdx,[rip+disp]
// memory is read through GoldHEN, which returns an error where a direct read would crash
void items_resolve(void) {
    static uint8_t buf[0x10000];
    uint64_t check = 0, count = 0, playing = 0, cine = 0, control = 0, faded = 0;
    items_log("scan start", g_base, 0);
    for (uint64_t at = 0; at < 0x6000000; at += sizeof buf - 16) {
        struct proc_rw rw = { g_base + at, buf, sizeof buf, 0 };
        if (sys_sdk_proc_rw(&rw) != 0) continue;
        for (size_t i = 0; i + 17 <= sizeof buf; i++) {
            const uint8_t *p = buf + i;
            if (p[0] != 0x48 || p[1] != 0xB9 || p[10] != 0x48 || p[11] != 0x8D || p[12] != 0x15) continue;
            uint64_t hash;
            int32_t disp;
            memcpy(&hash, p + 2, 8);
            memcpy(&disp, p + 13, 4);
            uint64_t off = at + i + 17 + (int64_t)disp;
            if (hash == HASH_FRAME_COUNT) check = off;
            if (hash == HASH_ITEM_COUNT) count = off;
            if (hash == HASH_PLAYING) playing = off;
            if (hash == 0xBF7C780731AADBF8ULL) cine = off;       // IS_CINEMATIC_CAM_RENDERING
            if (hash == 0x7964097FCE4C244BULL) control = off;    // IS_PLAYER_CONTROL_ON
            if (hash == 0xF5472C80DF2FF847ULL) faded = off;      // IS_SCREEN_FADED_OUT
        }
        if (check && count && playing && cine && control && faded) break;
    }
    items_log("scan found check/count", check, count);
    items_log("scan found anim/cine", playing, cine);
    items_log("scan found control/fade", control, faded);
    if (check != OFF_GET_FRAME_COUNT) return;    // scan cannot be trusted
    g_off_item_count = count;
    g_off_playing = playing;
    g_off_cine = cine;
    g_off_control = control;
    g_off_faded = faded;
}

static uint32_t joaat(const char *s) {
    uint32_t h = 0;
    for (; *s; s++) {
        char c = *s >= 'A' && *s <= 'Z' ? *s + 32 : *s;
        h += (uint8_t)c;
        h += h << 10;
        h ^= h >> 6;
    }
    h += h << 3;
    h ^= h >> 11;
    h += h << 15;
    return h;
}

// returns the item that was just used up, or 0. checks a few items per frame.
const FoodItem *items_poll(uint64_t ped) {
    static uint64_t last_ped;
    static int count[FOOD_COUNT];
    static uint32_t hash[FOOD_COUNT];
    static int next, ready;
    if (!g_off_item_count) return 0;
    if (ped != last_ped) {                  // new game or loaded save
        last_ped = ped;
        for (int i = 0; i < FOOD_COUNT; i++) { count[i] = -1; hash[i] = joaat(FOOD[i].name); }
        next = 0;
        ready = 1;
        items_log("item check start", ped, 0);
    }
    if (!ready) return 0;
    const FoodItem *used = 0;
    for (int k = 0; k < PER_FRAME && !used; k++) {
        int i = next;
        next = (next + 1) % FOOD_COUNT;
        uint64_t a[3] = { PLAYER_INVENTORY, hash[i], 0 };
        int n = (int)nat_call(g_base, g_off_item_count, a, 3);
        if (count[i] >= 0 && n == count[i] - 1) used = &FOOD[i];   // bulk sell/craft is ignored
        count[i] = n;
    }
    return used;
}
