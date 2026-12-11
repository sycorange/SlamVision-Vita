// SlamVision for PS Vita (personal client): tune a channel, join the current
// match at its live position, play it with the Vita's hardware video decoder.

#include <psp2/audioout.h>
#include <psp2/avplayer.h>
#include <psp2/ctrl.h>
#include <psp2/gxm.h>
#include <psp2/io/dirent.h>
#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/sysmem.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/net/net.h>
#include <psp2/net/netctl.h>
#include <psp2/power.h>
#include <psp2/rtc.h>
#include <psp2/shellutil.h>
#include <psp2/sysmodule.h>

#include <malloc.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vita2d.h>

#include "api.h"
#include "hd.h"
#include "bars.h"
#include "intro.h"
#include "mp4fix.h"
#include "mp4index.h"
#include "net.h"
#include "stream.h"

#define APP_VERSION "v37 (PS button locked while the app runs: START quits)"
#define DATA_DIR "ux0:data/SlamVision"
#define LOG_PATH DATA_DIR "/log.txt"
#define LAST_PATH DATA_DIR "/last_channel.txt"
#define SETTINGS_PATH DATA_DIR "/picture_mode.txt"
#define FAST_PATH DATA_DIR "/hd_fast.txt"
#define DEFAULT_CHANNEL "year-1999"

#define SCREEN_W 960
#define SCREEN_H 544
#define VIDEO_BUFFERS 6
#define PHYCONT_ALIGN (1024 * 1024)
#define ALIGN(x, a) (((x) + ((a) - 1)) & ~((a) - 1))

#define COL_BG RGBA8(10, 14, 24, 255)
#define COL_PANEL RGBA8(10, 14, 24, 215)
#define COL_YELLOW RGBA8(255, 204, 0, 255)
#define COL_TEXT RGBA8(236, 238, 245, 255)
#define COL_DIM RGBA8(150, 158, 182, 255)
#define COL_RED RGBA8(235, 60, 60, 255)

/* ---------- logging ---------- */

static SceUID log_fd = -1;
static SceKernelLwMutexWork log_lock;

static volatile int log_hold = 0;
/* The full test logging (decoder timing every 5 s, every memory request, the
   first 70 units of each video) is written only when the file verbose.txt
   exists in the app's data folder. */
static int log_verbose = 0;
int log_is_verbose(void) { return log_verbose; }
void logf_(const char *fmt, ...) {
    char buf[1024];
    // every line starts with the seconds since the app started
    uint64_t ms = sceKernelGetProcessTimeWide() / 1000;
    int p = snprintf(buf, 16, "%4u.%03u ", (unsigned)(ms / 1000), (unsigned)(ms % 1000));
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf + p, sizeof(buf) - 2 - p, fmt, ap);
    va_end(ap);
    if (n < 0) return;
    n += p;
    if (n > (int)sizeof(buf) - 2) n = sizeof(buf) - 2;
    buf[n++] = '\n';
    sceKernelLockLwMutex(&log_lock, 1, NULL);
    if (log_fd >= 0) {
        sceIoWrite(log_fd, buf, n);
        // written through to the card at once: v17 took the Vita down and the end of its log was missing
        if (!log_hold) sceIoSyncByFd(log_fd, 0);
    }
    sceKernelUnlockLwMutex(&log_lock, 1);
}
/* For a burst of lines (a trace dump): one write-through at the end. */
static void log_burst(int on) {
    log_hold = on;
    if (!on) {
        sceKernelLockLwMutex(&log_lock, 1, NULL);
        if (log_fd >= 0) sceIoSyncByFd(log_fd, 0);
        sceKernelUnlockLwMutex(&log_lock, 1);
    }
}

static uint64_t now_ms(void) { return sceKernelGetProcessTimeWide() / 1000; }

/* ---------- state ---------- */

enum { ST_IDLE, ST_TUNING, ST_PLAYING, ST_ERROR };

static Channel *channels = NULL;
static int nchannels = 0;
static int cur_ch = 0;
/* Black bars at the sides that are part of the video itself (a 4:3 show stored
   in a widescreen file, as on the 1080p channels): found from the pictures, so
   Stretch and Zoom can work on the show instead of on the whole frame. What was
   found is kept per channel until the app closes, so a second visit starts right. */
static Bars bars;
static unsigned bars_tick = 0;
#define BARS_MEMO 256
static short bars_memo_l[BARS_MEMO], bars_memo_r[BARS_MEMO];
static volatile int state = ST_IDLE;
static char status_text[256] = "";
static NowPlaying now_playing;
static volatile int now_valid = 0;     // now_playing belongs to the channel being tuned
static uint64_t now_fetched_at = 0;
/* Channel change: snow and a green channel number as on an old cable box, then
   the arena with a board saying what is on, until the picture is ready. */
static int tune_cover = 0;             // 1 = that screen hides the picture
static uint64_t tune_cover_t0 = 0, reveal_at = 0, first_pic_at = 0;

static Stream *stream = NULL;
static Stream *volatile old_stream = NULL;  // closed by the next tune thread (or at exit)
static SceAvPlayerHandle player = 0;
static int player_valid = 0;  // the handle is a pointer, so it can look negative
static volatile int player_ok = 0;
static SceKernelLwMutexWork player_lock;  // guards player for the audio thread

static uint64_t jump_target_ms = 0;
/* 1 = the target is a fixed keyframe chosen when the tune began (the one the downloads were
   aimed at); 0 = the target moves with the clock. v31 aimed the downloads at "now" and then
   jumped to "now" as it was 4 to 9 s later: the blocks fetched meanwhile lay behind the
   landing point, so every tune still waited after the jump and then again for a reserve.
   Being a few seconds off the channel's schedule is not visible; waiting is. */
static int jump_fixed = 0;
static int jump_tries = 0;
static int got_frame = 0;
static uint64_t tuned_at = 0;
static uint64_t overlay_until = 0;
static volatile int quitting = 0;
static int playing_heavy = 0;
static uint64_t retune_at = 0;      // when an unplayable program ends, tune again
static int force_play = 0;          // X on a "too heavy" message: try anyway
#define MAX_KBPS 4500               // above this: 1080p mode + parallel downloads
#define HD_MAX_KBPS 12000           // above this even 1080p mode won't keep up

/* ---------- AvPlayer callbacks ---------- */

static void log_free_memory(const char *when) {
    SceKernelFreeMemorySizeInfo fi;
    memset(&fi, 0, sizeof(fi));
    fi.size = sizeof(fi);
    int r = sceKernelGetFreeMemorySize(&fi);
    logf_("mem: %s: free main %d KB, video RAM %d KB, phycont %d KB (0x%08X)", when, fi.size_user / 1024,
          fi.size_cdram / 1024, fi.size_phycont / 1024, r);
}

static void net_stats(char *out, int n) {
    SceNetStatisticsInfo si;
    memset(&si, 0, sizeof(si));
    int r = sceNetGetStatisticsInfo(&si, 0);
    if (r < 0) snprintf(out, n, "netmem ? (0x%08X)", r);
    else snprintf(out, n, "netmem kernel %d KB free (min %d), app %d KB free (min %d)", si.kernel_mem_free_size / 1024,
                  si.kernel_mem_free_min / 1024, si.libnet_mem_free_size / 1024, si.libnet_mem_free_min / 1024);
}

static int av_alloc_logs = 0;  // reset per tune; logs the first few requests

static void *av_alloc(void *p, uint32_t align, uint32_t size) {
    (void)p;
    void *r = memalign(align, size);
    if (!r || (playing_heavy && size >= 1024 * 1024 && av_alloc_logs++ < 12))
        if (log_verbose || !r) logf_("av: alloc %u bytes (align %u) -> %s", size, align, r ? "ok" : "FAILED");
    return r;
}
static void av_free(void *p, void *ptr) {
    (void)p;
    free(ptr);
}

static void *gpu_block(SceKernelMemBlockType type, uint32_t min_align, uint32_t align, uint32_t size, SceUID *uid) {
    if (align < min_align) align = min_align;
    size = ALIGN(size, align);
    if (type == SCE_KERNEL_MEMBLOCK_TYPE_USER_MAIN_PHYCONT_NC_RW) {
        *uid = sceKernelAllocMemBlock("av_frame", type, size, NULL);
    } else {
        SceKernelAllocMemBlockOpt opt;
        memset(&opt, 0, sizeof(opt));
        opt.size = sizeof(opt);
        opt.attr = SCE_KERNEL_ALLOC_MEMBLOCK_ATTR_HAS_ALIGNMENT;
        opt.alignment = align;
        *uid = sceKernelAllocMemBlock("av_frame", type, size, &opt);
    }
    if (*uid < 0) return NULL;
    void *base = NULL;
    sceKernelGetMemBlockBase(*uid, &base);
    int mr = sceGxmMapMemory(base, size, SCE_GXM_MEMORY_ATTRIB_READ | SCE_GXM_MEMORY_ATTRIB_WRITE);
    if (mr < 0) logf_("av: gxm map of %u bytes failed 0x%08X", size, mr);
    return base;
}

/* Frame memory. 1080p videos use video RAM, as Vita-Media-Player does: the
   decoder wants 26 MB in one piece and the phycont pool can't supply that. */
static void *av_alloc_gpu(void *p, uint32_t align, uint32_t size) {
    (void)p;
    SceUID uid = -1, uid2 = -1;
    void *base;
    const char *where;
    if (playing_heavy) {
        where = "video RAM";
        base = gpu_block(SCE_KERNEL_MEMBLOCK_TYPE_USER_CDRAM_RW, 256 * 1024, align, size, &uid);
        if (!base) { where = "phycont (fallback)"; base = gpu_block(SCE_KERNEL_MEMBLOCK_TYPE_USER_MAIN_PHYCONT_NC_RW, PHYCONT_ALIGN, align, size, &uid2); }
    } else {
        where = "phycont";
        base = gpu_block(SCE_KERNEL_MEMBLOCK_TYPE_USER_MAIN_PHYCONT_NC_RW, PHYCONT_ALIGN, align, size, &uid);
        if (!base) { where = "video RAM (fallback)"; base = gpu_block(SCE_KERNEL_MEMBLOCK_TYPE_USER_CDRAM_RW, 256 * 1024, align, size, &uid2); }
    }
    if (!base || (playing_heavy && log_verbose))
        logf_("av: frame memory %u bytes (align %u) from %s -> %s (0x%08X 0x%08X)", size, align, where,
              base ? "ok" : "FAILED", uid, uid2);
    if (!base) log_free_memory("after failed frame alloc");
    if (base) hd_frame_region(base, size, 1);
    return base;
}
static void av_free_gpu(void *p, void *addr) {
    (void)p;
    hd_frame_region(addr, 0, 0);
    vita2d_wait_rendering_done();
    SceUID blk = sceKernelFindMemBlockByAddr(addr, 0);
    sceGxmUnmapMemory(addr);
    sceKernelFreeMemBlock(blk);
}

/* Bytes to overwrite as the video player reads the file (see the level fix). */
static uint64_t patch_off[2];
static uint8_t patch_val;
static int n_patch = 0;

static int file_open(void *p, const char *name) {
    (void)p;
    logf_("av: open %s", name);
    return stream ? 0 : -1;
}
static int file_close(void *p) {
    (void)p;
    return 0;
}
/* While playback is being stopped, a read cut short by the stop answers with
   zeros instead of an error. v21 crashed inside the player's MP4 reader while
   closing, with the player's reading thread already gone: it had been waiting
   for data on a slow connection when the stop made its read fail. */
static volatile int stopping_reads = 0;
/* The start of the video file through the end of its index, held in memory while
   the video plays: the app reads it first (from the network, or from the copy on
   the memory card) and the player is then served from here. */
static uint8_t *volatile head_buf = NULL;
static uint64_t head_pos = 0;
static uint32_t head_len = 0;
static int file_read(void *p, uint8_t *buf, uint64_t pos, uint32_t len) {
    (void)p;
    Stream *s = stream;
    if (!s) return -1;
    uint32_t done = 0;
    uint8_t *hb = head_buf;
    if (hb && pos >= head_pos && pos < head_pos + head_len) {
        uint64_t left = head_pos + head_len - pos;
        done = left < len ? (uint32_t)left : len;
        memcpy(buf, hb + (pos - head_pos), done);
    }
    int r = (int)done;
    if (done < len) {
        int r2 = stream_read(s, buf + done, pos + done, len - done);
        if (r2 >= 0) r = (int)done + r2;
        else if (!done) r = r2;
    }
    if (r < 0 && stopping_reads) {
        memset(buf, 0, len);
        return (int)len;
    }
    for (int i = 0; i < n_patch && r > 0; i++)
        if (patch_off[i] >= pos && patch_off[i] < pos + (uint64_t)r) buf[patch_off[i] - pos] = patch_val;
    return r;
}
static uint64_t file_size(void *p) {
    (void)p;
    return stream ? stream_size(stream) : 0;
}
/* Faster 1080p decoding (one unit kept queued in the decoder) is switched on
   only once playback is steady, and a marker file records the attempt: if the
   Vita goes down while it is on, the next start finds "try" and stays in the
   slower mode. Delete hd_fast.txt to allow another attempt. */
