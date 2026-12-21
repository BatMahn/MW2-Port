/* sfx.c - see sfx.h. */
#include "development.h"
#include "dos_trig.h"
#include "sfx.h"

#include "sdlcompat.h"   /* SDL3 (SDL2 in the legacy build: SDL=2) */
#include <math.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>

#define SFX_VOICES 24
#define SFX_CACHE  512
enum { SFX_SPEECH = 1, SFX_PRIORITY_SPEECH };
enum { DOS_ONESHOT_CHANNELS = 8, DOS_SCENERY_CHANNELS = 8 };
enum { SFX_OUTPUT_RATE = 44100, SFX_MIX_FRAMES = 1024, DOS_DIGITAL_RATE = 11025,
       DOS_OUTPUT_HOLD = SFX_OUTPUT_RATE / DOS_DIGITAL_RATE, DOS_DMA_FRAMES = 512,
       DOS_DMA_OUTPUT_FRAMES = DOS_DMA_FRAMES * DOS_OUTPUT_HOLD, DOS_SERVICE_HZ = 200 };
enum { DOS_DMA_STOPPED, DOS_DMA_RUNNING, DOS_DMA_DRAINING };

typedef struct { unsigned char *data; int len, dos_chunk; } clip;
typedef enum { DOS_SOUND_FIXED, DOS_SOUND_WORLD_POSITION, DOS_SOUND_INPUT_POSITION } dos_sound_clock;
typedef struct { int tick; int32_t bearing; dos_sound_clock clock; } dos_sound_start;
typedef struct {
    const clip *c;
    double pos, step;
    float l, r, speech_volume;
    int loop, is_voice, index, prio;
    int dos_buffer;   /* zero waiting to start, positive for the next DOS buffer, negative when all are fed */
    int dos_playing_buffer;  /* the last buffer the mixer reached, starting at zero */
    int dos_held;     /* Miles sample stopped at its current position */
    dos_sound_start dos_start;
    int speech_head, suffix;
    clip own;
} voice;
/* the engine's sound table (0x1024e6a8, copied by 0x10030590): {sound, priority, playing cap, rate}; -1 = none
 * (priority default 0x32, no cap, the default rate). A later entry for the same sound replaces the earlier (64). */
static const short SND_TABLE[][4] = {
    {3, 80, -1, -1},
    {4, 80, -1, -1},
    {5, 80, -1, -1},
    {9, 80, -1, -1},
    {12, 80, -1, -1},
    {14, 80, 1, -1},
    {15, 80, 1, -1},
    {16, 80, -1, -1},
    {62, 80, -1, -1},
    {64, 80, -1, -1},
    {68, 80, -1, -1},
    {75, 80, -1, -1},
    {88, 80, -1, -1},
    {89, 80, -1, -1},
    {90, 80, -1, -1},
    {91, 80, -1, -1},
    {92, 80, -1, -1},
    {93, 80, -1, -1},
    {95, 80, -1, -1},
    {96, 80, -1, -1},
    {97, 80, -1, -1},
    {98, 80, -1, -1},
    {99, 80, -1, -1},
    {100, 80, -1, -1},
    {101, 80, -1, -1},
    {102, 80, -1, -1},
    {103, 80, -1, -1},
    {104, 80, -1, -1},
    {105, 80, -1, -1},
    {106, 80, -1, -1},
    {107, 80, -1, -1},
    {108, 80, -1, -1},
    {109, 80, -1, -1},
    {110, 100, -1, -1},
    {112, 80, -1, -1},
    {114, 80, -1, -1},
    {115, 80, -1, -1},
    {116, 80, -1, -1},
    {117, 80, -1, -1},
    {118, 80, -1, -1},
    {120, 80, -1, -1},
    {121, 80, -1, -1},
    {131, 80, -1, -1},
    {135, 80, -1, -1},
    {136, 80, -1, -1},
    {165, 80, -1, -1},
    {166, 80, -1, -1},
    {168, 80, -1, -1},
    {169, 80, -1, -1},
    {170, 80, -1, -1},
    {171, 80, -1, -1},
    {174, 80, -1, -1},
    {175, 80, -1, -1},
    {176, 80, -1, -1},
    {177, 80, -1, -1},
    {181, -1, 1, -1},
    {182, 80, -1, -1},
    {183, 80, -1, -1},
    {184, 80, -1, -1},
    {185, 80, -1, -1},
    {186, 80, -1, -1},
    {188, 80, 2, -1},
    {189, 80, -1, -1},
    {197, 100, 1, -1},
    {200, 80, -1, -1},
    {208, 100, -1, -1},
    {209, 80, 2, -1},
    {210, 80, 2, -1},
    {211, 80, 2, -1},
    {223, 0, -1, -1},
    {226, -1, -1, -1},
    {227, 100, 4, -1},
    {231, 80, -1, -1},
    {233, 80, -1, -1},
    {235, 80, 2, -1},
    {236, 80, -1, -1},
    {240, 80, -1, -1},
    {246, 80, 2, -1},
    {249, 80, -1, -1},
    {252, 80, -1, -1},
    {254, 80, -1, -1},
    {255, 80, -1, -1},
    {258, 80, -1, -1},
    {261, 80, -1, -1},
    {262, 80, -1, -1},
    {263, 80, -1, -1},
    {267, 80, -1, -1},
    {268, 80, -1, -1},
    {269, 80, -1, -1},
    {270, 80, -1, -1},
    {271, 80, -1, -1},
    {272, 80, -1, -1},
    {273, 80, -1, -1},
    {274, 80, -1, -1},
    {275, 80, -1, -1},
    {276, 80, -1, -1},
    {279, 80, -1, -1},
    {280, 80, -1, -1},
    {283, 80, -1, -1},
    {284, 80, -1, -1},
    {285, 80, -1, -1},
    {286, 80, -1, -1},
    {287, 80, -1, -1},
    {288, 80, -1, -1},
    {289, 80, -1, -1},
    {290, 80, -1, -1},
    {292, 80, -1, -1},
    {293, 80, -1, -1},
    {294, 80, -1, -1},
    {295, 80, -1, -1},
    {296, 80, -1, -1},
    {297, 80, -1, -1},
    {298, 80, 2, -1},
    {299, 80, 2, -1},
    {307, 80, -1, -1},
    {308, 80, -1, -1},
    {309, 80, -1, -1},
    {310, 80, -1, -1},
    {311, 80, -1, -1},
    {312, 80, -1, -1},
    {313, 80, -1, -1},
    {314, 80, -1, -1},
    {315, 80, -1, -1},
    {316, 0, 1, -1},
    {320, 80, -1, -1},
    {321, 80, -1, -1},
    {322, 80, -1, -1},
    {323, 80, -1, -1},
    {324, 80, -1, -1},
    {326, 80, -1, -1},
    {327, 10, 1, -1},
    {330, 80, -1, -1},
    {331, 80, -1, -1},
    {332, 80, -1, -1},
    {333, 80, -1, -1},
    {334, 80, -1, -1},
    {336, 80, -1, -1},
    {337, 80, -1, -1},
    {338, 80, -1, -1},
};
static void snd_rule(int index, int *prio, int *cap)
{
    size_t k;
    *prio = 0x32; *cap = -1;
    for (k = 0; k < sizeof SND_TABLE / sizeof SND_TABLE[0]; k++)
        if (SND_TABLE[k][0] == index) { if (SND_TABLE[k][1] != -1) *prio = SND_TABLE[k][1]; *cap = SND_TABLE[k][2]; return; }
}

