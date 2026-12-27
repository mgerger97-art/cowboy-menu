// finds two extra natives in memory and watches the satchel for eaten items
#include <orbis/libkernel.h>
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

// same pattern offsets.h was built from: mov rcx,<hash> ; lea rdx,[rip+disp]
void items_resolve(void) {
    OrbisKernelVirtualQueryInfo info;
    memset(&info, 0, sizeof info);
    if (sceKernelVirtualQuery((void *)(g_base + OFF_GET_FRAME_COUNT), 0, &info, sizeof info) != 0) return;
    const uint8_t *p = (const uint8_t *)info.start_addr;
    const uint8_t *end = (const uint8_t *)info.end_addr - 17;
    uint64_t check = 0, count = 0, playing = 0;
    for (; p < end; p++) {
        if (p[0] != 0x48 || p[1] != 0xB9 || p[10] != 0x48 || p[11] != 0x8D || p[12] != 0x15) continue;
        uint64_t hash;
        int32_t disp;
        memcpy(&hash, p + 2, 8);
        memcpy(&disp, p + 13, 4);
        uint64_t off = (uint64_t)(p + 17 + disp) - g_base;
        if (hash == HASH_FRAME_COUNT) check = off;
        if (hash == HASH_ITEM_COUNT) count = off;
        if (hash == HASH_PLAYING) playing = off;
    }
    if (check != OFF_GET_FRAME_COUNT) return;    // scan cannot be trusted
    g_off_item_count = count;
    g_off_playing = playing;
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