static int fast_on = 0, fast_confirmed = 0;
static uint64_t steady_since = 0;
static void fast_write(const char *s) { (void)s; }  // (v18-v20 kept a marker file; a normal close left it set and v20 never sped up)
static void fast_load(void) { sceIoRemove(FAST_PATH); }
static void fast_stop(void) {  // playback ends normally: not a crash
    if (fast_on && !fast_confirmed) fast_write("ok");
    fast_on = 0;
    fast_confirmed = 0;
    steady_since = 0;
}

/* 1080p videos are started by hand: the player reports READY, the streams are
   switched on, and the jump to the live point is made before any picture is
   decoded (a jump after decoding began left the HD decoder silent in v15). */
int sceAvPlayerStreamCount(SceAvPlayerHandle h);
int sceAvPlayerEnableStream(SceAvPlayerHandle h, uint32_t stream);
static SceAvPlayerHandle ev_handle = 0;
static volatile int hd_manual_start = 0, hd_ready_flag = 0;
static int hd_started = 0, skip_jump_once = 0;
static uint64_t jump_issued_at = 0, last_frame_ms = 0;
static int jump_landed = 0, rejumps = 0;
/* Reserve before playing: when the first picture from the live point is there,
   the player is paused until a few seconds of video are downloaded ahead (or
   12 s have passed). v25: every pause on a slow mirror came in the first minute
   and a half, before any reserve existed. */
#define PREROLL_BLOCKS 6
#define PREROLL_FAST 3     // enough when the download is clearly faster than the video needs
#define PREROLL_MAX_MS 12000
static uint32_t play_need_kbps = 0;
static int preroll = 0;  // 1 = holding, 2 = done
static uint64_t tune_started_at = 0;
static uint64_t preroll_at = 0;
static volatile unsigned ev_play = 0, ev_buffering = 0;

static void av_event(void *p, int32_t id, int32_t src, void *data) {
    (void)p;
    (void)src;
    (void)data;
    // play (3) and buffering (5) can alternate many times a second: counted, only the first few logged
    if (id == 3) ev_play++;
    if (id == 5) ev_buffering++;
    if ((id != 3 && id != 5) || ev_play + ev_buffering <= 8) logf_("av: event %d", id);
    if (id == 2 && hd_manual_start && !hd_ready_flag) {  // READY
        int n = sceAvPlayerStreamCount(ev_handle);
        for (int i = 0; i < n && i < 8; i++) {
            SceAvPlayerStreamInfo si;
            memset(&si, 0, sizeof(si));
            int gr = sceAvPlayerGetStreamInfo(ev_handle, i, &si);
            int er = (si.type == SCE_AVPLAYER_VIDEO || si.type == SCE_AVPLAYER_AUDIO) ? sceAvPlayerEnableStream(ev_handle, i) : 0;
            logf_("av: stream %d of %d: type %u (info 0x%08X), enable 0x%08X", i, n, (unsigned)si.type, gr, er);
        }
        hd_ready_flag = 1;
    }
}

/* ---------- audio ---------- */

/* Audio: decoded frames go into a small queue; output alternates between two
   buffers, because sceAudioOutOutput keeps reading a buffer after it returns. */
#define AQ_LEN 12
#define AQ_MAX_BYTES (4096 * 2 * 2)
static int16_t aq_pcm[AQ_LEN][AQ_MAX_BYTES / 2];
static int aq_samples[AQ_LEN], aq_rate[AQ_LEN], aq_ch[AQ_LEN];
static int aq_head = 0, aq_count = 0;
static volatile int audio_mute = 0;  // the start-up animation covers the first seconds of a channel
static volatile int audio_generation = 0;  // bumped on every tune, flushes the queue
static volatile uint32_t audio_underruns = 0;

static int audio_thread(SceSize args, void *argp) {
    (void)args;
    (void)argp;
    int grain = 1024, rate = 48000, mode = SCE_AUDIO_OUT_MODE_STEREO;
    // BGM port: MAIN ports only take 48 kHz, and many of these videos are 44.1 kHz
    int port = sceAudioOutOpenPort(SCE_AUDIO_OUT_PORT_TYPE_BGM, grain, rate, mode);
    if (port < 0) {
        logf_("audio: open port failed 0x%08X", port);
        return sceKernelExitDeleteThread(0);
    }
    int vol[2] = {SCE_AUDIO_VOLUME_0DB, SCE_AUDIO_VOLUME_0DB};
    sceAudioOutSetVolume(port, SCE_AUDIO_VOLUME_FLAG_L_CH | SCE_AUDIO_VOLUME_FLAG_R_CH, vol);
    static int16_t out[2][AQ_MAX_BYTES / 2];
    int out_idx = 0, playing = 0, gen = audio_generation;
    while (!quitting) {
        if (gen != audio_generation) {  // new channel: drop old audio
            gen = audio_generation;
            aq_head = aq_count = 0;
            playing = 0;
        }
        // pull every decoded frame that's ready
        sceKernelLockLwMutex(&player_lock, 1, NULL);
        while (aq_count < AQ_LEN && player_ok && sceAvPlayerIsActive(player)) {
            SceAvPlayerFrameInfo f;
            if (!sceAvPlayerGetAudioData(player, &f) || !f.pData) break;
            int ch = f.details.audio.channelCount ? f.details.audio.channelCount : 2;
            uint32_t bytes = f.details.audio.size;
            if (!bytes || bytes > AQ_MAX_BYTES) bytes = 1024 * ch * 2;
            int slot = (aq_head + aq_count) % AQ_LEN;
            memcpy(aq_pcm[slot], f.pData, bytes);
            aq_samples[slot] = bytes / (ch * 2);
            aq_rate[slot] = f.details.audio.sampleRate ? (int)f.details.audio.sampleRate : 48000;
            aq_ch[slot] = ch;
            aq_count++;
        }
        sceKernelUnlockLwMutex(&player_lock, 1);

        if (aq_count == 0) {
            if (playing) audio_underruns++;
            playing = 0;
            sceKernelDelayThread(2000);
            continue;
        }
        if (!playing && aq_count < 3) {  // build a small cushion before (re)starting
            sceKernelDelayThread(2000);
            continue;
        }
        playing = 1;
        int slot = aq_head;
        int samples = aq_samples[slot], sr = aq_rate[slot], ch = aq_ch[slot];
        memcpy(out[out_idx], aq_pcm[slot], samples * ch * 2);
        if (audio_mute) memset(out[out_idx], 0, samples * ch * 2);
        aq_head = (aq_head + 1) % AQ_LEN;
        aq_count--;
        int m = ch == 1 ? SCE_AUDIO_OUT_MODE_MONO : SCE_AUDIO_OUT_MODE_STEREO;
        if (samples != grain || sr != rate || m != mode) {
            int g = samples;
            if (g < 64 || g % 64) g = 1024;
            int r = sceAudioOutSetConfig(port, g, sr, m);
            logf_("audio: %d Hz, %d ch, %d samples per frame (0x%08X)", sr, ch, samples, r);
            grain = samples;
            rate = sr;
            mode = m;
        }
        sceAudioOutOutput(port, out[out_idx]);
        out_idx ^= 1;
    }
    sceAudioOutReleasePort(port);
    return sceKernelExitDeleteThread(0);
}

/* ---------- tuning ---------- */

static void set_status(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(status_text, sizeof(status_text), fmt, ap);
    va_end(ap);
}

static void save_last_channel(void) {
    SceUID fd = sceIoOpen(LAST_PATH, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0777);
    if (fd < 0) return;
    sceIoWrite(fd, channels[cur_ch].id, strlen(channels[cur_ch].id));
    sceIoClose(fd);
}

/* Runs as a pthread: it calls stream_close(), whose pthread_join needs the
   calling thread to be a pthread too (a raw sceKernel thread crashed there). */
/* Where a video really is (archive.org answers its download address with a
   redirect to one of its servers, which took 5 to 16 s in v25) and how big it
   is, remembered for a while so that coming back to a channel skips the asking. */
#define RCACHE_N 8
#define RCACHE_MS (20 * 60 * 1000)
static struct { char url[1024]; char resolved[1024]; uint64_t total, at; char alts[STREAM_ALTS_MAX][API_URL_MAX]; int n_alts; } rcache[RCACHE_N];
static int rcache_next = 0;

static int rcache_get(const char *url, char *resolved, int size, uint64_t *total, char alts[][API_URL_MAX], int *n_alts) {
    for (int i = 0; i < RCACHE_N; i++)
        if (rcache[i].total && !strcmp(rcache[i].url, url) && now_ms() - rcache[i].at < RCACHE_MS) {
            snprintf(resolved, size, "%s", rcache[i].resolved);
            *total = rcache[i].total;
            *n_alts = rcache[i].n_alts;
            for (int k = 0; k < rcache[i].n_alts; k++) strcpy(alts[k], rcache[i].alts[k]);
            return (int)((now_ms() - rcache[i].at) / 1000) + 1;
        }
    return 0;
}

static void rcache_drop(const char *url) {
    for (int i = 0; i < RCACHE_N; i++)
        if (!strcmp(rcache[i].url, url)) rcache[i].total = 0;
}

static void rcache_put(const char *url, const char *resolved, uint64_t total, char alts[][API_URL_MAX], int n_alts) {
    if (strlen(url) >= sizeof(rcache[0].url) || strlen(resolved) >= sizeof(rcache[0].resolved)) return;
    rcache_drop(url);
    int i = rcache_next;
    rcache_next = (rcache_next + 1) % RCACHE_N;
    strcpy(rcache[i].url, url);
    strcpy(rcache[i].resolved, resolved);
    rcache[i].total = total;
    rcache[i].at = now_ms();
    rcache[i].n_alts = n_alts;
    for (int k = 0; k < n_alts; k++) strcpy(rcache[i].alts[k], alts[k]);
}

/* archive.org keeps each file on two or three servers, and its download address
   sends you to one of them without saying how busy it is: in v30 one of the three
   for the Raw 2001 files took 5 s to answer every request and the app was stuck
   with it. The metadata service names the servers, so the app asks them all at
   once and uses the first to answer. The list is kept per item for the session. */
#define ITEMS_N 24
#define SERVERS_PATH DATA_DIR "/servers.txt"
#define SERVERS_DAYS 2   // asked again after this long: archive.org moves things now and then
static struct { char item[64]; char prefix[STREAM_ALTS_MAX][420]; int n, day; } item_servers[ITEMS_N];
static int item_next = 0;

static int today_num(void) {
    SceDateTime t;
    memset(&t, 0, sizeof(t));
    sceRtcGetCurrentClockLocalTime(&t);
    return t.year * 372 + (t.month - 1) * 31 + t.day;
}

// The lists are kept on the memory card too, so a new session does not ask again (1.6 to 2.8 s each in v31).
static void items_save(void) {
    SceUID fd = sceIoOpen(SERVERS_PATH, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0777);
    if (fd < 0) return;
    for (int i = 0; i < ITEMS_N; i++) {
        if (!item_servers[i].item[0] || !item_servers[i].n) continue;
        char line[2048];
        int p = snprintf(line, sizeof(line), "%s\t%d", item_servers[i].item, item_servers[i].day);
        for (int k = 0; k < item_servers[i].n; k++) p += snprintf(line + p, sizeof(line) - p, "\t%s", item_servers[i].prefix[k]);
        p += snprintf(line + p, sizeof(line) - p, "\n");
        sceIoWrite(fd, line, p);
    }
    sceIoClose(fd);
}

static void items_load(void) {
    SceUID fd = sceIoOpen(SERVERS_PATH, SCE_O_RDONLY, 0);
    if (fd < 0) return;
    static char buf[ITEMS_N * 2048];
    int n = sceIoRead(fd, buf, sizeof(buf) - 1);
    sceIoClose(fd);
    if (n <= 0) return;
    buf[n] = 0;
    int e = 0;
    char *save1 = NULL;
    for (char *line = strtok_r(buf, "\n", &save1); line && e < ITEMS_N; line = strtok_r(NULL, "\n", &save1)) {
        char *save2 = NULL, *item = strtok_r(line, "\t", &save2), *day = strtok_r(NULL, "\t", &save2);
        if (!item || !day || strlen(item) >= sizeof(item_servers[0].item)) continue;
        int k = 0;
        for (char *pre = strtok_r(NULL, "\t", &save2); pre && k < STREAM_ALTS_MAX; pre = strtok_r(NULL, "\t", &save2)) {
            const char *slash = strncmp(pre, "https://", 8) ? NULL : strchr(pre + 8, '/');
            // only addresses on archive.org's own servers are taken from the file
            if (!slash || slash - pre < 20 || strncmp(slash - 12, ".archive.org", 12) || strlen(pre) >= sizeof(item_servers[0].prefix[0])) continue;
            strcpy(item_servers[e].prefix[k++], pre);
        }
        if (!k) continue;
        strcpy(item_servers[e].item, item);
        item_servers[e].day = atoi(day);
        item_servers[e].n = k;
        e++;
    }
    item_next = e % ITEMS_N;
    logf_("tune: server lists for %d archive.org items read from the memory card", e);
}