struct sfx_s {
    float gain_fx, gain_voice;   /* sfx_set_gains; 0 = unset (full) */
    int dos;
    int   next_is_voice;         /* the next sfx_play_g is on the voice channel */
    long  plays, mixed_frames, callbacks;
    sfx_music_fn music; void *music_user;
    int   paused;                /* sfx_pause */
    prj_archive *a;
    SDL_AudioStream *stream;   /* SDL3: the device stream (owns the device; its callback asks for the mixer's output) */
    int    rate;
    int dos_dma_state, dos_dma_half, dos_dma_frame, dos_serviced_half;
    int dos_service_phase, dos_idle_refills;
    float dos_dma[2][DOS_DMA_FRAMES * 2];
    clip   cache[SFX_CACHE];
    voice  v[SFX_VOICES];
    int test_suffix;
    double test_suffix_at;
    float test_suffix_volume;
};

/* Called with the audio stream locked, including from the mixer. */
static int sound_at_cap(const sfx *s, int index, int cap, const voice *skip)
{
    if (cap < 0) return 0;
    for (int k = 0; k < SFX_VOICES; k++) {
        const voice *v = &s->v[k];
        if (v != skip && v->c && v->index == index) cap--;
    }
    return cap <= 0;
}

static int continue_speech(sfx *s, voice *v)
{
    const int index = v->suffix;
    if (!index) return 0;
    int priority, cap;
    snd_rule(index, &priority, &cap);
    if (sound_at_cap(s, index, cap, v)) return 0;
    /* DOS 0x40529 reuses the handle. The game feeder submits the suffix
     * on a later visit (0x4057d -> 0x407b0). */
    if (s->dos) {
        v->dos_buffer = 0;
        v->dos_playing_buffer = 0;
        v->pos = 0;
    } else v->pos -= v->c->len;
    v->c = &s->cache[index];
    v->index = index;
    v->prio = priority;
    v->suffix = 0;
    return 1;
}

/* SFLX (engine 0x10032238 / block decoder 0x1003356c): "SFLX", u32, u32 block count (+8), u16 samples per block (+12),
 * then blocks: a header byte - bits 6-7 the interpolation (0 none, 1 half the samples coded then doubled, 2 a quarter,
 * quadrupled; 3 like 0: all samples coded, none expanded), bits 0-3 the codec: 0 silence, 1 the previous block again,
 * 2 / 3 / 4 delta codes of 1 / 2 / 4 bits (first 2 / 4 / 16 table bytes, each delta = byte x 2 - 128; codes LSB first)
 * added to a running sample clamped to +-127, 5 raw unsigned bytes. The running sample carries from block to block.
 * The block is decoded into one workspace (0x1024fb80; DOS 0x9750c) and expanded IN PLACE by integer averages
 * (0x10033803 halves: a, (a + b) >> 1; 0x100337ab quarters: a, (a + m) >> 1, m, (m + b) >> 1 with m = (a + b) >> 1;
 * DOS 0x41aeb / 0x41a93 the same) where b, for the last coded sample, is the workspace's next byte - left from the
 * previous block; a repeated block (codec 1) is the expanded workspace again. Out: unsigned 8-bit at 11025 Hz. */
int sfx_decode_sflx(const uint8_t *rec, size_t len, unsigned char **out, int *dos_chunk)
{
    uint32_t nb, b;
    unsigned bs, n, i;
    size_t p = 14, o = 0;
    int prev = 0;
    unsigned char *dst, buf[2048], blk[2048 + 4];
    if (len < 14) return -1;
    nb = (uint32_t)rec[8] | (uint32_t)rec[9] << 8 | (uint32_t)rec[10] << 16 | (uint32_t)rec[11] << 24;
    bs = (unsigned)rec[12] | (unsigned)rec[13] << 8;
    if (bs == 0 || bs > 2048 || nb > 1000000) return -1;
    dst = malloc((size_t)nb * bs + 1);
    if (!dst) return -1;
    memset(blk, 0x80, sizeof blk);
    memset(buf, 0x80, sizeof buf);   /* (the engine's workspace is static: its first block's stale byte is the last
                                       * decode's - ASSUMED silence here) */
    for (b = 0; b < nb && p < len; b++) {
        int h = rec[p++], m = h >> 6, c = h & 15;
        n = m == 1 ? bs >> 1 : m == 2 ? bs >> 2 : bs;   /* 0x1003358b: mode 3 codes the whole block */
        if (c == 0) { memset(buf, 0x80, n); prev = 0; }
        else if (c == 1) { /* the previous block's samples again */ }
        else if (c >= 2 && c <= 4) {
            int k = c == 2 ? 2 : c == 3 ? 4 : 16, bits = c == 2 ? 1 : c == 3 ? 2 : 4, t[16], j;
            if (p + (size_t)k > len) break;
            for (j = 0; j < k; j++) t[j] = rec[p + (size_t)j] * 2 - 128;
            p += (size_t)k;
            for (i = 0; i < n;) {
                unsigned byte;
                int q;
                if (p >= len) break;
                byte = rec[p++];
                for (q = 0; q < 8 / bits && i < n; q++) {
                    prev += t[byte & (unsigned)(k - 1)];
                    byte >>= bits;
                    prev = prev > 127 ? 127 : prev < -127 ? -127 : prev;
                    buf[i++] = (unsigned char)(prev + 128);
                }
            }
        } else if (c == 5) {
            if (p + n > len) break;
            memcpy(buf, rec + p, n); p += n; prev = buf[n - 1] - 128;
        } else break;
        if (m == 1 || m == 2) {   /* 0x10033803 / 0x100337ab: expanded in place (buf[n] is the previous block's) */
            i = 0;
            do {   /* the output index, while < block size - 1 */
                unsigned a0 = buf[i >> m], a1 = buf[(i >> m) + 1], mid = (a0 + a1) >> 1;
                if (m == 1) { blk[i] = (unsigned char)a0; blk[i + 1] = (unsigned char)mid; }
                else {
                    blk[i] = (unsigned char)a0; blk[i + 1] = (unsigned char)((a0 + mid) >> 1);
                    blk[i + 2] = (unsigned char)mid; blk[i + 3] = (unsigned char)((mid + a1) >> 1);
                }
                i += 1u << m;
            } while (i + 1 < bs);
            memcpy(buf, blk, bs);
        }
        memcpy(dst + o, buf, bs);
        o += bs;
    }
    *out = dst;
    if (dos_chunk) *dos_chunk = (int)((8192 / bs) * bs);   /* 0x40332: whole decoded blocks */
    return (int)o;
}

