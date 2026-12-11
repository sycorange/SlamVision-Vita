// Finds the H.264 settings in an MP4 header (the avcC box).
#ifndef MP4FIX_H
#define MP4FIX_H
#include <stdint.h>

typedef struct {
    int profile, level, ref_frames_known;
    uint32_t level_off[2];  // file offsets of the two level bytes (avcC and SPS)
    int n_off;
} AvcInfo;

// buf holds the first n bytes of the file. Returns 1 if an avcC box was found.
int mp4_find_avc(const uint8_t *buf, uint32_t n, AvcInfo *out);

#endif