static void item_forget(const char *item) {
    for (int i = 0; i < ITEMS_N; i++)
        if (!strcmp(item_servers[i].item, item)) item_servers[i].item[0] = 0;
    items_save();
}

static int archive_candidates(const char *url, char cands[][API_URL_MAX], char *item_out, int item_size) {
    char item[64];
    const char *path = NULL;
    item_out[0] = 0;
    if (!api_archive_split(url, item, sizeof(item), &path)) return 0;
    snprintf(item_out, item_size, "%s", item);
    for (int i = 0; i < ITEMS_N; i++)
        if (item_servers[i].n && !strcmp(item_servers[i].item, item) && today_num() - item_servers[i].day >= 0 &&
            today_num() - item_servers[i].day <= SERVERS_DAYS) {
            int n = 0;
            for (int k = 0; k < item_servers[i].n; k++)
                if (snprintf(cands[n], API_URL_MAX, "%s/%s", item_servers[i].prefix[k], path) < API_URL_MAX) n++;
            return n;
        }
    uint64_t t0 = now_ms();
    CURL *c = curl_easy_init();  // closed again below: every open connection costs OpenSSL lock objects, which are scarce
    if (!c) return 0;
    for (int i = 0; i < ITEMS_N; i++)  // an out-of-date entry for this item makes way
        if (!strcmp(item_servers[i].item, item)) item_servers[i].item[0] = 0;
    char u[200], dir[256] = "", *body = NULL;
    int n = 0;
    snprintf(u, sizeof(u), "https://archive.org/metadata/%s/alternate_locations", item);
    if (http_get_on(c, u, &body, NULL) == 200 && body) n = api_parse_alt_locations(body, path, cands, 0, STREAM_ALTS_MAX, dir, sizeof(dir));
    free(body);
    body = NULL;
    if (!dir[0]) {
        snprintf(u, sizeof(u), "https://archive.org/metadata/%s/dir", item);
        if (http_get_on(c, u, &body, NULL) == 200 && body) api_parse_dir(body, dir, sizeof(dir));
        free(body);
        body = NULL;
    }
    if (dir[0]) {
        snprintf(u, sizeof(u), "https://archive.org/metadata/%s/workable_servers", item);
        if (http_get_on(c, u, &body, NULL) == 200 && body) n = api_parse_workable(body, dir, path, cands, n, STREAM_ALTS_MAX);
        free(body);
    }
    curl_easy_cleanup(c);
    char hosts[300] = "";
    int e = item_next;
    item_next = (item_next + 1) % ITEMS_N;
    item_servers[e].n = 0;
    snprintf(item_servers[e].item, sizeof(item_servers[e].item), "%s", item);
    size_t plen = strlen(path);
    for (int k = 0; k < n; k++) {
        size_t ul = strlen(cands[k]);
        if (ul > plen + 1 && ul - plen - 1 < sizeof(item_servers[e].prefix[0])) {
            memcpy(item_servers[e].prefix[item_servers[e].n], cands[k], ul - plen - 1);
            item_servers[e].prefix[item_servers[e].n][ul - plen - 1] = 0;
            item_servers[e].n++;
        }
        const char *h = cands[k] + 8, *he = strchr(h, '/');
        int room = (int)sizeof(hosts) - (int)strlen(hosts) - 1;
        if (he && room > 3) snprintf(hosts + strlen(hosts), room, "%s%.*s", k ? ", " : "", (int)(he - h), h);
    }
    item_servers[e].day = today_num();
    if (!item_servers[e].n) item_servers[e].item[0] = 0;
    else items_save();
    logf_("tune: %d servers hold this file (asked in %llu ms): %s", n, (unsigned long long)(now_ms() - t0), hosts);
    return n;
}

static int reserve_ok(int have) {
    if (have >= PREROLL_BLOCKS) return 1;
    Stream *s = stream;
    return have >= PREROLL_FAST && play_need_kbps && s && (uint64_t)stream_kbps(s) * 10 >= (uint64_t)play_need_kbps * 13;
}

static void *close_thread(void *argp) {
    uint64_t t0 = now_ms();
    stream_close((Stream *)argp);
    logf_("stream: previous video closed in %llu ms", (unsigned long long)(now_ms() - t0));
    return NULL;
}

/* The index of each video seen is kept on the memory card (the eight most recent,
   about 3 to 7 MB each): in v29 downloading it took 7 to 9.5 s of every tune,
   also when coming back to a channel a minute later. */
#define MOOV_MAX (24u * 1024 * 1024)
#define IDX_DIR DATA_DIR "/index"
#define IDX_KEEP 8
#define IDX_MAGIC 0x58495653u  // "SVIX"
typedef struct { uint32_t magic, version; uint64_t total, pos; uint32_t len, url_len; } IdxHeader;

static void idx_path(const char *url, char *out, int n, const char *ext) {
    uint32_t h = 2166136261u;
    for (const char *p = url; *p; p++) h = (h ^ (uint8_t)*p) * 16777619u;
    snprintf(out, n, IDX_DIR "/%08x.%s", (unsigned)h, ext);
}

static int idx_load(const char *url, uint64_t total, uint8_t **out, uint32_t *len, uint64_t *where) {
    char path[128], u[1024];
    idx_path(url, path, sizeof(path), "idx");
    SceUID fd = sceIoOpen(path, SCE_O_RDONLY, 0);
    if (fd < 0) return -1;
    IdxHeader h;
    uint8_t *b = NULL;
    int ok = sceIoRead(fd, &h, sizeof(h)) == (int)sizeof(h) && h.magic == IDX_MAGIC && h.version == 1 && h.total == total &&
             h.len > 16 && h.len <= MOOV_MAX + 65536 && h.url_len == strlen(url) && h.url_len < sizeof(u) &&
             sceIoRead(fd, u, h.url_len) == (int)h.url_len && !memcmp(u, url, h.url_len);
    if (ok) {
        b = malloc(h.len);
        ok = b && sceIoRead(fd, b, h.len) == (int)h.len;
    }
    sceIoClose(fd);
    if (!ok) { free(b); return -1; }
    *out = b;
    *len = h.len;
    *where = h.pos;
    return 0;
}

typedef struct { char url[1024]; uint64_t total, pos; uint32_t len; uint8_t *data; } IdxJob;

static int dt_older(const SceDateTime *a, const SceDateTime *b) {
    if (a->year != b->year) return a->year < b->year;
    if (a->month != b->month) return a->month < b->month;
    if (a->day != b->day) return a->day < b->day;
    if (a->hour != b->hour) return a->hour < b->hour;
    if (a->minute != b->minute) return a->minute < b->minute;
    return a->second < b->second;
}

// Runs on its own thread with its own copy, so the tune does not wait for the card.
static void *idx_save_thread(void *argp) {
    IdxJob *j = argp;
    char tmp[128], path[128];
    uint64_t t0 = now_ms();
    sceIoMkdir(IDX_DIR, 0777);
    idx_path(j->url, tmp, sizeof(tmp), "tmp");
    idx_path(j->url, path, sizeof(path), "idx");
    IdxHeader h = {IDX_MAGIC, 1, j->total, j->pos, j->len, (uint32_t)strlen(j->url)};
    SceUID fd = sceIoOpen(tmp, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0777);
    int ok = fd >= 0;
    if (ok) {
        ok = sceIoWrite(fd, &h, sizeof(h)) == (int)sizeof(h) && sceIoWrite(fd, j->url, h.url_len) == (int)h.url_len;
        for (uint32_t off = 0; ok && off < j->len;) {  // in pieces, so other threads get their turn at the card
            uint32_t n = j->len - off > 256 * 1024 ? 256 * 1024 : j->len - off;
            ok = sceIoWrite(fd, j->data + off, n) == (int)n;
            off += n;
        }
        sceIoClose(fd);
    }
    if (ok) {
        sceIoRemove(path);
        ok = sceIoRename(tmp, path) >= 0;
    }
    if (!ok) sceIoRemove(tmp);
    logf_("index: %s on the memory card (%u KB, %llu ms)", ok ? "saved" : "could NOT be saved", j->len / 1024, (unsigned long long)(now_ms() - t0));
    // keep the newest few
    for (int round = 0; round < 16; round++) {
        SceUID d = sceIoDopen(IDX_DIR);
        if (d < 0) break;
        SceIoDirent e;
        char oldest[300] = "";
        SceDateTime ot;
        int count = 0;
        memset(&ot, 0, sizeof(ot));
        memset(&e, 0, sizeof(e));
        while (sceIoDread(d, &e) > 0) {
            size_t n = strlen(e.d_name);
            if (n < 5 || strcmp(e.d_name + n - 4, ".idx")) continue;
            count++;
            if (!oldest[0] || dt_older(&e.d_stat.st_mtime, &ot)) {
                snprintf(oldest, sizeof(oldest), IDX_DIR "/%s", e.d_name);
                ot = e.d_stat.st_mtime;
            }
        }
        sceIoDclose(d);
        if (count <= IDX_KEEP || !oldest[0]) break;
        sceIoRemove(oldest);
    }
    free(j->data);
    free(j);
    return NULL;
}

static void idx_save(const char *url, uint64_t total, const uint8_t *data, uint32_t len, uint64_t pos) {
    if (strlen(url) >= sizeof(((IdxJob *)0)->url)) return;
    IdxJob *j = malloc(sizeof(IdxJob));
    uint8_t *copy = malloc(len);
    if (!j || !copy) { free(j); free(copy); return; }
    memcpy(copy, data, len);
    strcpy(j->url, url);
    j->total = total;
    j->pos = pos;
    j->len = len;
    j->data = copy;
    pthread_t th;
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, 64 * 1024);
    if (pthread_create(&th, &attr, idx_save_thread, j) == 0) pthread_detach(th);
    else { free(copy); free(j); }
    pthread_attr_destroy(&attr);
}

/* Downloads the video's index (the 'moov' box) through the stream, so that the
   place of the live point in the file is known before the player has started.
   The player reads the same bytes right after, from the stream's memory.
   Returns 0 and a malloc'd copy, -1 when the download failed, -2 when the file
   is not laid out in a way this understands. */
static int load_moov(Stream *s, uint8_t **out, uint32_t *len, uint64_t *where) {
    uint64_t pos = 0, size = stream_size(s);
    for (int i = 0; i < 8 && pos + 16 <= size; i++) {
        uint8_t h[16];
        if (stream_read(s, h, pos, 16) != 16) return -1;
        uint64_t bs = ((uint64_t)h[0] << 24) | (h[1] << 16) | (h[2] << 8) | h[3];
        if (bs == 1) {
            bs = 0;
            for (int k = 8; k < 16; k++) bs = (bs << 8) | h[k];
        } else if (bs == 0) {
            bs = size - pos;
        }
        if (bs < 8 || bs > size - pos) return -2;
        if (!memcmp(h + 4, "moov", 4)) {
            if (bs > MOOV_MAX) return -2;
            // with the index near the start (the usual layout) the few bytes before it come along,
            // so the player's first reads need nothing from the network
            uint64_t from = pos <= 65536 ? 0 : pos;
            uint64_t all = pos + bs - from;
            stream_read_limit(s, pos + bs);
            uint8_t *b = malloc((size_t)all);
            if (!b) return -2;
            uint32_t got = 0;
            while (got < all) {
                uint32_t want = (uint32_t)all - got;
                if (want > 1024 * 1024) want = 1024 * 1024;
                int r = stream_read(s, b + got, from + got, want);
                if (r <= 0) { free(b); return -1; }
                got += (uint32_t)r;
            }
            *out = b;
            *len = (uint32_t)all;
            *where = from;
            return 0;
        }
        pos += bs;
    }
    return -2;
}