static int sfx_decode_record(prj_archive *a, int index, unsigned char **out, int *dos_chunk)
{
    prj_record r;
    int n;
    *out = NULL;
    if (!a) return -1;
    {
        int t = prj_find_type(a, "SNDS");
        if (t < 0 || prj_read(a, t, index, &r) != PRJ_OK) return -1;
    }
    if (r.size < 14 || memcmp(r.data, "SFLX", 4) != 0) { prj_record_free(&r); return -1; }
    n = sfx_decode_sflx(r.data, r.size, out, dos_chunk);
    prj_record_free(&r);
    return n;
}

int sfx_decode(prj_archive *a, int index, unsigned char **out)
{
    return sfx_decode_record(a, index, out, NULL);
}

static int mix_voices(sfx *s, float *o, int frames)
{
    int speech_hold = 0, active = 0;
    for (int k = 0; k < SFX_VOICES; k++) {
        const voice *vc = &s->v[k];
        if (vc->c && !vc->dos_held && vc->is_voice == SFX_PRIORITY_SPEECH) {
            double remaining = ceil(((double)vc->c->len - vc->pos) / vc->step);
            if (remaining > speech_hold) speech_hold = remaining < frames ? (int)remaining : frames;
        }
    }
    for (int k = 0; k < SFX_VOICES; k++) {
        voice *vc = &s->v[k];
        if (!vc->c || vc->dos_buffer == 0 || vc->dos_held) continue;
        active++;
        const int pitched = s->dos && vc->step != 1.0;
        /* Miles begins each DMA block with a half-sample phase (0x86aa4). */
        if (pitched) vc->pos = floor(vc->pos) + 0.5;
        const int pending_feed = vc->dos_buffer > 0;
        int fed = vc->c->len;
        if (pending_feed && vc->dos_buffer * vc->c->dos_chunk < fed)
            fed = vc->dos_buffer * vc->c->dos_chunk;
        for (int f = vc->is_voice == SFX_SPEECH ? speech_hold : 0; f < frames; f++) {
            int i, n = vc->c->len;
            if (vc->pos < 0) { vc->pos += vc->step; continue; }   /* not started yet: the sound's travel time */
            i = (int)vc->pos;
            /* Miles stops at the end of the current buffer until the
             * other half holds samples or a zero-length end marker. */
            if (pending_feed && i >= fed) break;
            if (i >= n) {
                if (vc->loop) { vc->pos = pitched ? 0.5 : 0; i = 0; }
                else {
                    if (!continue_speech(s, vc)) { vc->c = NULL; break; }
                    if (!vc->dos_buffer) break;
                    i = (int)vc->pos;
                    n = vc->c->len;
                }
            }
            float smp = ((float)vc->c->data[i] - 128.0f) / 128.0f;
            if (!s->dos) {
                /* The 3D mixer interpolates and fades the edges of one-shots. */
                const int next = i + 1 < n ? vc->c->data[i + 1] : vc->loop ? vc->c->data[0] : 128;
                const float b = ((float)next - 128.0f) / 128.0f;
                smp += (b - smp) * (float)(vc->pos - (double)i);
                if (!vc->loop) {
                    const float ramp = 28.0f;   /* source samples (2.5 ms at 11025 Hz) */
                    float env = 1.0f;
                    if (vc->pos < ramp) env = (float)vc->pos / ramp;
                    if ((double)n - vc->pos < ramp) env = (float)(((double)n - vc->pos) / ramp);
                    smp *= env;
                }
            }
            float left = smp * vc->l, right = smp * vc->r;
            if (s->dos) {
                /* Miles floors each channel's scaled sample in the gain
                 * table (0x79218) before adding it to the build buffer. */
                left = floorf(left * 32768.0f) / 32768.0f;
                right = floorf(right * 32768.0f) / 32768.0f;
            }
            s->mixed_frames++;
            o[f * 2] += left;
            o[f * 2 + 1] += right;
            vc->pos += vc->step;
        }
        if (s->dos) {
            if (pitched) vc->pos = floor(vc->pos);
            if (vc->loop && vc->pos >= vc->c->len) vc->pos = 0;
        }
        if (pending_feed) {
            int current = (int)vc->pos / vc->c->dos_chunk;
            vc->dos_playing_buffer = current < vc->dos_buffer ? current : vc->dos_buffer - 1;
        }
        /* Release the handle at the boundary once the end marker is queued. */
        if (s->dos && vc->dos_buffer < 0 && vc->c && !vc->loop && vc->pos >= vc->c->len && !continue_speech(s, vc))
            vc->c = NULL;
    }
    return active;
}

static float dos_dac_level(float sum)
{
    /* The SB16 stereo 8-bit writer clamps the accumulator before taking
     * its high byte (0x853d4). SDL's float output is centred at zero. */
    return floorf(fminf(127.0f, fmaxf(-128.0f, sum * 128.0f))) / 128.0f;
}

/* The game starts DMA when the first sample buffer arrives (0x7a790).
 * A start during the drain cancels the pending card pause (SB16.DIG 0x9ee). */
