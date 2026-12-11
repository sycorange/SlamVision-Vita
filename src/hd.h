// 1080p playback unlock for SceAvPlayer, ported from ReAvPlayer
// (https://github.com/SonicMastr/ReAvPlayer, MIT, Jaylon Gowie; reverse
// engineering by GrapheneCt). Installed only while a heavy video plays.
#include <stdint.h>
#ifndef HD_H
#define HD_H

// Hooks SceAvcodecUser and patches SceAvPlayer's size limit. Call after the
// AvPlayer module is loaded and before sceAvPlayerInit. Returns 1 if active.
int hd_enable(void);
// Puts the decoder hooks in (they pass calls through outside 1080p mode); call once after the
// AvPlayer module is loaded. hd_uninstall takes them out again: call when the app exits.
int hd_install(void);
void hd_uninstall(void);
// Releases every hook and patch. Safe to call when not enabled.
void hd_disable(void);
int hd_active(void);
unsigned hd_decode_calls(void);
unsigned hd_decode_errors(void);
void hd_stats(char *out, int n);
void hd_trace_dump(void);
void hd_log_stats(void);
void hd_log_brief(void);
void hd_set_limit(int n);
void hd_quiesce(int on);                                    // 1: playback is stopping, no more stand-in pictures
void hd_frame_region(void *base, uint32_t size, int alive);  // frame memory handed to / taken back from the player
unsigned hd_resyncs(void);

#endif