static void *tune_thread(void *argp) {
    int idx = (int)(intptr_t)argp;
    Channel *c = &channels[idx];
    n_patch = 0;
    av_alloc_logs = 0;
    // the previous video is closed while the schedule and the new address are fetched
    pthread_t closer;
    int closer_on = 0;
    if (old_stream) {
        Stream *o = old_stream;
        old_stream = NULL;
        if (pthread_create(&closer, NULL, close_thread, o) == 0) closer_on = 1;
        else close_thread(o);
    }
#define JOIN_CLOSER() do { if (closer_on) { pthread_join(closer, NULL); closer_on = 0; } } while (0)
    char url[256];
    snprintf(url, sizeof(url), API_BASE "/channels/%s/now", c->id);
    set_status("Checking what's on...");
    char *body = NULL;
    uint64_t t_fetch = now_ms();
    // one connection to the site kept between tunes: each new one cost about a second of handshake
    static CURL *site = NULL;
    if (!site) {
        site = curl_easy_init();
        if (site) curl_easy_setopt(site, CURLOPT_MAXCONNECTS, 1L);
    }
    long code = site ? http_get_on(site, url, &body, NULL) : http_get(url, &body, NULL);
    NowPlaying np;
    if (code != 200 || !body || api_parse_now(body, &np) != 0) {
        logf_("tune: %s -> http %ld, parse failed", url, code);
        set_status("Couldn't get the schedule for CH %d (error %ld). Press X to retry.", c->number, code);
        free(body);
        JOIN_CLOSER();
        state = ST_ERROR;
        return NULL;
    }
    free(body);
    logf_("tune: CH %d %s: \"%s\" (%s) offset %.0fs of %.0fs", c->number, c->id, np.title, np.episode, np.offset, np.duration);
    logf_("tune: url %s", np.stream_url);
    now_playing = np;
    now_fetched_at = t_fetch;
    now_valid = 1;

    set_status("Connecting to the video...");
    char err[200] = "";
    double left = np.duration - np.offset;
    uint64_t next_ms = now_ms() + (uint64_t)((left > 0 ? left : 0) * 1000) + 3000;
    int mins = (int)(left / 60) + 1;
    char resolved[1024];
    uint64_t total = 0;
    static char cands[STREAM_ALTS_MAX][API_URL_MAX];  // one tune at a time
    int nc = 0;
    int cached = rcache_get(np.stream_url, resolved, sizeof(resolved), &total, cands, &nc);
    Stream *s = NULL;
    int heavy = 0;
    uint32_t kbps = 0;
    uint8_t *moov = NULL;
    uint32_t moov_len = 0;
    uint64_t moov_pos = 0;
    int will_jump = 0, mr = -2, from_card = 0;
    uint64_t fixed_ms = 0;
    for (int attempt = 0; attempt < 2; attempt++) {
        if (cached) {
            logf_("tune: address and size known from %d s ago, not asking again", cached);
        } else {
            char full[2048], item[64];
            int won = -1;
            nc = attempt == 0 ? archive_candidates(np.stream_url, cands, item, sizeof(item)) : 0;
            if (nc > 0) {
                const char *list[STREAM_ALTS_MAX];
                for (int k = 0; k < nc; k++) list[k] = cands[k];
                uint64_t t_race = now_ms();
                won = stream_resolve_race(list, nc, full, sizeof(full), &total, err, sizeof(err));
                if (won >= 0) {
                    logf_("tune: %.40s answered first, %llu ms after asking %d", full + 8, (unsigned long long)(now_ms() - t_race), nc);
                } else {
                    logf_("tune: asking the servers directly failed (%s); using the download address", err);
                    item_forget(item);
                    nc = 0;
                }
            }
            if (won < 0 && stream_resolve(np.stream_url, full, sizeof(full), &total, err, sizeof(err)) != 0) {
                JOIN_CLOSER();
                if (heavy) hd_disable();
                logf_("tune: stream open failed: %s", err);
                if (strstr(err, "answered 403") || strstr(err, "answered 404") || strstr(err, "answered 410"))
                    set_status("This video has been taken down on archive.org. The next program starts in about %d min; I'll tune in then.", mins);
                else
                    set_status("Couldn't open the video: %s. Press X to retry. Next program in about %d min.", err, mins);
                retune_at = next_ms;
                state = ST_ERROR;
                return NULL;
            }
            if (strlen(full) >= sizeof(resolved)) {  // never seen: such an address is used but not remembered
                snprintf(resolved, sizeof(resolved), "%s", np.stream_url);
            } else {
                strcpy(resolved, full);
                rcache_put(np.stream_url, resolved, total, cands, nc);
            }
        }
        JOIN_CLOSER();  // its memory is needed for the new video's cache
        if (attempt == 0 && np.duration > 0) {
            kbps = (uint32_t)(total * 8 / np.duration / 1000);
            logf_("tune: video is about %u kbps", kbps);
            if (kbps > HD_MAX_KBPS && !force_play) {
                logf_("tune: too heavy even for 1080p mode, skipped");
                set_status("This upload is too big for the Vita (about %.1f Mbps). Next program in about %d min; I'll tune in then. X: try anyway.",
                           kbps / 1000.0, mins);
                retune_at = next_ms;
                state = ST_ERROR;
                return NULL;
            }
            if (kbps > MAX_KBPS) {
                set_status("1080p upload (about %.1f Mbps): switching to HD mode...", kbps / 1000.0);
                if (!hd_enable() && !force_play) {
                    set_status("This upload is 1080p (about %.1f Mbps) and HD mode couldn't start on this Vita (details in the log). Next program in about %d min. X: try anyway.",
                               kbps / 1000.0, mins);
                    retune_at = next_ms;
                    state = ST_ERROR;
                    return NULL;
                }
                heavy = 1;
                logf_("tune: HD mode %s, 6 connections", hd_active() ? "on" : "off (forced)");
            }
        }
        s = stream_open_at(np.stream_url, resolved, total, heavy, err, sizeof(err));
        if (!s) {
            if (heavy) hd_disable();
            logf_("tune: stream open failed: %s", err);
            set_status("Couldn't open the video: %s. Press X to retry.", err);
            state = ST_ERROR;
            return NULL;
        }
        if (kbps) stream_set_need(s, kbps);
        if (nc > 1) {
            const char *list[STREAM_ALTS_MAX];
            for (int k = 0; k < nc; k++) list[k] = cands[k];
            stream_set_alternates(s, list, nc);
        }
        if (heavy && attempt == 0) log_free_memory("before 1080p playback");

        // The index first: it says where in the file the live point is, and that
        // part is then fetched while the player gets going (v25: the jump found
        // nothing there and waited 3 to 8 s, then the reserve had to build).
        double live0 = np.offset + (now_ms() - t_fetch) / 1000.0;
        will_jump = np.duration - live0 > 20 && !skip_jump_once;
        if (will_jump) stream_expect_jump(s);
        uint64_t t_idx = now_ms();
        if (idx_load(np.stream_url, total, &moov, &moov_len, &moov_pos) == 0) {
            mr = 0;
            logf_("tune: index of %u KB read from the memory card in %llu ms", moov_len / 1024, (unsigned long long)(now_ms() - t_idx));
            from_card = 1;
            break;
        }
        mr = load_moov(s, &moov, &moov_len, &moov_pos);
        if (mr == 0) {
            logf_("tune: index of %u KB at byte %llu read in %llu ms", moov_len / 1024, (unsigned long long)moov_pos, (unsigned long long)(now_ms() - t_idx));
            idx_save(np.stream_url, total, moov, moov_len, moov_pos);
            break;
        }
        if (mr == -1 && cached && attempt == 0) {  // the remembered server may be gone: ask again
            logf_("tune: the remembered address did not answer; asking archive.org again");
            stream_close(s);
            s = NULL;
            rcache_drop(np.stream_url);
            cached = 0;
            continue;
        }
        logf_("tune: index not read (%s)", mr == -1 ? "the download failed" : "layout not understood");
        break;
    }
    if (heavy) {
        // Level fix: some uploads are labelled with a higher H.264 level than
        // their content needs (this one says 4.2 for plain 1080p30). The label
        // is relaxed to 4.0 as the player reads it; the video data is untouched.
        static uint8_t head[64 * 1024];
        const uint8_t *hb = moov;
        int hn = (int)moov_len;
        uint64_t hpos = moov_pos;
        if (!moov) {
            hn = mr == -1 ? -1 : stream_read(s, head, 0, sizeof(head));
            hb = head;
            hpos = 0;
        }
        AvcInfo ai;
        if (hn > 0 && mp4_find_avc(hb, (uint32_t)hn, &ai)) {
            logf_("tune: H.264 profile %d, level %d.%d", ai.profile, ai.level / 10, ai.level % 10);
            if (ai.level > 40 && ai.n_off > 0) {
                for (int i = 0; i < ai.n_off; i++) patch_off[i] = hpos + ai.level_off[i];
                patch_val = 40;
                n_patch = ai.n_off;
                logf_("tune: level label relaxed to 4.0 (%d bytes)", n_patch);
            }
        } else if (hn <= 0) {
            char ns[160];
            net_stats(ns, sizeof(ns));
            logf_("tune: couldn't download the start of the video; %s", ns);
            stream_close(s);
            hd_disable();
            set_status("The download stalled before the video could start. Press X to retry; if it keeps happening, quit and reopen SlamVision.");
            state = ST_ERROR;
            return NULL;
        } else {
            logf_("tune: no H.264 header found in the first %d bytes", hn);
        }
    }
    if (moov && will_jump) {
        double live1 = np.offset + (now_ms() - t_fetch) / 1000.0;
        uint64_t pos = 0, key_ms = 0;
        // a little ahead of the clock: the player needs a few seconds before it can jump
        if (mp4_keyframe_pos(moov, moov_len, (uint64_t)((live1 + 3.0) * 1000), &pos, &key_ms)) {
            stream_hint(s, pos > 256 * 1024 ? pos - 256 * 1024 : 0);
            fixed_ms = key_ms + 100;  // just past that keyframe, so the player's "nearest keyframe" is this one
            logf_("tune: will join at %.1f s (the schedule is at %.0f s), byte %llu: fetching that while the player starts",
                  key_ms / 1000.0, live1, (unsigned long long)pos);
        } else {
            logf_("tune: could not place the live point from the index; it is fetched after the jump");
        }
    }
    // With the index from the card nothing has been read from the network yet. The downloads are
    // started here, after the live point is known, so that they go there first; the player's own
    // first read comes right after the index.
    if (from_card) stream_start_at(s, moov_pos + moov_len);
    // from here the player is served the index from memory (freed when playback stops)
    head_pos = moov_pos;
    head_len = moov_len;
    head_buf = moov;
    play_need_kbps = kbps;
    playing_heavy = heavy;
    force_play = 0;
    stream = s;

    set_status("Starting the picture...");
    SceAvPlayerInitData init;
    memset(&init, 0, sizeof(init));
    init.memoryReplacement.allocate = av_alloc;
    init.memoryReplacement.deallocate = av_free;
    init.memoryReplacement.allocateTexture = av_alloc_gpu;
    init.memoryReplacement.deallocateTexture = av_free_gpu;
    init.fileReplacement.open = file_open;
    init.fileReplacement.close = file_close;
    init.fileReplacement.readOffset = file_read;
    init.fileReplacement.size = file_size;
    init.eventReplacement.eventCallback = av_event;
    init.basePriority = 0xA0;
    init.numOutputVideoFrameBuffers = VIDEO_BUFFERS;  // 6, same as Vita-Media-Player
    init.autoStart = heavy ? SCE_FALSE : SCE_TRUE;
    hd_ready_flag = 0;
    hd_started = 0;
    hd_manual_start = heavy;
    init.debugLevel = 0;
    stopping_reads = 0;
    SceAvPlayerHandle h = sceAvPlayerInit(&init);
    ev_handle = h;
    logf_("av: init -> 0x%08X", (unsigned)h);
    // The handle is an address (0x8xxxxxxx); real errors are 0x806Axxxx.
    if (h == 0 || ((uint32_t)h & 0xFFFF0000u) == 0x806A0000u) {
        logf_("av: init failed 0x%08X", h);
        hd_disable();
        set_status("The Vita's video player wouldn't start (0x%08X).", h);
        state = ST_ERROR;
        return NULL;
    }
    int r = sceAvPlayerAddSource(h, "slamvision.mp4");
    logf_("av: add source 0x%08X", r);
    if (r < 0) {
        sceAvPlayerClose(h);
        hd_disable();
        set_status("The video player rejected this video (0x%08X).", r);
        state = ST_ERROR;
        return NULL;
    }
    double live = np.offset + (now_ms() - t_fetch) / 1000.0;
    jump_target_ms = (np.duration - live > 20) ? (uint64_t)(live * 1000) : 0;
    jump_fixed = 0;
    if (jump_target_ms && fixed_ms) {
        jump_target_ms = fixed_ms;
        jump_fixed = 1;
    }
    if (skip_jump_once) {
        skip_jump_once = 0;
        jump_target_ms = 0;
        logf_("tune: test run from the start of the video (no jump)");
    }
    if (!jump_target_ms) stream_no_jump(s);
    jump_tries = 0;
    jump_landed = 0;
    preroll = 0;
    rejumps = 0;
    ev_play = ev_buffering = 0;
    jump_issued_at = 0;
    last_frame_ms = 0;
    got_frame = 0;
    tuned_at = now_ms();
    sceKernelLockLwMutex(&player_lock, 1, NULL);
    player = h;
    player_valid = 1;
    player_ok = 1;
    sceKernelUnlockLwMutex(&player_lock, 1);
    overlay_until = 0;  // the board on the channel-change screen has just shown this; TRIANGLE still brings the banner up
    state = ST_PLAYING;
    return NULL;
}