static void dos_dma_start(sfx *s)
{
    s->dos_dma_state = DOS_DMA_RUNNING;
}

static void dos_dma_service(sfx *s)
{
    const int half = s->dos_dma_half;
    /* Miles polls the hardware's active half and only refills on a change.
     * Store the observed half plus one, leaving zero for the first visit. */
    if (s->dos_dma_state != DOS_DMA_RUNNING || s->dos_serviced_half == half + 1) return;
    s->dos_serviced_half = half + 1;
    float *next = s->dos_dma[half ^ 1];
    memset(next, 0, sizeof s->dos_dma[0]);
    const int active = mix_voices(s, next, DOS_DMA_FRAMES);
    for (int i = 0; i < DOS_DMA_FRAMES * 2; i++) next[i] = dos_dac_level(next[i]);
    if (active) s->dos_idle_refills = 0;
    else if (++s->dos_idle_refills == 3) s->dos_dma_state = DOS_DMA_DRAINING;
}

static void mix_dos(sfx *s, float *out, int frames)
{
    /* Hold each DAC value for four host frames. CD music is already in
     * the 44.1 kHz output and joins the effects after DAC conversion. */
    for (int f = 0; f < frames; f++) {
        if (s->dos_dma_state != DOS_DMA_STOPPED) {
            const float *sample = s->dos_dma[s->dos_dma_half] + s->dos_dma_frame / DOS_OUTPUT_HOLD * 2;
            out[f * 2] += sample[0];
            out[f * 2 + 1] += sample[1];
            if (++s->dos_dma_frame == DOS_DMA_OUTPUT_FRAMES) {
                s->dos_dma_frame = 0;
                s->dos_dma_half ^= 1;
                if (s->dos_dma_state == DOS_DMA_DRAINING) s->dos_dma_state = DOS_DMA_STOPPED;
            }
        }
        /* Nominal 5 ms Miles poll, independent of SDL's callback size. */
        s->dos_service_phase += DOS_SERVICE_HZ;
        if (s->dos_service_phase >= SFX_OUTPUT_RATE) {
            s->dos_service_phase -= SFX_OUTPUT_RATE;
            dos_dma_service(s);
        }
    }
    for (int f = 0; f < frames * 2; f++) out[f] = fminf(1.0f, fmaxf(-1.0f, out[f]));
}

static void mix(void *user, Uint8 *stream, int len)
{
    sfx *s = user;
    float *out = (float *)stream;
    const int frames = len / (int)(2 * sizeof(float));
    memset(stream, 0, (size_t)len);
    s->callbacks++;
    if (s->paused && !s->dos) return;
    if (!s->paused && s->music) s->music(s->music_user, out, frames);
    if (s->dos) mix_dos(s, out, frames);
    else {
        mix_voices(s, out, frames);
        for (int f = 0; f < frames * 2; f++) out[f] = tanhf(out[f] * 0.6f);
    }
}

/* SDL3: the stream asks for bytes in its input format (44.1 kHz stereo float - the mixer's, as SDL2's device was opened)
 * and converts them to the device's; the requests vary in size, so the mixer runs in whole frames of at most 1024 (SDL2's
 * buffer). SDL holds the stream's lock through the callback (sfx_lock and the play / stop calls take the same lock). */
static void SDLCALL stream_cb(void *user, SDL_AudioStream *stream, int additional, int total)
{
    float buf[SFX_MIX_FRAMES * 2];
    const int fb = (int)(2 * sizeof(float));
    (void)total;
    while (additional > 0) {
        int frames = (additional + fb - 1) / fb;
        if (frames > SFX_MIX_FRAMES) frames = SFX_MIX_FRAMES;
        mix(user, (Uint8 *)buf, frames * fb);
        if (!SDL_PutAudioStreamData(stream, buf, frames * fb)) return;
        additional -= frames * fb;
    }
}

sfx *sfx_create(prj_archive *a, int dos)
{
    SDL_AudioSpec want;
    sfx *s = calloc(1, sizeof *s);
    if (!s) return NULL;
    s->a = a;
    s->dos = dos;
    SDL_zero(want);
    want.freq = SFX_OUTPUT_RATE; want.format = SDL_AUDIO_F32; want.channels = 2;
    if (!SDL_GetHint(SDL_HINT_AUDIO_DEVICE_SAMPLE_FRAMES)) SDL_SetHint(SDL_HINT_AUDIO_DEVICE_SAMPLE_FRAMES, "1024");   /* SDL2's samples = 1024 */
    s->stream = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &want, stream_cb, s);
    if (!s->stream) { free(s); return NULL; }
    s->rate = want.freq;   /* the stream converts to the device's rate */
    if (!SDL_ResumeAudioStreamDevice(s->stream)) { SDL_DestroyAudioStream(s->stream); free(s); return NULL; }   /* opened paused */
    return s;
}

void sfx_destroy(sfx *s)
{
    int i;
    if (!s) return;
    SDL_DestroyAudioStream(s->stream);   /* closes the device: no callback after this */
    if (mw2_development_env("MW2_SFX_TRACE")) fprintf(stderr, "sfx: %ld plays, %ld callbacks, %ld frames mixed\n", s->plays, s->callbacks, s->mixed_frames);
    for (i = 0; i < SFX_CACHE; i++) free(s->cache[i].data);
    free(s);
}

static int sfx_play_g(sfx *s, int index, float volume, float pan, double delay, const dos_sound_start *dos, int suffix);
static float gain_of(float g) { return g == 0 ? 1.0f : g < 0 ? 0.0f : g; }
static double sample_step(const sfx *s, int rate)
{
    if (s->dos) {
        const int64_t fixed_step = (int64_t)rate * 65536 / DOS_DIGITAL_RATE;
        /* 0x86974 treats samples within the Sound Blaster unity tolerance as unpitched. */
        return fixed_step >= 65536 - 655 && fixed_step <= 65536 + 655 ? 1.0 : (double)fixed_step / 65536.0;
    }
    return (double)rate / (double)s->rate;
}
/* The game rounds the scaled level at 0x40ad6. Scenery divides that
 * level by four at 0x40fcb. Miles clamps it, then adds one if nonzero. */
static float dos_level_gain(int level, float slider, int scenery)
{
    int scaled = (int)floorf((float)level * slider + 0.5f);
    if (scenery) scaled >>= 2;
    if (scaled > 127) scaled = 127;
    return scaled > 0 ? (float)(scaled + 1) / 128.0f : 0.0f;
}

