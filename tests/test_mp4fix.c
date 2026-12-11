#include "mp4fix.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
int main(void) {
    uint8_t f[2048]; memset(f, 0x55, sizeof f);
    // decoy text "avcC" with a nonsense size in front
    memcpy(f + 100, "avcC", 4);
    // real box at 700: size 0x30, 'avcC', ver 1, profile 100, compat 0, level 42, 0xFF, 0xE1, spsLen 0x0019, SPS 67 64 00 2A
    uint8_t box[] = {0,0,0,0x30,'a','v','c','C',1,100,0,42,0xFF,0xE1,0,0x19,0x67,100,0,42,0xAC};
    memcpy(f + 700, box, sizeof box);
    AvcInfo a;
    assert(mp4_find_avc(f, sizeof f, &a) == 1);
    printf("profile %d level %d offs %u %u (n=%d)\n", a.profile, a.level, a.level_off[0], a.level_off[1], a.n_off);
    assert(a.profile == 100 && a.level == 42 && a.n_off == 2 && a.level_off[0] == 711 && a.level_off[1] == 719);
    assert(f[a.level_off[0]] == 42 && f[a.level_off[1]] == 42);
    memset(f, 0, sizeof f);
    assert(mp4_find_avc(f, sizeof f, &a) == 0);
    puts("mp4fix tests passed");
    return 0;
}