static void stop_playback(void) {
    sceKernelLockLwMutex(&player_lock, 1, NULL);
    player_ok = 0;
    audio_generation++;
    sceKernelUnlockLwMutex(&player_lock, 1);
    stopping_reads = 1;
    if (stream) stream_abort(stream);  // free the player from any read it's waiting on
    hd_quiesce(1);                     // no stand-in pictures into buffers the player is about to free
    if (player_valid) {
        sceAvPlayerStop(player);
        vita2d_wait_rendering_done();
        sceAvPlayerClose(player);
        player = 0;
        player_valid = 0;
    }
    {   // the player is closed: nothing reads the index copy any more
        uint8_t *hb = head_buf;
        head_buf = NULL;
        free(hb);
    }
    hd_disable();  // never leave the decoder hooks in place between videos
    fast_stop();
    playing_heavy = 0;
    if (stream) {
        // the player is closed, so nothing reads it any more; the tune thread
        // finishes closing it so the screen never waits on the network
        old_stream = stream;
        stream = NULL;
    }
    got_frame = 0;
}

static void start_tune(int idx) {
    if (state == ST_TUNING) return;
    stop_playback();
    retune_at = 0;
    cur_ch = idx;
    tune_started_at = now_ms();
    now_valid = 0;
    tune_cover = 1;
    tune_cover_t0 = now_ms();
    reveal_at = 0;
    first_pic_at = 0;
    if (idx >= 0 && idx < BARS_MEMO) bars_preset(&bars, bars_memo_l[idx], bars_memo_r[idx]);
    else bars_reset(&bars);
    bars_tick = 0;
    save_last_channel();
    state = ST_TUNING;
    overlay_until = 0;
    set_status("Tuning...");
    pthread_t th;
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, 512 * 1024);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    int rc = pthread_create(&th, &attr, tune_thread, (void *)(intptr_t)idx);
    pthread_attr_destroy(&attr);
    if (rc != 0) {
        set_status("Couldn't start tuning (%d).", rc);
        state = ST_ERROR;
    }
}

/* ---------- drawing ---------- */

static vita2d_pgf *font;

enum { PIC_FIT, PIC_STRETCH, PIC_ZOOM, PIC_COUNT };
static const char *pic_names[PIC_COUNT] = {"Fit", "Stretch", "Zoom"};
static int pic_mode = PIC_FIT;
static uint64_t toast_until = 0;
static char toast[96];

static int guide_open = 0;
static vita2d_texture frames[VIDEO_BUFFERS];
static int frame_idx = 0, frame_w = 0, frame_h = 0;

static void text(int x, int y, unsigned int col, float scale, const char *s) {
    vita2d_pgf_draw_text(font, x, y, col, scale, s);
}

static void draw_fit_text(int x, int y, int maxw, unsigned int col, float scale, const char *s) {
    char buf[260];
    snprintf(buf, sizeof(buf), "%s", s);
    if (vita2d_pgf_text_width(font, scale, buf) > maxw) {
        size_t n = strlen(buf);
        while (n > 1) {
            buf[--n] = 0;
            while (n && (buf[n] & 0xC0) == 0x80) buf[--n] = 0;  // don't split a UTF-8 character
            char t[264];
            snprintf(t, sizeof(t), "%s...", buf);
            if (vita2d_pgf_text_width(font, scale, t) <= maxw) { snprintf(buf, sizeof(buf), "%s", t); break; }
        }
    }
    text(x, y, col, scale, buf);
}

// Draws text word-wrapped to maxw, up to max_lines lines. Returns the y after the last line.
static int draw_wrapped(int x, int y, int maxw, int line_h, int max_lines, unsigned int col, float scale, const char *s) {
    char line[300];
    const char *p = s;
    int lines = 0;
    while (*p && lines < max_lines) {
        int best = 0, n = 0;
        while (p[n]) {
            int next = n;
            while (p[next] == ' ') next++;
            while (p[next] && p[next] != ' ') next++;
            if (next >= (int)sizeof(line)) break;
            memcpy(line, p, next);
            line[next] = 0;
            if (vita2d_pgf_text_width(font, scale, line) > maxw) break;
            best = next;
            n = next;
            if (!p[n]) break;
        }
        if (best == 0) {  // a single word wider than the line: let draw_fit_text cut it
            draw_fit_text(x, y, maxw, col, scale, p);
            return y + line_h;
        }
        memcpy(line, p, best);
        line[best] = 0;
        if (lines == max_lines - 1 && p[best]) draw_fit_text(x, y, maxw, col, scale, p);
        else text(x, y, col, scale, line);
        p += best;
        while (*p == ' ') p++;
        y += line_h;
        lines++;
    }
    return y;
}

static void draw_channel_banner(void) {
    if (!nchannels) return;
    Channel *c = &channels[cur_ch];
    vita2d_draw_rectangle(0, 0, SCREEN_W, 120, COL_PANEL);
    vita2d_draw_rectangle(0, 120, SCREEN_W, 3, COL_YELLOW);
    char num[16];
    snprintf(num, sizeof(num), "%d", c->number);
    text(24, 62, COL_YELLOW, 2.4f, num);
    text(130, 40, COL_DIM, 0.9f, c->callsign);
    draw_fit_text(130, 72, 800, COL_TEXT, 1.3f, c->name);
    if (state == ST_PLAYING && now_playing.title[0]) {
        char line[300];
        snprintf(line, sizeof(line), "%s  -  %s", now_playing.title, now_playing.episode);
        draw_fit_text(130, 104, 640, COL_TEXT, 1.0f, line);
        if (player_ok && got_frame) {
            uint64_t cur = sceAvPlayerCurrentTime(player) / 1000;
            int left = (int)now_playing.duration - (int)cur;
            if (left < 0) left = 0;
            char t[40];
            snprintf(t, sizeof(t), "%sLIVE  %d:%02d left", playing_heavy ? "HD  " : "", left / 60, left % 60);
            int w = vita2d_pgf_text_width(font, 1.0f, t);
            text(SCREEN_W - 24 - w, 104, COL_RED, 1.0f, t);
        }
    }
    if (state == ST_PLAYING && now_playing.next_title[0]) {
        vita2d_draw_rectangle(0, SCREEN_H - 44, SCREEN_W, 44, COL_PANEL);
        char nx[260];
        snprintf(nx, sizeof(nx), "UP NEXT: %s", now_playing.next_title);
        draw_fit_text(24, SCREEN_H - 14, 900, COL_DIM, 1.0f, nx);
    }
}

/* ---------- program guide ---------- */

#define G_TOP_H 204         // info panel + preview
#define G_BAR_Y 206
#define G_BAR_H 34
#define G_ROWS_Y 242
#define G_ROW_H 44
#define G_ROW_GAP 2
#define G_ROWS 6
#define G_COL_W 150
#define G_GRID_X 152
#define G_GRID_W (SCREEN_W - G_GRID_X - 2)
#define G_SPAN (90 * 60)    // 90 minutes on screen
#define G_STEP (30 * 60)

#define G_HEADER RGBA8(22, 42, 96, 255)
#define G_COLBG RGBA8(150, 182, 220, 255)
#define G_COLTX RGBA8(16, 26, 52, 255)
#define G_SEL RGBA8(255, 236, 140, 255)

static Guide guide;
static int guide_have = 0;
static uint64_t guide_fetched_ms = 0;
static volatile int guide_loading = 0;
static Guide guide_new;
static volatile int guide_new_ready = 0;
static int g_row = 0, g_top = 0;
static double g_cursor = 0, g_win = 0;
static int tz_offset = 0;  // seconds to add to UTC for the Vita's local time

static const unsigned int g_colors[] = {
    RGBA8(30, 56, 118, 255), RGBA8(24, 112, 62, 255), RGBA8(92, 42, 132, 255),
    RGBA8(20, 98, 112, 255), RGBA8(124, 38, 48, 255), RGBA8(70, 70, 140, 255)};

static unsigned int category_color(const char *cat) {
    unsigned h = 5381;
    for (const char *p = cat; *p; p++) h = h * 33 + (unsigned char)*p;
    return g_colors[h % (sizeof(g_colors) / sizeof(g_colors[0]))];
}

static double guide_now(void) {
    return guide.server_time + (now_ms() - guide_fetched_ms) / 1000.0;
}

static void fmt_time(double utc, char *out, int n, int with_ampm) {
    long long t = (long long)utc + tz_offset;
    int mins = (int)(((t % 86400) + 86400) % 86400 / 60);
    int h = mins / 60, m = mins % 60;
    int h12 = h % 12 ? h % 12 : 12;
    if (with_ampm) snprintf(out, n, "%d:%02d%c", h12, m, h < 12 ? 'a' : 'p');
    else snprintf(out, n, "%d:%02d", h12, m);
}

static void *guide_thread(void *argp) {
    (void)argp;
    char *body = NULL;
    uint64_t t0 = now_ms();
    long code = http_get(API_BASE "/guide?hours=3", &body, NULL);
    Guide g;
    memset(&g, 0, sizeof(g));
    int ok = code == 200 && body && api_parse_guide(body, channels, nchannels, &g) == 0;
    logf_("guide: http %ld, %s in %llu ms", code, ok ? "parsed" : "FAILED", (unsigned long long)(now_ms() - t0));
    free(body);
    if (ok) {
        guide_new = g;
        guide_new_ready = 1;
    }
    guide_loading = 0;
    return NULL;
}

static void guide_request(void) {
    if (guide_loading || !nchannels) return;
    guide_loading = 1;
    pthread_t th;
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, 256 * 1024);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    if (pthread_create(&th, &attr, guide_thread, NULL) != 0) guide_loading = 0;
    pthread_attr_destroy(&attr);
}

static void guide_adopt(void) {
    if (!guide_new_ready) return;
    if (guide_have) api_free_guide(&guide);
    guide = guide_new;
    guide_new_ready = 0;
    guide_fetched_ms = now_ms();
    int first = !guide_have;
    guide_have = 1;
    double now = guide_now();
    if (first || g_cursor < now) g_cursor = now;
    if (first || g_win == 0) g_win = (double)((long long)now / G_STEP * G_STEP);
}

static GuideSlot *slot_at(int row, double t) {
    if (!guide_have || row < 0 || row >= guide.nrows) return NULL;
    GuideRow *r = &guide.rows[row];
    for (int i = 0; i < r->nslots; i++)
        if (r->slots[i].start <= t && t < r->slots[i].end) return &r->slots[i];
    return NULL;
}

static void guide_open_now(void) {
    guide_open = 1;
    g_row = cur_ch;
    g_top = cur_ch - 2;
    if (g_top < 0) g_top = 0;
    if (g_top > nchannels - G_ROWS) g_top = nchannels > G_ROWS ? nchannels - G_ROWS : 0;
    if (guide_have) {
        double now = guide_now();
        g_cursor = now;
        g_win = (double)((long long)now / G_STEP * G_STEP);
    }
    if (!guide_have || now_ms() - guide_fetched_ms > 5 * 60 * 1000) guide_request();
}

static void guide_set_row(int r) {
    if (r < 0) r = 0;
    if (r >= nchannels) r = nchannels - 1;
    g_row = r;
    if (g_row < g_top) g_top = g_row;
    if (g_row >= g_top + G_ROWS) g_top = g_row - G_ROWS + 1;
}

static void guide_step_time(int dir) {
    if (!guide_have) return;
    double now = guide_now();
    double min_win = (double)((long long)now / G_STEP * G_STEP);
    GuideSlot *s = slot_at(g_row, g_cursor);
    if (dir > 0) {
        double t = s ? s->end + 0.5 : g_cursor + G_STEP;
        if (t >= guide.window_end) return;
        g_cursor = t;
        while (g_cursor >= g_win + G_SPAN - 60) g_win += G_STEP;
    } else {
        double t = s ? s->start - 0.5 : g_cursor - G_STEP;
        if (t < now) t = now;
        g_cursor = t;
        while (g_cursor < g_win && g_win > min_win) g_win -= G_STEP;
    }
}