static float voice_gain(const sfx *s)
{
    const float gain = gain_of(s->gain_voice);
    return s->dos ? dos_level_gain(100, gain, 0) : gain;
}

void sfx_set_gains(sfx *s, float effects, float speech)
{
    if (!s) return;
    SDL_LockAudioStream(s->stream);
    s->gain_fx = effects <= 0 ? -1.0f : effects;   /* -1: silent */
    s->gain_voice = speech <= 0 ? -1.0f : speech;
    if (s->dos) {
        const float gain = voice_gain(s);
        for (int k = 0; k < SFX_VOICES; k++) {
            voice *v = &s->v[k];
            if (v->c && v->is_voice) v->l = v->r = v->speech_volume * gain;
        }
    }
    SDL_UnlockAudioStream(s->stream);
}
/* DOS admits speech independently of the gain. The caller checks the voice enable flag. */
int sfx_voice_available(sfx *s, int index)
{
    clip *c;
    if (!s || index <= 0 || index >= SFX_CACHE || (!s->dos && voice_gain(s) <= 0.01f)) return 0;
    c = &s->cache[index];
    if (!c->data) c->len = sfx_decode_record(s->a, index, &c->data, &c->dos_chunk);
    return c->data && c->len > 0;
}
static float effect_gain(const sfx *s, int level, int scenery)
{
    const float gain = gain_of(s->gain_fx);
    if (s->dos) return dos_level_gain(level, gain, scenery);
    const float volume = level >= 127 ? 1.0f : (float)level * 0.008f;
    return volume * gain * (scenery ? 0.25f : 1.0f);
}

void sfx_play(sfx *s, int index, int level, float pan)
{
    if (s && level > 0) sfx_play_g(s, index, effect_gain(s, level, 0), pan, 0, NULL, 0);
}
int sfx_play_voice(sfx *s, int index, float volume)
{
    return sfx_play_voice_pair(s, index, 0, volume);
}

int sfx_play_voice_pair(sfx *s, int index, int suffix, float volume)
{
    if (!s) return 0;
    if (suffix && !sfx_voice_available(s, suffix)) return 0;
    s->next_is_voice = SFX_SPEECH;
    const int played = sfx_play_g(s, index, volume, 0.0f, 0, NULL, suffix);
    s->next_is_voice = 0;
    return played;
}
void sfx_play_priority_voice(sfx *s, int index, float volume)
{
    if (!s || sfx_playing(s, index)) return;
    s->next_is_voice = SFX_PRIORITY_SPEECH;
    sfx_play_g(s, index, volume, 0.0f, 0, NULL, 0);
    s->next_is_voice = 0;
}

#ifndef MW2_RELEASE
double sfx_log_time = -1;   /* TEST ONLY (MW2_SFX_LOG): the caller's clock (s) printed with each play */
#endif
/* TEST ONLY (MW2_SFX_SIMCLOCK=1): the voice channel counts as busy for each line's length on that clock (sfx_log_time),
 * not while the audio device plays it - headless runs go faster than real time, so voice order is checkable */
static double s_sim_voice_end = -1;

/* DOS 0x3ffc0: eight one-shot handles are shared by effects and speech.
 * Use the first free handle or replace the last lower-priority effect. A
 * protected speech handle is skipped by effects and rejects another speech
 * request if it is encountered before a free handle. */
static int dos_oneshot_channel(const sfx *s, int speech, int priority)
{
    int replacement = -1;
    for (int k = 0; k < DOS_ONESHOT_CHANNELS; k++) {
        const voice *v = &s->v[k];
        if (!v->c) return k;
        if (v->is_voice) {
            if (speech) return -1;
        } else if (speech || v->prio < priority) {
            replacement = k;
        }
    }
    return replacement;
}

static void sim_voice(int samples, int rate) { if (mw2_development_env("MW2_SFX_SIMCLOCK")) s_sim_voice_end = sfx_log_time + (double)samples / rate; }
static void sfx_log_at(double time, const char *what, int index, float volume, int voice, float pan, double delay)
{
    char pn[32] = "";
    if (!mw2_development_env("MW2_SFX_LOG")) return;
    if (pan != 0.0f) snprintf(pn, sizeof pn, " pan %.2f", (double)pan);   /* off centre only */
    if (delay > 0) fprintf(stderr, "SFXLOG %.3f %s %d vol %.2f delay %.3f%s\n", time, what, index, (double)volume, delay, pn);
    else fprintf(stderr, "SFXLOG %.3f %s %d vol %.2f%s%s\n", time, what, index, (double)volume, voice ? " voice" : "", pn);
}
static void sfx_log(const char *what, int index, float volume, int voice, float pan, double delay)
{
    sfx_log_at(sfx_log_time, what, index, volume, voice, pan, delay);
}

