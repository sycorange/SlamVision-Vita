// Reads an MP4 file's index (the 'moov' box) far enough to say where in the
// file the video for a given time is stored. Platform-free.
#ifndef MP4INDEX_H
#define MP4INDEX_H
#include <stdint.h>

// moov: the complete box, header included. Finds the video keyframe at or
// before t_ms. Returns 1 and fills the file position and the keyframe's own
// time; 0 when the tables are missing or damaged.
int mp4_keyframe_pos(const uint8_t *moov, uint32_t n, uint64_t t_ms, uint64_t *pos, uint64_t *key_ms);

#endif