static void draw_preview(int x, int y, int w, int h) {
    vita2d_draw_rectangle(x, y, w, h, RGBA8(0, 0, 0, 255));
    if (state == ST_PLAYING && got_frame && frame_w && frame_h) {
        float sx = (float)w / frame_w, sy = (float)h / frame_h;
        float sc = sx < sy ? sx : sy;
        vita2d_draw_texture_scale(&frames[frame_idx], x + (w - frame_w * sc) / 2, y + (h - frame_h * sc) / 2, sc, sc);
    } else if (nchannels) {
        char b[32];
        snprintf(b, sizeof(b), "CH %d", channels[cur_ch].number);
        text(x + 20, y + h / 2, COL_DIM, 1.2f, b);
    }
}

static void draw_guide(void) {
    double now = guide_have ? guide_now() : 0;
    // background
    vita2d_draw_rectangle(0, 0, SCREEN_W, SCREEN_H, RGBA8(12, 20, 44, 255));

    // ---- top: info panel + live preview ----
    int pw = 360, ph = 203, px = SCREEN_W - pw;
    vita2d_draw_rectangle(0, 0, px - 2, G_TOP_H, G_HEADER);
    draw_preview(px, 0, pw, ph);
    text(16, 28, COL_YELLOW, 1.0f, "SLAMVISION LISTINGS");
    if (guide_have) {
        char clock[16];
        fmt_time(now, clock, sizeof(clock), 1);
        int cw = vita2d_pgf_text_width(font, 1.0f, clock);
        text(px - 16 - cw, 28, COL_TEXT, 1.0f, clock);
    }
    vita2d_draw_rectangle(12, 38, px - 26, 2, RGBA8(60, 90, 160, 255));

    Channel *c = nchannels ? &channels[g_row] : NULL;
    GuideSlot *sel = slot_at(g_row, g_cursor);
    if (c) {
        char cl[48];
        snprintf(cl, sizeof(cl), "%d %s", c->number, c->callsign);
        int w = vita2d_pgf_text_width(font, 1.1f, cl);
        text(px - 16 - w, 70, COL_TEXT, 1.1f, cl);
        if (sel) {
            draw_fit_text(16, 70, px - 40 - w, COL_YELLOW, 1.15f, sel->title);
            char a[16], b[16], line[80];
            fmt_time(sel->start, a, sizeof(a), 0);
            fmt_time(sel->end, b, sizeof(b), 1);
            snprintf(line, sizeof(line), "%s-%s", a, b);
            text(16, 100, COL_TEXT, 1.0f, line);
            if (sel->start <= now && now < sel->end) {
                int lw = vita2d_pgf_text_width(font, 1.0f, line);
                int bw = vita2d_pgf_text_width(font, 0.9f, "ON NOW") + 16;
                vita2d_draw_rectangle(28 + lw, 81, bw, 26, COL_RED);
                text(36 + lw, 100, COL_TEXT, 0.9f, "ON NOW");
            }
            if (sel->episode[0]) draw_fit_text(16, 132, px - 40, COL_TEXT, 1.0f, sel->episode);
            draw_fit_text(16, 162, px - 40, COL_DIM, 0.95f, c->name);
            if (c->category[0]) draw_fit_text(16, 190, px - 40, COL_DIM, 0.85f, c->category);
        } else {
            draw_fit_text(16, 100, px - 40, COL_TEXT, 1.0f, c->name);
            text(16, 132, COL_DIM, 0.95f, guide_have ? "No listing for this time" : "Loading listings...");
        }
    }

    // ---- time bar ----
    vita2d_draw_rectangle(0, G_BAR_Y, SCREEN_W, G_BAR_H, G_HEADER);
    text(16, G_BAR_Y + 24, COL_TEXT, 1.0f, "Today");
    if (guide_have) {
        double min_win = (double)((long long)now / G_STEP * G_STEP);
        if (g_win > min_win) vita2d_draw_rectangle(G_COL_W - 26, G_BAR_Y + 10, 12, 14, COL_TEXT);
        for (int k = 0; k < 3; k++) {
            char tb[16];
            fmt_time(g_win + k * G_STEP, tb, sizeof(tb), 1);
            int x = G_GRID_X + k * (G_GRID_W / 3);
            vita2d_draw_rectangle(x, G_BAR_Y + 6, 2, G_BAR_H - 12, RGBA8(90, 120, 190, 255));
            text(x + 12, G_BAR_Y + 24, COL_TEXT, 1.0f, tb);
        }
        if (g_win + G_SPAN < guide.window_end) vita2d_draw_rectangle(SCREEN_W - 18, G_BAR_Y + 10, 12, 14, COL_TEXT);
    }

    // ---- rows ----
    double px_per_s = (double)G_GRID_W / G_SPAN;
    for (int i = 0; i < G_ROWS && g_top + i < nchannels; i++) {
        int row = g_top + i;
        Channel *rc = &channels[row];
        int y = G_ROWS_Y + i * (G_ROW_H + G_ROW_GAP);
        vita2d_draw_rectangle(0, y, G_COL_W, G_ROW_H, row == cur_ch ? COL_YELLOW : G_COLBG);
        char lab[40];
        snprintf(lab, sizeof(lab), "%d %s", rc->number, rc->callsign);
        draw_fit_text(10, y + 29, G_COL_W - 16, G_COLTX, 1.0f, lab);
        unsigned int base = category_color(rc->category);
        if (!guide_have) {
            vita2d_draw_rectangle(G_GRID_X, y, G_GRID_W, G_ROW_H, RGBA8(30, 40, 70, 255));
            continue;
        }
        GuideRow *gr = &guide.rows[row];
        int drew = 0;
        for (int k = 0; k < gr->nslots; k++) {
            GuideSlot *sl = &gr->slots[k];
            double a = sl->start > g_win ? sl->start : g_win;
            double b = sl->end < g_win + G_SPAN ? sl->end : g_win + G_SPAN;
            if (b <= a) continue;
            int x0 = G_GRID_X + (int)((a - g_win) * px_per_s);
            int x1 = G_GRID_X + (int)((b - g_win) * px_per_s);
            int is_sel = (row == g_row && sl == sel);
            vita2d_draw_rectangle(x0, y, (x1 - x0) - 2, G_ROW_H, is_sel ? G_SEL : base);
            if (x1 - x0 > 40)
                draw_fit_text(x0 + 8, y + 29, x1 - x0 - 16, is_sel ? G_COLTX : COL_TEXT, 1.0f, sl->title);
            drew = 1;
        }
        if (!drew) vita2d_draw_rectangle(G_GRID_X, y, G_GRID_W, G_ROW_H, RGBA8(30, 40, 70, 255));
        if (row == g_row && !sel) vita2d_draw_rectangle(G_GRID_X, y + G_ROW_H - 4, G_GRID_W, 4, G_SEL);
    }
    // "now" line
    if (guide_have && now >= g_win && now < g_win + G_SPAN) {
        int nx = G_GRID_X + (int)((now - g_win) * px_per_s);
        vita2d_draw_rectangle(nx, G_ROWS_Y, 2, G_ROWS * (G_ROW_H + G_ROW_GAP), COL_RED);
    }
    text(16, SCREEN_H - 8, COL_DIM, 0.8f,
         "D-PAD: move   L/R: page   X: watch channel   O / SELECT: close   (yellow = channel you're on)");
}

static void show_toast_for(const char *msg, int ms) {
    snprintf(toast, sizeof(toast), "%s", msg);
    toast_until = now_ms() + ms;
}
static void show_toast(const char *msg) { show_toast_for(msg, 2000); }

/* The PS button is locked while the app runs, the way VitaShell locks it during a
   USB connection: leaving through the home screen and closing the app there would
   skip the clean-up of the decoder hooks, and other video apps would then crash
   until the Vita is restarted. START quits properly. */
static int ps_locked = 0, quit_hint_shown = 0;

static void save_pic_mode(void) {
    SceUID fd = sceIoOpen(SETTINGS_PATH, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0777);
    if (fd < 0) return;
    char b[4] = {(char)('0' + pic_mode), 0};
    sceIoWrite(fd, b, 1);
    sceIoClose(fd);
}

static void load_pic_mode(void) {
    SceUID fd = sceIoOpen(SETTINGS_PATH, SCE_O_RDONLY, 0);
    if (fd < 0) return;
    char b[4] = {0};
    sceIoRead(fd, b, 1);
    sceIoClose(fd);
    if (b[0] >= '0' && b[0] < '0' + PIC_COUNT) pic_mode = b[0] - '0';
}

/* Start-up animation (intro.c draws it). It plays while the network starts, the
   channel list loads and the first channel tunes, and goes away when that channel
   has a picture ready, when something fails, or when a button is pressed. */
#define INTRO_OUT_MS 220   // animation to black
#define INTRO_IN_MS 300    // black to the channel
#define INTRO_MAX_MS 45000
static int intro_on = 0;
static uint64_t intro_t0 = 0, intro_end_at = 0;
static vita2d_texture *intro_tex[INTRO_SPRITES];
static volatile int boot_state = 0;  // 1 = channel list loaded, 2 = failed
static int boot_handled = 0;

static void intro_tris(const IntroVtx *v, int n) {
    vita2d_color_vertex *p = vita2d_pool_memalign(n * sizeof(vita2d_color_vertex), sizeof(vita2d_color_vertex));
    if (!p) return;
    for (int i = 0; i < n; i++) {
        p[i].x = v[i].x;
        p[i].y = v[i].y;
        p[i].z = 0.5f;
        p[i].color = v[i].rgba;
    }
    vita2d_draw_array(SCE_GXM_PRIMITIVE_TRIANGLES, p, n);
}

static void intro_sprite(int id, float cx, float cy, float sx, float sy, float alpha) {
    vita2d_texture *tx = intro_tex[id];
    if (!tx || alpha < 0.004f) return;
    float w = vita2d_texture_get_width(tx) * sx, h = vita2d_texture_get_height(tx) * sy;
    if (alpha > 1) alpha = 1;
    vita2d_draw_texture_tint_scale(tx, cx - w / 2, cy - h / 2, sx, sy, RGBA8(255, 255, 255, (int)(alpha * 255.0f)));
}

static void intro_part(int id, float sx, float sy, float sw, float sh, float dx, float dy, float dw, float dh, uint32_t rgba) {
    vita2d_texture *tx = intro_tex[id];
    if (!tx || sw <= 0 || sh <= 0) return;
    vita2d_draw_texture_tint_part_scale(tx, dx, dy, sx, sy, sw, sh, dw / sw, dh / sh, rgba);
}

static const IntroOut intro_out = {intro_tris, intro_sprite, intro_part};

// Is the channel being tuned ready to be shown: a picture from the right point, not held for the reserve?
static int channel_ready(void) {
    if (got_frame && !first_pic_at) first_pic_at = now_ms();
    return state == ST_PLAYING && got_frame && preroll != 1 &&
           (jump_landed || !jump_target_ms || now_ms() - first_pic_at > 8000);
}

static void draw_tune_screen(uint64_t t) {
    TuneCard c;
    memset(&c, 0, sizeof(c));
    Channel *ch = nchannels > 0 ? &channels[cur_ch] : NULL;
    c.number = ch ? ch->number : 0;
    c.chan = ch ? (ch->name[0] ? ch->name : ch->callsign) : "";
    c.progress = -1;
    if (now_valid) {
        c.title = now_playing.title;
        c.episode = now_playing.episode;
        c.next = now_playing.next_title;
        if (now_playing.duration > 0) {
            double live = now_playing.offset + (t - now_fetched_at) / 1000.0;
            if (live > now_playing.duration) live = now_playing.duration;
            c.progress = (float)(live / now_playing.duration);
            c.mins_in = (int)(live / 60);
            c.mins_left = (int)((now_playing.duration - live) / 60);
        }
    }
    // short forms of the tuning messages: the board has room for a few words
    c.status = state == ST_PLAYING ? (preroll == 1 ? "Getting a head start" : "Starting the picture")
             : strstr(status_text, "Checking") ? "Checking what's on"
             : strstr(status_text, "Connecting") ? "Finding the server"
             : strstr(status_text, "1080p") ? "Switching to HD mode"
             : strstr(status_text, "Starting") ? "Starting the picture" : "Tuning";
    tune_draw((t - tune_cover_t0) / 1000.0f, &c, &intro_out);
}

static void intro_start(void) {
    static const char *files[INTRO_SPRITES] = {"app0:assets/intro_logo.png", "app0:assets/intro_tag.png", "app0:assets/intro_credit.png",
                                               "app0:assets/font_title.png", "app0:assets/font_text.png", "app0:assets/font_label.png",
                                               "app0:assets/tv_static.png"};
    for (int i = 0; i < INTRO_SPRITES; i++) {
        intro_tex[i] = vita2d_load_PNG_file(files[i]);
        if (intro_tex[i]) vita2d_texture_set_filters(intro_tex[i], SCE_GXM_TEXTURE_FILTER_LINEAR, SCE_GXM_TEXTURE_FILTER_LINEAR);
        else logf_("intro: %s did not load", files[i]);
    }
    intro_t0 = now_ms();
    intro_end_at = 0;
    intro_on = 1;
}