static int sfx_play_g(sfx *s, int index, float volume, float pan, double delay, const dos_sound_start *dos, int suffix)
{
    clip *c;
    int k, best = -1;
    const float speech_volume = volume;
    if (s && s->next_is_voice) volume *= voice_gain(s);
    if (s && index > 0) sfx_log("snd", index, volume, s->next_is_voice, pan, delay);   /* TEST ONLY */
    if (!s || index <= 0 || index >= SFX_CACHE) return 0;
    /* 0x409d7 checks the requested level. A positive request still gets
     * a DOS channel if the slider makes its output silent. */
    if (!s->dos && volume <= 0.01f) return 0;
    if (s->next_is_voice && speech_volume <= 0.0f) return 0;
    c = &s->cache[index];
    if (!c->data) c->len = sfx_decode_record(s->a, index, &c->data, &c->dos_chunk);
    if (c->len <= 0) return 0;
    s->plays++;
    SDL_LockAudioStream(s->stream);
    {   /* the engine (0x10032ad0 -> 0x10032000): a sound at its playing cap (the table's) does not start; else a free
         * one of the 8 effect handles, else the last playing one of LOWER priority is stolen; none: it does not play.
         * Voice lines have their own handles. */
        int prio, cap, busy = 0, steal = -1;
        snd_rule(index, &prio, &cap);
        if (s->dos && index >= 303 && index <= 306) prio = 80;   /* TAN_* entries in the DOS table */
        if (sound_at_cap(s, index, cap, NULL)) { SDL_UnlockAudioStream(s->stream); return 0; }
        if (s->dos) {
            best = dos_oneshot_channel(s, s->next_is_voice, prio);
        } else {
            for (k = 0; k < SFX_VOICES; k++) {
                if (!s->v[k].c || s->v[k].is_voice) continue;
                busy++;
                if (s->v[k].prio < prio && !s->v[k].loop) steal = k;
            }
            if (s->next_is_voice || busy < 8) {
                for (k = 0; k < SFX_VOICES; k++) if (!s->v[k].c) { best = k; break; }
            } else best = steal;
        }
        if (best < 0) { SDL_UnlockAudioStream(s->stream); return 0; }
        s->v[best].index = index; s->v[best].prio = prio;
    }
    if (pan < -1) pan = -1;
    if (pan > 1) pan = 1;
    s->v[best].c = c;
    s->v[best].loop = 0;
    s->v[best].suffix = suffix;
    s->v[best].speech_head = suffix ? index : 0;
    if (s->next_is_voice) {
        s->v[best].speech_volume = speech_volume;
        /* TEST ONLY: talk time is extended while the earlier line is held. */
        double old_end = s_sim_voice_end;
        if (!s->dos) sim_voice(c->len, 11025);
        if (suffix && mw2_development_env("MW2_SFX_SIMCLOCK")) {
            s->test_suffix = suffix;
            s->test_suffix_at = s->dos ? INFINITY : s_sim_voice_end;
            s->test_suffix_volume = s->v[best].speech_volume;
            if (!s->dos) s_sim_voice_end += (double)s->cache[suffix].len / 11025;
        }
        if (!s->dos && mw2_development_env("MW2_SFX_SIMCLOCK") &&
            s->next_is_voice == SFX_PRIORITY_SPEECH && old_end > sfx_log_time)
            s_sim_voice_end += old_end - sfx_log_time;
    }
    s->v[best].is_voice = s->next_is_voice; s->next_is_voice = 0;
    /* Both DOS effect entry points reserve a handle here. Playback begins
     * when 0x407b0 submits the first buffer, including for fixed pan. */
    s->v[best].dos_buffer = s->dos || dos ? 0 : -1;
    s->v[best].dos_playing_buffer = 0;
    s->v[best].dos_held = 0;
    s->v[best].dos_start = dos ? *dos : (dos_sound_start){0};
    s->v[best].pos = dos ? 0 : -delay * DOS_DIGITAL_RATE;
    s->v[best].step = sample_step(s, DOS_DIGITAL_RATE);
    s->v[best].l = volume * (pan <= 0 ? 1.0f : 1.0f - pan);
    s->v[best].r = volume * (pan >= 0 ? 1.0f : 1.0f + pan);
    SDL_UnlockAudioStream(s->stream);
    return 1;
}

void sfx_play_at(sfx *s, int index, float dx, float dz, float listener_yaw) { sfx_play_at3(s, index, dx, 0.0f, dz, listener_yaw, 0); }
void sfx_play_at_h(sfx *s, int index, float dx, float dz, float listener_yaw, int half) { sfx_play_at3(s, index, dx, 0.0f, dz, listener_yaw, half); }
/* the engine's pan of a positional sound (0x10032c10 / DOS 0x40d10) as the port's pan: the vector's yaw (0x1001d970 ->
 * 0x10030120: atan2(x, z) in degrees; both under 1e-7 - the zero vector - 45 degrees; DOS 0x3a9e5 the same), taken to
 * whole degrees (__ftol, 0x10032b37) when the sample is set up; then 64 + 64 sin(listener yaw - that) (__ftol), clamped
 * to 15..111 of 0..127, through the mixer's table (sfx_pan). */
int sfx_pos_pan_engine(float dx, float dz, float listener_yaw)
{
    float a = fabsf(dx) < 1e-7f && fabsf(dz) < 1e-7f ? 45.0f : atan2f(dx, dz) * 180.0f / 3.14159265f;
    int p = 64 + (int)(64.0f * sinf((listener_yaw - (float)(int)a) * 3.14159265f / 180.0f));
    return p < 15 ? 15 : p > 111 ? 111 : p;
}
float sfx_pos_pan(float dx, float dz, float listener_yaw) { return sfx_pan(sfx_pos_pan_engine(dx, dz, listener_yaw), 0); }
void sfx_play_positional(sfx *s, int index, int volume_percent, int pan, double delay)
{
    if (!s || volume_percent <= 0) return;
    sfx_play_g(s, index, effect_gain(s, volume_percent, 0), sfx_pan(pan, s->dos), delay, NULL, 0);
}

void sfx_play_dos_positional(sfx *s, int index, int volume_percent,
                             int32_t bearing, int32_t listener, int tick, int delay, int input_clock)
{
    if (!s || volume_percent <= 0) return;
    const dos_sound_start start = {tick + delay, bearing,
                                   input_clock ? DOS_SOUND_INPUT_POSITION : DOS_SOUND_WORLD_POSITION};
    sfx_play_g(s, index, effect_gain(s, volume_percent, 0), sfx_pan(dos_sound_pan(bearing, listener), s->dos),
               delay / 182.0, &start, 0);
}

