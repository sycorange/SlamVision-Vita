#include "mp4fix.h"
#include <string.h>

int mp4_find_avc(const uint8_t *buf, uint32_t n, AvcInfo *out) {
    memset(out, 0, sizeof(*out));
    for (uint32_t i = 4; i + 16 < n; i++) {
        if (buf[i] != 'a' || buf[i + 1] != 'v' || buf[i + 2] != 'c' || buf[i + 3] != 'C') continue;
        uint32_t box = ((uint32_t)buf[i - 4] << 24) | (buf[i - 3] << 16) | (buf[i - 2] << 8) | buf[i - 1];
        if (box < 15 || box > 4096 || buf[i + 4] != 1) continue;  // configurationVersion must be 1
        out->profile = buf[i + 5];
        out->level = buf[i + 7];
        out->level_off[out->n_off++] = i + 7;
        int nsps = buf[i + 9] & 0x1F;
        uint32_t sps_len = ((uint32_t)buf[i + 10] << 8) | buf[i + 11];
        // SPS: NAL header (type 7), profile_idc, constraint flags, level_idc
        if (nsps >= 1 && sps_len >= 4 && (buf[i + 12] & 0x1F) == 7 && buf[i + 13] == out->profile &&
            buf[i + 15] == out->level)
            out->level_off[out->n_off++] = i + 15;
        return 1;
    }
    return 0;
}
