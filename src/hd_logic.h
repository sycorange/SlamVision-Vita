// The pacing logic behind SlamVision's HD decode hook, free of Vita headers so
// it can be tested on a PC against a simulated decoder.
//
// It stands in for the video player's "decode" call and keeps that call's
// contract. The HD decoder's feed call returns at once and the decoding runs
// in the background; pictures come out two units late (reordering).
//  - A unit with data is fed. If the decoder is busy (input full, or no free
//    picture slot), a picture is collected and the unit offered again; if that
//    doesn't help within a few ms the caller gets HD_ES_FULL and must offer
//    the same unit again.
//  - After a unit is accepted, a ready picture is collected. Only when `limit`
//    or more units are in flight does it wait (up to 90 ms) for one. At 3 (the
//    default, as v15/v16) every unit is waited for, so the decoder sits idle
//    while the player prepares the next unit (22 pictures a second on the
//    device, 30 needed). At 4 one unit is always decoding while the player
//    works; the app switches to that only once playback is steady (v17 used 4
//    from the first unit and the Vita went down without a crash report).
//  - A call with no data only collects a picture.
// At most one picture goes back per call.
//
// Stand-in pictures (v20). The player keeps at most three units in the decoder
// without a picture back, then only polls with empty calls. The normal decoder
// always answers by the third unit (it goes by num_reorder_frames). The HD
// decoder hands pictures out by how full its picture buffer is and skips over
// reference pictures, so after a jump or a keyframe, three reference pictures
// in a row (I P B-ref) give nothing, the player waits for a picture and the
// decoder for a fourth unit: the freeze in the v15 and v19 logs. The way out
// is to hand the player one stand-in picture (a repeat of the last one, made
// by the platform's `fake` call) so it feeds the next unit:
//  - after each of the first HD_SEG_STANDINS units of a new segment (a jump) that
//    brings no picture, so the player's count stays below the decoder's from the
//    start (one covers a decoder that needs four units; with two a unit is
//    always waiting in the decoder while a picture is collected);
//  - when a unit was fed, the limit was reached and 90 ms brought nothing;
//  - when the player has polled with empty calls for HD_STALL_MS with nothing.
// At most HD_FAKE_CHAIN_MAX in a row without a real picture between, and after
// the first of a row only once another unit has been fed.
// The same count decides the speed. v20 on the device: the player takes no
// time between calls; each unit cost 40 ms inside the call (33 waiting for
// its picture, 6.6 collecting it), 22-25 pictures a second. With `limit` high
// the call returns without waiting; the stand-ins at the start of a segment
// leave the player room to feed ahead, so the decoder works on the next unit
// while a picture is collected.
#ifndef HD_LOGIC_H
#define HD_LOGIC_H

#define HD_ES_FULL 0x8062000Au       // decoder busy: the same unit must be given again
#define HD_NO_PIC_MEM 0x80620003u    // "out of memory": no free picture slot, also a kind of busy
#define HD_SOFT_INVALID 0x8062000Du  // "invalid stream" on a unit that still decodes

typedef struct {
    int (*feed)(void *call);                      // offers the current unit; decoder result
    int (*collect)(void *call, unsigned *n_out);  // takes one picture into the caller's slot
    void (*sleep_1ms)(void *call);
    int (*fake)(void *call);                      // puts a stand-in picture in the caller's slot; 1 if it did (may be 0/NULL)
} HdOps;

typedef struct { unsigned call, size, empties; int first, last; unsigned short waited; unsigned char got, flight, slots; } HdTrace;
#define HD_TRACE_MAX 70
#define HD_LIMIT_DEFAULT 3
#define HD_LIMIT_FAST 6      // the call does not wait for pictures; the player's own count sets the pace
#define HD_STALL_MS 120
#define HD_FAKE_CHAIN_MAX 3
#define HD_SEG_STANDINS 2   // owed at the start of each segment

typedef struct {
    HdOps ops;
    unsigned calls, fed, pictures, busy_waits, handed_back, paced, resync, empties, errors, empties_since;
    unsigned no_slot;  // calls where the player gave no picture slot to fill
    unsigned fakes, fake_chain, fed_at_fake, empty_wait, fed_since_pic, segments;
    int want_fake;     // stand-ins owed since the segment began (kept until they can be given)
    unsigned seg_fakes;
    int in_flight;  // units fed whose pictures have not come out yet
    int limit;      // units in flight at which a call waits for a picture (0 = HD_LIMIT_DEFAULT)
    HdTrace trace[HD_TRACE_MAX];
    volatile int trace_n;
} HdState;

// Reference pictures to give the decoder for a w x h stream: what level 4.x
// allows at that size (32768 macroblocks: 4 at 1080p, 9 at 720p), never fewer
// than the player asked for, at most 16.
unsigned hd_ref_frames(unsigned w, unsigned h, unsigned asked);

void hd_state_reset(HdState *s);  // keeps ops and limit
// Does this unit hold a picture no other picture refers to? 1 yes, 0 no, -1 can't tell.
// *annexb is set to 1 for start-code units, 0 for length-prefixed ones.
int hd_au_nonref(const unsigned char *p, unsigned n, int *annexb);
// slots: how many picture slots the player offered with this call (0 = none).
// new_segment: this unit is the first after a jump (its time is far from the last one's).
// A stand-in picture counts as "picture 2" in the trace.
int hd_decode_step(HdState *s, void *call, int has_data, unsigned size, unsigned slots, int new_segment);

#endif