void sfx_dos_update(sfx *s, int world_tick, int input_tick, int32_t listener)
{
    if (!s) return;
    SDL_LockAudioStream(s->stream);
    const int test_clock = mw2_development_env("MW2_SFX_SIMCLOCK") != NULL;
    const double now = world_tick / 182.0;
    if (test_clock && world_tick >= 0 && s->test_suffix && now >= s->test_suffix_at) {
        sfx_log_at(now, "snd", s->test_suffix, s->test_suffix_volume * voice_gain(s), SFX_SPEECH, 0, 0);
        s_sim_voice_end = now + (double)s->cache[s->test_suffix].len / DOS_DIGITAL_RATE;
        s->test_suffix = 0;
    }
    for (int i = 0; i < DOS_ONESHOT_CHANNELS; i++) {
        voice *v = &s->v[i];
        const int tick = v->dos_start.clock == DOS_SOUND_INPUT_POSITION ? input_tick : world_tick;
        if (!v->c || v->dos_buffer < 0 || tick < 0 || tick < v->dos_start.tick) continue;
        /* Miles accepts the first two buffers on successive updates. It then
         * accepts another after the mixer switches halves (0x7a810). A
         * depleted buffer is still current while the other half is empty. */
        const int chunk = v->c->dos_chunk;
        if (v->dos_buffer > 1 && v->dos_playing_buffer < v->dos_buffer - 1) continue;
        const int end = v->dos_buffer * chunk >= v->c->len;
        /* Loading real samples makes a held Miles sample playable again.
         * A zero-length end marker leaves its current status intact. */
        if (s->dos && !end && (!v->dos_buffer || v->dos_held)) {
            dos_dma_start(s);
            v->dos_held = 0;
        }
        if (test_clock && world_tick >= 0 && !v->dos_buffer && v->is_voice && (!v->speech_head || v->suffix)) {
            s_sim_voice_end = now + v->c->len / (v->step * DOS_DIGITAL_RATE);
            if (v->suffix && s->test_suffix) s->test_suffix_at = s_sim_voice_end;
        }
        const int trace = mw2_development_env("MW2_SFX_LOG") != NULL;
        if (trace && !v->dos_buffer)
            fprintf(stderr, "SFXSTART tick %d snd %d due %d\n", tick, v->index, v->dos_start.tick);
        if (v->dos_start.clock != DOS_SOUND_FIXED) {
            const int engine_pan = dos_sound_pan(v->dos_start.bearing, listener);
            const float pan = sfx_pan(engine_pan, s->dos);
            const float gain = fmaxf(v->l, v->r);
            v->l = gain * (pan <= 0 ? 1.0f : 1.0f - pan);
            v->r = gain * (pan >= 0 ? 1.0f : 1.0f + pan);
            if (trace)
                fprintf(stderr, "SFXPAN tick %d snd %d buffer %d pan %d bearing %d listener %d\n",
                        tick, v->index, v->dos_buffer, engine_pan, (int)v->dos_start.bearing, (int)listener);
        }
        v->dos_buffer = end ? -1 : v->dos_buffer + 1;
    }
    SDL_UnlockAudioStream(s->stream);
}

void sfx_play_at3(sfx *s, int index, float dx, float dy, float dz, float listener_yaw, int half)
{
    float d3 = sqrtf(dx * dx + dy * dy + dz * dz);
    if (!s) return;
    {   /* engine 0x10032ad0 (DOS 0x40bc0): the distance is the 3D one (0x1001d970's local_4 = horizontal / cos(pitch));
         * 0x10032f60: volume % = 100 - 100 (d / 500 m)^2 in whole metres, nothing beyond 500 m (half at 354 m); halved
         * (>> 1) when the caller passes the flag (0x10032ad0 edx: DAT_1024e678, the cockpit view); pan sfx_pos_pan; the
         * start delayed by the distance x 0x1024a984 (0.00549 = 1 / 182.15 ticks per cm, DOS 0x40bc0: x 0x168 / 65536) -
         * sound at 182 cm a tick, 331 m/s - when that is more than the frame's ticks (0x100328e0 / DOS 0x409b0: start
         * time +0x3a8 = now + delay; port: one 30 fps frame) */
        int m = (int)(d3 / 100.0f), v;
        float ticks = d3 * 0.00549f;
        if (m >= 500) return;
        v = 100 - m * m * 100 / 250000;
        if (half) v >>= 1;
        sfx_play_positional(s, index, v, sfx_pos_pan_engine(dx, dz, listener_yaw),
                            ticks > 182.0f / 30.0f ? ticks / 182.0f : 0.0);
    }
}

static int sfx_play_pcm_g(sfx *s, const unsigned char *pcm, int len, int rate, float volume, int loop, int dos_chunk)
{
    const float speech_volume = volume;
    if (s) volume *= s->next_is_voice ? voice_gain(s) : gain_of(s->gain_fx);
    int k, best = -1;
    if (s && pcm) sfx_log("pcm", len, volume, s->next_is_voice, 0.0f, 0);   /* TEST ONLY */
    if (!s || !pcm || len <= 0 || rate <= 0) return -1;
    SDL_LockAudioStream(s->stream);
    if (s->dos && !loop) {
        best = dos_oneshot_channel(s, s->next_is_voice, 0x32);
    } else {
        int first = s->dos ? DOS_ONESHOT_CHANNELS : 0;
        int end = s->dos ? first + DOS_SCENERY_CHANNELS : SFX_VOICES;
        for (k = first; k < end; k++) if (!s->v[k].c) { best = k; break; }
        if (best < 0 && !s->dos) best = 0;
    }
    if (best < 0) {
        SDL_UnlockAudioStream(s->stream);
        return -1;
    }
    s->v[best].index = -1; s->v[best].prio = 0x32; s->v[best].is_voice = 0;
    s->v[best].own.data = (unsigned char *)pcm;   /* not owned: never freed here */
    s->v[best].own.len = len;
    s->v[best].own.dos_chunk = dos_chunk;
    s->v[best].c = &s->v[best].own;
    s->v[best].suffix = s->v[best].speech_head = 0;
    s->v[best].dos_buffer = s->dos && dos_chunk > 0 ? 0 : -1;
    s->v[best].dos_playing_buffer = 0;
    s->v[best].dos_held = 0;
    s->v[best].dos_start = (dos_sound_start){0};
    s->v[best].pos = s->dos && rate != DOS_DIGITAL_RATE ? 0.5 : 0;
    s->v[best].step = sample_step(s, rate);
    s->v[best].l = s->v[best].r = volume;
    s->v[best].loop = loop;
    if (s->next_is_voice) s->v[best].speech_volume = speech_volume;
    s->v[best].is_voice = s->next_is_voice; s->next_is_voice = 0;
    if (s->dos && s->v[best].dos_buffer < 0) dos_dma_start(s);
    SDL_UnlockAudioStream(s->stream);
    return 0;
}

int sfx_play_pcm(sfx *s, const unsigned char *pcm, int len, int rate, float volume, int loop)
{
    return sfx_play_pcm_g(s, pcm, len, rate, volume, loop, 0);
}

int sfx_play_pcm_voice(sfx *s, const unsigned char *pcm, int len, int rate, float volume, int dos_chunk)
{
    if (!s || !pcm || len <= 0 || rate <= 0) return -1;
    if (volume <= 0.0f || (!s->dos && voice_gain(s) <= 0.0f)) return -1;
    s->next_is_voice = SFX_SPEECH;
    int result = sfx_play_pcm_g(s, pcm, len, rate, volume, 0, dos_chunk);
    if (result == 0 && (!s->dos || dos_chunk <= 0)) sim_voice(len, rate);   /* TEST ONLY */
    s->next_is_voice = 0;
    return result;
}