static void intro_free(void) {
    vita2d_wait_rendering_done();
    static const int done_with[2] = {INTRO_LOGO, INTRO_TAG};  // the rest is used at every channel change
    for (int k = 0; k < 2; k++) {
        int i = done_with[k];
        if (intro_tex[i]) vita2d_free_texture(intro_tex[i]);
        intro_tex[i] = NULL;
    }
}

static void draw_intro(float ts) {
    intro_draw(ts, 1.0f, &intro_out);
    if (ts > 3.0f) {  // what the app is doing, like a TV's corner display
        char msg[160];
        const char *what = state == ST_PLAYING ? (preroll == 1 ? "Getting ahead" : "Loading the match") : status_text;
        int phase = (int)((now_ms() / 400) % 4);
        if (boot_handled && nchannels > 0 && state != ST_ERROR)
            snprintf(msg, sizeof(msg), "CH %d   %.100s%s", channels[cur_ch].number, what, &"..."[3 - phase]);
        else
            snprintf(msg, sizeof(msg), "%.120s", what);
        if (vita2d_pgf_text_width(font, 0.9f, msg) < SCREEN_W - 60) {
            float a = (ts - 3.0f) / 0.5f;
            text(26, 36, RGBA8(190, 198, 220, a > 1 ? 255 : (int)(a * 255)), 0.9f, msg);
        }
    }
}

static void draw_frame(void) {
    vita2d_start_drawing();
    vita2d_clear_screen();
    uint64_t t = now_ms();
    float cover = 0;  // black over the picture, for moving from the animation to the channel
    if (intro_on) {
        uint64_t gone = intro_end_at ? t - intro_end_at : 0;
        if (!intro_end_at || gone < INTRO_OUT_MS) {
            draw_intro((t - intro_t0) / 1000.0f);
            cover = intro_end_at ? (float)gone / INTRO_OUT_MS : 0;
            goto finish;
        }
        cover = 1.0f - (float)(gone - INTRO_OUT_MS) / INTRO_IN_MS;
        if (cover <= 0) {
            cover = 0;
            intro_on = 0;
        }
    }

    if (state == ST_PLAYING && got_frame && frame_w && frame_h && !tune_cover) {
        int cx = 0, cw = frame_w;
        if (pic_mode != PIC_FIT) bars_rect(&bars, frame_w, &cx, &cw);
        float sx = (float)SCREEN_W / cw, sy = (float)SCREEN_H / frame_h;
        if (pic_mode == PIC_FIT) { float sc = sx < sy ? sx : sy; sx = sy = sc; }
        else if (pic_mode == PIC_ZOOM) { float sc = sx > sy ? sx : sy; sx = sy = sc; }
        float x = (SCREEN_W - cw * sx) / 2, y = (SCREEN_H - frame_h * sy) / 2;
        if (cw == frame_w) vita2d_draw_texture_scale(&frames[frame_idx], x, y, sx, sy);
        else vita2d_draw_texture_part_scale(&frames[frame_idx], x, y, cx, 0, cw, frame_h, sx, sy);
        if (t < overlay_until) draw_channel_banner();
        if (preroll == 1 && stream) {
            char b[64];
            int have = stream_buffered_blocks(stream);
            snprintf(b, sizeof(b), "getting ahead  %d/%d", have > PREROLL_BLOCKS ? PREROLL_BLOCKS : have, PREROLL_BLOCKS);
            text(SCREEN_W - 260, SCREEN_H - 60, COL_YELLOW, 0.9f, b);
        } else if (stream && stream_buffered_blocks(stream) == 0 && t - tuned_at > 3000) {
            char b[64];
            snprintf(b, sizeof(b), "buffering  %u kbps", stream_kbps(stream));
            text(SCREEN_W - 260, SCREEN_H - 60, COL_YELLOW, 0.9f, b);
        }
        if (reveal_at) {  // just tuned: the snow clears off the picture, the green number stays a moment
            float rt = (t - reveal_at) / 1000.0f;
            if (rt < TUNE_REVEAL_S) tune_reveal(rt, &intro_out);
            float da = rt < 2.0f ? 1.0f : 1.0f - (rt - 2.0f) / 0.5f;
            if (da > 0 && nchannels > 0) tune_digits(channels[cur_ch].number, da, &intro_out);
            else reveal_at = 0;
        }
    } else if (tune_cover && (state == ST_TUNING || state == ST_PLAYING)) {
        draw_tune_screen(t);
    } else {
        draw_channel_banner();
        int phase = (int)((t / 400) % 4);
        char msg[300];
        if (state == ST_TUNING || state == ST_PLAYING)
            snprintf(msg, sizeof(msg), "%s%s", state == ST_PLAYING ? "Loading the match" : status_text,
                     &"..."[3 - phase]);
        else
            snprintf(msg, sizeof(msg), "%s", status_text);
        draw_wrapped(40, 260, 880, 34, 5, state == ST_ERROR ? COL_RED : COL_TEXT, 1.2f, msg);
        if (state == ST_PLAYING && stream) {
            char b[80];
            snprintf(b, sizeof(b), "%u kbps", stream_kbps(stream));
            text(40, 420, COL_DIM, 0.9f, b);
        }
        text(40, SCREEN_H - 60, COL_DIM, 0.85f,
             "UP/DOWN: channel   SELECT: guide   SQUARE: picture   TRIANGLE: info   START: quit");
    }
    if (guide_open) draw_guide();  // full-screen, video keeps running in the preview box
    if (t < toast_until) {
        int w = vita2d_pgf_text_width(font, 1.1f, toast);
        vita2d_draw_rectangle(20, 20, w + 28, 40, COL_PANEL);  // top left: the green channel number has the top right
        text(34, 48, COL_YELLOW, 1.1f, toast);
    }
finish:
    if (cover > 0) vita2d_draw_rectangle(0, 0, SCREEN_W, SCREEN_H, RGBA8(0, 0, 0, cover >= 1 ? 255 : (int)(cover * 255)));
    vita2d_end_drawing();
    vita2d_swap_buffers();
}

/* ---------- main ---------- */

static void init_net(void) {
    sceSysmoduleLoadModule(SCE_SYSMODULE_NET);
    static char netmem[4 * 1024 * 1024];  // room for four connections with big receive buffers
    SceNetInitParam p;
    p.memory = netmem;
    p.size = sizeof(netmem);
    p.flags = 0;
    int nr = sceNetInit(&p);
    if (nr < 0) {
        logf_("net: sceNetInit with 4 MB failed 0x%08X, retrying with 1 MB", nr);
        p.size = 1024 * 1024;
        nr = sceNetInit(&p);
    }
    logf_("net: sceNetInit 0x%08X", nr);
    logf_("net: sceNetCtlInit 0x%08X", sceNetCtlInit());
    net_init();
}

static int load_channels(void) {
    set_status("Loading the channel list...");
    char *body = NULL;
    long code = http_get(API_BASE "/channels", &body, NULL);
    if (code != 200 || !body) {
        set_status("Couldn't load the channel list (error %ld). Check Wi-Fi, then press X.", code);
        return -1;
    }
    free(channels);
    nchannels = api_parse_channels(body, &channels);
    free(body);
    logf_("api: %d channels", nchannels);
    if (nchannels <= 0) {
        set_status("The channel list came back empty. Press X to retry.");
        return -1;
    }
    char last[64] = DEFAULT_CHANNEL;
    SceUID fd = sceIoOpen(LAST_PATH, SCE_O_RDONLY, 0);
    if (fd >= 0) {
        int n = sceIoRead(fd, last, sizeof(last) - 1);
        sceIoClose(fd);
        last[n > 0 ? n : 0] = 0;
        if (!last[0]) strcpy(last, DEFAULT_CHANNEL);
    }
    cur_ch = 0;
    for (int i = 0; i < nchannels; i++)
        if (!strcmp(channels[i].id, last)) cur_ch = i;
    return 0;
}

// The slow start-up work, off the main thread so the animation runs from the first moment.
static void *boot_thread(void *argp) {
    (void)argp;
    init_net();
    int r = sceSysmoduleLoadModule(SCE_SYSMODULE_AVPLAYER);
    logf_("av: load module 0x%08X", r);
    hd_install();
    log_free_memory("at start");
    {
        char ns[160];
        net_stats(ns, sizeof(ns));
        logf_("net: %s", ns);
    }
    items_load();
    boot_state = load_channels() == 0 ? 1 : 2;
    return NULL;
}

