/*
 * sfx.h - sound effects: the game's SNDS records mixed through SDL audio.
 *
 * SNDS record (engine sound code 0x100314e9..: 11025 Hz): "SFLX", u32 length of the rest,
 * u32 (51 in samples seen; unknown), then unsigned 8-bit mono samples. Records are addressed by
 * their PRJ index, as the weapon table (+0x24) and the message table (0x1024f144) do.
 */
#ifndef MW2_SFX_H
#define MW2_SFX_H

#include <stdint.h>
#include "prj.h"

typedef struct sfx_s sfx;

/* Opens an SDL audio device (SDL_INIT_AUDIO must be initialised). NULL if unavailable. */
sfx *sfx_create(prj_archive *a, int dos);
void sfx_destroy(sfx *s);
/* Play SNDS record index (1-based PRJ index) at the requested engine level.
 * Pan ranges from -1 (left) to 1 (right). The DOS mixer scales the level by
 * the Effects slider before clamping to 127, then queues the world feed. */
void sfx_play(sfx *s, int index, int level, float pan);
/* Convert engine pan to the mixer's -1 (left) to 1 (right) range.
 * In the DOS Sound Blaster output, lower values favour the left channel. */
static inline float sfx_pan(int p, int dos)
{
    const float rising = p >= 63 ? 1.0f : (float)p / 64.0f;
    const float falling = 127 - p >= 63 ? 1.0f : (float)(127 - p) / 64.0f;
    return dos ? rising - falling : falling - rising;
}
/* The EFFECTS and VOICE sliders (MW2SND.CFG +4 / +8, 16.16): every sound scaled by effects, voice lines (sfx_play_voice)
 * by voice instead. */
void sfx_set_gains(sfx *s, float effects, float voice);
int sfx_play_voice(sfx *s, int index, float volume);
/* Play both parts on one voice. DOS feeds each reserved part on a game update. */
int sfx_play_voice_pair(sfx *s, int index, int suffix, float volume);
/* Play the alert now and resume any other speech after it finishes. */
void sfx_play_priority_voice(sfx *s, int index, float volume);
int  sfx_voice_available(sfx *s, int index);   /* clip available for speech playback */
/* Play at a world position relative to the listener (cm; listener facing yaw degrees). */
void sfx_play_at(sfx *s, int index, float dx, float dz, float listener_yaw);
/* the same; half = 1: the level halved (the engine's cockpit-view flag, 0x10032ad0 edx). Both start the sample
 * distance / 331 m/s late (0x10032ad0 -> 0x100328e0) */
void sfx_play_at_h(sfx *s, int index, float dx, float dz, float listener_yaw, int half);
/* the engine's positional sound (0x10032bf0 -> 0x10032ad0): (dx, dy, dz) is the vector the CALLER passes, relative to
 * the camera (PTR_DAT_1024e1cc +0 / +4 / +8, yaw +0xc) - most callers pass position - camera, but footsteps / gait
 * (0x1000b370), weapons (0x10043b59), effects (0x10045fca) and object loops (0x10032cc0) pass camera - position, so
 * these callers reverse the vector before it reaches the pan calculation.
 * Volume and delay by the 3D distance */
void sfx_play_at3(sfx *s, int index, float dx, float dy, float dz, float listener_yaw, int half);
void sfx_play_positional(sfx *s, int index, int volume_percent, int pan, double delay);
/* DOS positional samples reserve a channel, then use the camera angle on the buffer feed.
 * input_clock selects live control ticks in place of the world updates. */
void sfx_play_dos_positional(sfx *s, int index, int volume_percent,
                             int32_t bearing, int32_t listener, int tick, int delay, int input_clock);
/* A clock set to -1 skips feeding its sounds on the current pass. */
void sfx_dos_update(sfx *s, int world_tick, int input_tick, int32_t listener);
/* the engine's positional pan (0x10032c10) for that vector: 15..111, and as the port's pan */
int   sfx_pos_pan_engine(float dx, float dz, float listener_yaw);
float sfx_pos_pan(float dx, float dz, float listener_yaw);
/* Play caller-owned unsigned 8-bit mono PCM at `rate` Hz (data must stay valid while playing).
 * loop = 1 repeats until sfx_stop_loops. Returns 0 on success. */
int  sfx_play_pcm(sfx *s, const unsigned char *pcm, int len, int rate, float volume, int loop);
void sfx_stop_loops(sfx *s);
/* Pause speech and music and end one-shot effects. DOS also ends scenery
 * loops at their handles while the Sound Blaster finishes buffered output. */
void sfx_pause(sfx *s, int on);
/* 1 while a voice is playing sound `index` */
int  sfx_playing(sfx *s, int index);
/* 1 while a voice-channel sound (sfx_play_voice) plays */
int  sfx_voice_busy(sfx *s);
/* stop the voice-channel sound `index` (the end sequence's flush cutting a message line, 0x10031640) */
void sfx_stop_voice(sfx *s, int index);
/* Decode SFLX to caller-freed unsigned 8-bit PCM at 11025 Hz. Returns bytes or -1.
 * If requested, dos_chunk receives the number of samples per DOS feed. */
int sfx_decode_sflx(const unsigned char *rec, size_t len, unsigned char **out, int *dos_chunk);
/* Play caller-owned 8-bit PCM on the voice channel at rate Hz. Pass the decoded chunk size
 * for DOS SFLX speech, or zero for direct PCM. Returns 0 if queued, -1 if silent or unavailable. */
int sfx_play_pcm_voice(sfx *s, const unsigned char *pcm, int len, int rate, float volume, int dos_chunk);
/* stop every voice playing this buffer (sfx_play_pcm) */
void sfx_stop_pcm(sfx *s, const unsigned char *pcm);
int sfx_pcm_playing(sfx *s, const unsigned char *pcm);
/* set the volume (EFFECTS-scaled) and pan of every voice playing this buffer (a positional loop) */
void sfx_pcm_level(sfx *s, const unsigned char *pcm, float volume, float pan);
void sfx_scenery_level(sfx *s, const unsigned char *pcm, int level, float pan);
/* set the playback rate (Hz) of every voice playing this buffer (AIL_set_sample_playback_rate) */
void sfx_pcm_rate(sfx *s, const unsigned char *pcm, int rate);
/* Music: called from the audio thread to add `frames` stereo float frames into out. */
typedef void (*sfx_music_fn)(void *user, float *out, int frames);
void sfx_set_music(sfx *s, sfx_music_fn fn, void *user);
int  sfx_rate(const sfx *s);
void sfx_lock(sfx *s);
void sfx_unlock(sfx *s);
/* Decode a record to 8-bit unsigned samples (for tests). Returns sample count, or -1. */
int  sfx_decode(prj_archive *a, int index, unsigned char **out);

/* TEST ONLY: with MW2_SFX_LOG set every play is printed (stderr) with this clock (seconds, set by the caller) */
#ifdef MW2_RELEASE
#define sfx_log_time (-1.0)
#else
extern double sfx_log_time;
#endif

#endif