int sfx_voice_busy(sfx *s)
{
    int k, on = 0;
    if (!s) return 0;
    const int test_clock = mw2_development_env("MW2_SFX_SIMCLOCK") != NULL;
    SDL_LockAudioStream(s->stream);
    int test_busy = test_clock && sfx_log_time >= 0 &&
                    (sfx_log_time < s_sim_voice_end || (s->dos && s->test_suffix));
    if (test_clock && !s->dos && s->test_suffix && sfx_log_time >= s->test_suffix_at) {
        sfx_log("snd", s->test_suffix, s->test_suffix_volume * voice_gain(s), SFX_SPEECH, 0, 0);
        s->test_suffix = 0;
    }
    for (k = 0; k < SFX_VOICES; k++) {
        voice *v = &s->v[k];
        if (!v->c || !v->is_voice) continue;
        /* Keep the DOS handle pool in step with the test dispatch clock. */
        if (!s->dos || !test_clock) on = 1;
        else if (v->dos_buffer == 0) test_busy = 1;
        else if (!test_busy) v->c = NULL;
    }
    SDL_UnlockAudioStream(s->stream);
    return test_clock ? test_busy : on;
}

void sfx_stop_voice(sfx *s, int index)
{
    int k;
    if (!s) return;
    SDL_LockAudioStream(s->stream);
    for (k = 0; k < SFX_VOICES; k++) {
        voice *v = &s->v[k];
        if (v->c && v->is_voice && (v->index == index || v->speech_head == index)) v->c = NULL;
    }
    s->test_suffix = 0;
    SDL_UnlockAudioStream(s->stream);
    s_sim_voice_end = -1;   /* TEST ONLY clock */
}

int sfx_playing(sfx *s, int index)
{
    int k, on = 0;
    if (!s || index <= 0 || index >= SFX_CACHE) return 0;
    SDL_LockAudioStream(s->stream);
    for (k = 0; k < SFX_VOICES; k++) if (s->v[k].c == &s->cache[index]) on = 1;
    SDL_UnlockAudioStream(s->stream);
    return on;
}

void sfx_stop_pcm(sfx *s, const unsigned char *pcm)
{
    int k;
    if (!s || !pcm) return;
    SDL_LockAudioStream(s->stream);
    for (k = 0; k < SFX_VOICES; k++) if (s->v[k].c == &s->v[k].own && s->v[k].own.data == pcm) s->v[k].c = NULL;
    SDL_UnlockAudioStream(s->stream);
}

int sfx_pcm_playing(sfx *s, const unsigned char *pcm)
{
    int playing = 0;
    if (!s || !pcm) return 0;
    SDL_LockAudioStream(s->stream);
    for (int k = 0; k < SFX_VOICES; k++)
        if (s->v[k].c == &s->v[k].own && s->v[k].own.data == pcm) playing = 1;
    SDL_UnlockAudioStream(s->stream);
    return playing;
}

static void pcm_set_gain(sfx *s, const unsigned char *pcm, float volume, float pan)
{
    int k;
    if (!s || !pcm) return;
    if (pan < -1) pan = -1;
    if (pan > 1) pan = 1;
    SDL_LockAudioStream(s->stream);
    for (k = 0; k < SFX_VOICES; k++)
        if (s->v[k].c == &s->v[k].own && s->v[k].own.data == pcm) {
            s->v[k].l = volume * (pan <= 0 ? 1.0f : 1.0f - pan);
            s->v[k].r = volume * (pan >= 0 ? 1.0f : 1.0f + pan);
        }
    SDL_UnlockAudioStream(s->stream);
}

void sfx_pcm_level(sfx *s, const unsigned char *pcm, float volume, float pan)
{
    if (s) pcm_set_gain(s, pcm, volume * gain_of(s->gain_fx), pan);
}

void sfx_scenery_level(sfx *s, const unsigned char *pcm, int level, float pan)
{
    if (s) pcm_set_gain(s, pcm, effect_gain(s, level, 1), pan);
}

void sfx_pcm_rate(sfx *s, const unsigned char *pcm, int rate)
{
    if (!s || !pcm || rate <= 0) return;
    SDL_LockAudioStream(s->stream);
    for (int k = 0; k < SFX_VOICES; k++) {
        voice *v = &s->v[k];
        if (v->c != &v->own || v->own.data != pcm) continue;
        v->step = sample_step(s, rate);
        /* The DOS scenery task restarts its ended sample (0x41048). */
        if (s->dos && v->loop && v->dos_buffer == 0 && !s->paused) {
            v->dos_buffer = -1;
            dos_dma_start(s);
        }
    }
    SDL_UnlockAudioStream(s->stream);
}

void sfx_stop_loops(sfx *s)
{
    int k;
    if (!s) return;
    SDL_LockAudioStream(s->stream);
    sfx_log("stoploops", 0, 0.0f, 0, 0.0f, 0);   /* TEST ONLY */
    for (k = 0; k < SFX_VOICES; k++) if (s->v[k].loop) { s->v[k].c = NULL; s->v[k].loop = 0; }
    SDL_UnlockAudioStream(s->stream);
}

void sfx_pause(sfx *s, int on)
{
    if (!s) return;
    SDL_LockAudioStream(s->stream);
    if (!!on != s->paused) {
        for (int k = 0; k < SFX_VOICES; k++) {
            voice *v = &s->v[k];
            if (!v->c) continue;
            if (s->dos && v->is_voice) v->dos_held = on && v->dos_buffer != 0;
            if (on && !v->is_voice && !v->loop) v->c = NULL;
            if (on && s->dos && v->loop) {
                /* DOS 0x40d70 ends scenery samples in place. The emitter
                 * keeps its handle and can start the clip again. */
                v->dos_buffer = 0;
                v->pos = 0;
            }
        }
    }
    s->paused = on != 0;
    SDL_UnlockAudioStream(s->stream);
}

void sfx_set_music(sfx *s, sfx_music_fn fn, void *user)
{
    if (!s) return;
    SDL_LockAudioStream(s->stream);
    s->music = fn; s->music_user = user;
    SDL_UnlockAudioStream(s->stream);
}
int sfx_rate(const sfx *s) { return s ? s->rate : SFX_OUTPUT_RATE; }
void sfx_lock(sfx *s) { if (s) SDL_LockAudioStream(s->stream); }
void sfx_unlock(sfx *s) { if (s) SDL_UnlockAudioStream(s->stream); }