int main(void) {
    sceIoMkdir(DATA_DIR, 0777);
    sceKernelCreateLwMutex(&log_lock, "log", 0, 0, NULL);
    sceKernelCreateLwMutex(&player_lock, "player", 0, 0, NULL);
    log_fd = sceIoOpen(LOG_PATH, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0777);
    {
        SceIoStat st;
        log_verbose = sceIoGetstat(DATA_DIR "/verbose.txt", &st) >= 0;
    }
    logf_("SlamVision %s%s", APP_VERSION, log_verbose ? " (full logging: verbose.txt is present)" : "");
    fast_load();

    scePowerSetArmClockFrequency(444);
    scePowerSetBusClockFrequency(222);
    scePowerSetGpuClockFrequency(222);

    vita2d_init();
    vita2d_set_clear_color(COL_BG);
    font = vita2d_load_default_pgf();
    memset(frames, 0, sizeof(frames));
    load_pic_mode();
    {
        SceDateTime utc, loc;
        sceRtcGetCurrentClock(&utc, 0);
        sceRtcGetCurrentClockLocalTime(&loc);
        SceRtcTick tu, tl;
        sceRtcGetTick(&utc, &tu);
        sceRtcGetTick(&loc, &tl);
        tz_offset = (int)(((int64_t)tl.tick - (int64_t)tu.tick) / 1000000);
        tz_offset = (tz_offset + (tz_offset >= 0 ? 450 : -450)) / 900 * 900;  // round to 15 min
        logf_("clock: local time is UTC%+d min", tz_offset / 60);
    }

    sceShellUtilInitEvents(0);
    {
        int lr = sceShellUtilLock(SCE_SHELL_UTIL_LOCK_TYPE_PS_BTN);
        ps_locked = lr >= 0;
        logf_("shell: PS button %s (0x%08X); START quits", ps_locked ? "locked while the app runs" : "could NOT be locked", lr);
    }
    set_status("Starting up...");
    intro_start();
    {
        pthread_t th;
        pthread_attr_t attr;
        pthread_attr_init(&attr);
        pthread_attr_setstacksize(&attr, 512 * 1024);
        if (pthread_create(&th, &attr, boot_thread, NULL) != 0) {
            logf_("boot: could not start the start-up thread, doing it in line");
            boot_thread(NULL);
        } else {
            pthread_detach(th);
        }
    }

    SceUID ath = sceKernelCreateThread("audio", audio_thread, 0x10000100 - 10, 0x10000, 0, 0, NULL);
    sceKernelStartThread(ath, 0, NULL);

    SceCtrlData pad, old;
    memset(&old, 0, sizeof(old));
    for (;;) {
        sceCtrlPeekBufferPositive(0, &pad, 1);
        unsigned int pressed = pad.buttons & ~old.buttons;
        old = pad;
        if (ps_locked && (pressed & SCE_CTRL_PSBUTTON)) show_toast_for("The PS button is off in SlamVision. Press START to quit.", 3500);
        pressed &= ~SCE_CTRL_PSBUTTON;
        // once per session, when the first channel is on screen: how to leave
        if (ps_locked && !quit_hint_shown && !intro_on && !tune_cover && state == ST_PLAYING && got_frame) {
            quit_hint_shown = 1;
            show_toast_for("Press START to quit (the PS button is off in this app)", 5000);
        }
        if (boot_state && !boot_handled) {
            boot_handled = 1;
            logf_("boot: channel list %s %llu ms after the start", boot_state == 1 ? "ready" : "failed", (unsigned long long)(now_ms() - intro_t0));
            if (boot_state == 1) start_tune(cur_ch);
            else state = ST_ERROR;
        }
        // Tell the Vita it is in use while there is something to watch: without this the screen
        // dimmed and the console went to sleep in the middle of a show. Not on an error screen.
        if (state == ST_PLAYING || state == ST_TUNING || intro_on) {
            static uint64_t last_awake = 0;
            if (now_ms() - last_awake > 3000) {
                last_awake = now_ms();
                sceKernelPowerTick(SCE_KERNEL_POWER_TICK_DEFAULT);
            }
        }
        if (intro_on) {
            uint64_t ts = now_ms() - intro_t0;
            if (boot_handled && !intro_end_at) {
                // ready: a picture from the right point of the programme, not held back for the reserve
                int ready = channel_ready();
                const char *why = NULL;
                if (pressed & ~SCE_CTRL_START) why = "a button";
                else if (ts >= (uint64_t)(INTRO_MIN_S * 1000) && ready) why = "the channel is ready";
                else if (ts >= (uint64_t)(INTRO_MIN_S * 1000) && state == ST_ERROR) why = "there is a message to show";
                else if (ts > INTRO_MAX_MS) why = "it has been long enough";
                if (why) {
                    if (ready) tune_cover = 0;  // the animation fades straight into the picture
                    intro_end_at = now_ms();
                    logf_("intro: ending after %llu ms (%s)", (unsigned long long)ts, why);
                }
            }
            audio_mute = !intro_end_at;
            pressed &= boot_handled ? SCE_CTRL_START : 0;  // nothing else works behind the animation
            pad.buttons = 0;
        } else {
            audio_mute = tune_cover;
            if (intro_tex[INTRO_LOGO] || intro_tex[INTRO_TAG]) intro_free();
            if (tune_cover) {
                if (state == ST_ERROR || state == ST_IDLE) {
                    tune_cover = 0;  // there is a message to read
                } else if (channel_ready()) {
                    tune_cover = 0;
                    reveal_at = now_ms();
                    logf_("tune: picture shown %llu ms after the channel change", (unsigned long long)(now_ms() - tune_cover_t0));
                } else if (now_ms() - tune_cover_t0 > 60000) {
                    tune_cover = 0;
                }
            }
        }
        if (pressed & SCE_CTRL_START) break;

        // held-button repeat for scrolling the channel list
        static int hold_frames = 0;
        unsigned int dirs = pad.buttons & (SCE_CTRL_UP | SCE_CTRL_DOWN | SCE_CTRL_LEFT | SCE_CTRL_RIGHT);
        unsigned int rep = pressed;
        if (dirs) {
            hold_frames++;
            if (hold_frames > 18 && hold_frames % 4 == 0) rep |= dirs;
        } else {
            hold_frames = 0;
        }

        if (guide_open) {
            if (rep & SCE_CTRL_UP) guide_set_row(g_row - 1);
            if (rep & SCE_CTRL_DOWN) guide_set_row(g_row + 1);
            if (rep & SCE_CTRL_RIGHT) guide_step_time(1);
            if (rep & SCE_CTRL_LEFT) guide_step_time(-1);
            if (pressed & SCE_CTRL_LTRIGGER) guide_set_row(g_row - G_ROWS);
            if (pressed & SCE_CTRL_RTRIGGER) guide_set_row(g_row + G_ROWS);
            if (pressed & (SCE_CTRL_CIRCLE | SCE_CTRL_SELECT)) guide_open = 0;
            if ((pressed & SCE_CTRL_CROSS) && state != ST_TUNING) {
                guide_open = 0;
                if (g_row != cur_ch || state == ST_ERROR) start_tune(g_row);
            }
            pressed = 0;  // the guide swallows the other buttons
        } else if ((pressed & SCE_CTRL_SELECT) && nchannels > 0) {
            guide_open_now();
            pressed = 0;
        }
        if (nchannels > 0 && state != ST_TUNING) {
            if (pressed & (SCE_CTRL_UP | SCE_CTRL_RTRIGGER)) start_tune((cur_ch + 1) % nchannels);
            else if (pressed & (SCE_CTRL_DOWN | SCE_CTRL_LTRIGGER)) start_tune((cur_ch + nchannels - 1) % nchannels);
        }
        if (pressed & SCE_CTRL_SQUARE) {
            pic_mode = (pic_mode + 1) % PIC_COUNT;
            save_pic_mode();
            char m[48];
            snprintf(m, sizeof(m), "Picture: %s", pic_names[pic_mode]);
            show_toast(m);
        }
        if (pressed & SCE_CTRL_TRIANGLE) overlay_until = now_ms() < overlay_until ? 0 : now_ms() + 7000;
        if (state == ST_ERROR && retune_at && now_ms() > retune_at) {
            logf_("tune: next program should be on now, retuning CH %d", channels[cur_ch].number);
            start_tune(cur_ch);
        }
        if ((pressed & SCE_CTRL_CROSS) && state == ST_ERROR) {
            force_play = 1;
            if (nchannels <= 0) {
                if (load_channels() == 0) start_tune(cur_ch);
            } else {
                start_tune(cur_ch);
            }
        }

        if (state == ST_PLAYING && player_ok) {
            if (hd_manual_start && !hd_started && (hd_ready_flag || now_ms() - tuned_at > 30000)) {
                if (!hd_ready_flag) logf_("av: no READY event after 30 s, starting anyway");
                if (jump_target_ms) {
                    uint64_t tgt = jump_target_ms + (jump_fixed ? 0 : now_ms() - tuned_at);
                    int jr = sceAvPlayerJumpToTime(player, tgt);
                    logf_("av: jump before start to %llu ms (0x%08X)", (unsigned long long)tgt, jr);
                    if (jr >= 0) { jump_tries = 2; jump_issued_at = now_ms(); }
                    else jump_tries = 1;  // falls back to a jump after the first picture
                } else {
                    jump_tries = 2;
                }
                int sr = sceAvPlayerStart(player);
                logf_("av: start (0x%08X)", sr);
                hd_started = 1;
            }
            if (preroll == 1) {
                int have = stream ? stream_buffered_blocks(stream) : PREROLL_BLOCKS;
                if (reserve_ok(have) || now_ms() - preroll_at > PREROLL_MAX_MS) {
                    hd_quiesce(0);
                    int rr = sceAvPlayerResume(player);
                    logf_("av: playing after %llu ms with %d blocks in reserve (0x%08X)", (unsigned long long)(now_ms() - preroll_at), have, rr);
                    preroll = 2;
                }
            }
            // 1080p: no picture from the live point a minute after the jump (the connection, usually)
            if (playing_heavy && jump_issued_at && !jump_landed && now_ms() - jump_issued_at > 60000) {
                hd_log_stats();
                logf_("av: no picture from the live point 60 s after the jump, giving up on this video");
                stop_playback();
                set_status("This 1080p video did not start (the connection to archive.org may be too slow right now). Press X to retry or UP/DOWN to change channel.");
                state = ST_ERROR;
                continue;
            }
            if (sceAvPlayerIsActive(player)) {
                if (jump_target_ms && jump_tries == 0) {
                    int jr = sceAvPlayerJumpToTime(player, jump_target_ms);
                    logf_("av: jump to %llu ms (0x%08X)", (unsigned long long)jump_target_ms, jr);
                    jump_tries = 1;
                }
                SceAvPlayerFrameInfo f;
                if (sceAvPlayerGetVideoData(player, &f) && f.pData) {
                    int w = f.details.video.width, h = f.details.video.height;
                    frame_idx = (frame_idx + 1) % VIDEO_BUFFERS;
                    sceGxmTextureInitLinear(&frames[frame_idx].gxm_tex, f.pData, SCE_GXM_TEXTURE_FORMAT_YVU420P2_CSC1, w, h, 0);
                    sceGxmTextureSetMinFilter(&frames[frame_idx].gxm_tex, SCE_GXM_TEXTURE_FILTER_LINEAR);
                    sceGxmTextureSetMagFilter(&frames[frame_idx].gxm_tex, SCE_GXM_TEXTURE_FILTER_LINEAR);
                    if (!got_frame) {
                        logf_("av: first frame %dx%d after %llu ms, at %llu ms", w, h,
                              (unsigned long long)(now_ms() - tuned_at), (unsigned long long)sceAvPlayerCurrentTime(player));
                    }
                    if (w != frame_w || h != frame_h) bars_reset(&bars);
                    if ((bars_tick++ % (bars.on ? 8 : 2)) == 0 && bars_feed(&bars, (const uint8_t *)f.pData, w, h, w)) {
                        if (bars.on) logf_("pic: black bars at the sides, %d left and %d right of %d: Stretch and Zoom use the middle", bars.left, bars.right, w);
                        else logf_("pic: the side bars are gone, using the whole picture again");
                    }
                    if (bars.on && cur_ch >= 0 && cur_ch < BARS_MEMO) {
                        bars_memo_l[cur_ch] = (short)bars.left;
                        bars_memo_r[cur_ch] = (short)bars.right;
                    } else if (!bars.on && bars.no >= BARS_OFF_AFTER && cur_ch >= 0 && cur_ch < BARS_MEMO) {
                        bars_memo_l[cur_ch] = bars_memo_r[cur_ch] = 0;
                    }
                    frame_w = w;
                    frame_h = h;
                    got_frame = 1;
                    last_frame_ms = now_ms();
                    if (jump_issued_at && !jump_landed && f.timeStamp + 15000 >= jump_target_ms) {
                        jump_landed = 1;
                        steady_since = now_ms();
                        logf_("av: picture from the live point %llu ms after the jump (at %llu ms)",
                              (unsigned long long)(now_ms() - jump_issued_at), (unsigned long long)f.timeStamp);
                        int have = stream ? stream_buffered_blocks(stream) : PREROLL_BLOCKS;
                        logf_("av: %d blocks in reserve at that moment, %llu ms after tuning", have, (unsigned long long)(now_ms() - tune_started_at));
                        if (!preroll && !reserve_ok(have)) {
                            int pr = sceAvPlayerPause(player);
                            logf_("av: holding the picture to build a reserve, %d of %d blocks ready (0x%08X)", have, PREROLL_BLOCKS, pr);
                            if (pr >= 0) {
                                preroll = 1;
                                preroll_at = now_ms();
                                hd_quiesce(1);  // the player idles on purpose: no stand-in pictures meanwhile
                            } else {
                                preroll = 2;
                            }
                        } else if (!preroll) {
                            preroll = 2;
                        }
                    }
                    // if the first jump was ignored, try once more
                    if (jump_target_ms && jump_tries == 1 && now_ms() - tuned_at > 1000) {
                        uint64_t cur = sceAvPlayerCurrentTime(player);
                        if (cur + 15000 < jump_target_ms) {
                            int jr = sceAvPlayerJumpToTime(player, jump_target_ms + (jump_fixed ? 0 : now_ms() - tuned_at));
                            logf_("av: jump retry from %llu ms (0x%08X)", (unsigned long long)cur, jr);
                            jump_issued_at = now_ms();
                        }
                        jump_tries = 2;
                    }
                }
            } else if (got_frame && now_ms() - tuned_at > 5000) {
                logf_("av: program ended, retuning CH %d", channels[cur_ch].number);
                start_tune(cur_ch);
            } else if (!got_frame && now_ms() - tuned_at > (playing_heavy ? 120000u : 60000u)) {
                if (playing_heavy) hd_log_stats();
                logf_("av: no picture after %d s", playing_heavy ? 120 : 60);
                stop_playback();
                set_status("No picture after a minute. This video may not play on the Vita. Press UP/DOWN to change channel or X to retry.");
                state = ST_ERROR;
            }
        }
        guide_adopt();
        if (guide_open && guide_have && now_ms() - guide_fetched_ms > 10 * 60 * 1000) guide_request();
        static uint64_t last_stat = 0;
        if (state == ST_PLAYING && stream && now_ms() - last_stat > (!log_verbose ? 30000u : playing_heavy ? 5000u : 10000u)) {
            last_stat = now_ms();
            char hdinfo[8] = "";
            log_burst(1);
            if (playing_heavy) {
                if (log_verbose) hd_log_stats(); else hd_log_brief();
                snprintf(hdinfo, sizeof(hdinfo), ", HD");
            }
            if (playing_heavy && log_verbose) {
                char ns[160];
                net_stats(ns, sizeof(ns));
                logf_("stat: %s", ns);
            }
            logf_("stat: %u kbps, %d blocks ahead, audio underruns %u, buffering pauses %u%s, video %llu ms",
                  stream_kbps(stream), stream_buffered_blocks(stream), audio_underruns, (unsigned)ev_buffering, hdinfo,
                  player_ok ? (unsigned long long)sceAvPlayerCurrentTime(player) : 0ULL);
            log_burst(0);
        }
        draw_frame();
    }

    logf_("exit");
    quitting = 1;
    stop_playback();
    hd_uninstall();
    if (ps_locked) sceShellUtilUnlock(SCE_SHELL_UTIL_LOCK_TYPE_PS_BTN);
    if (old_stream) stream_close(old_stream);
    vita2d_fini();
    if (log_fd >= 0) sceIoClose(log_fd);
    sceKernelExitProcess(0);
    return 0;
}

/* Padding: keeps room after the code segment for vita-elf-create's import
   data. Without it the code ended 1 KB short of a 64 KB boundary and the
   VPK step failed with "segment 1 overlaps". */
__attribute__((used)) static const char segment_pad[16384] = {1};  // v28: 8 KB landed 3 KB short again, so 16 KB
