/*
 * sfx.h - sound effects: the game's SNDS records mixed through SDL audio.
 *
 * SNDS record (engine sound code 0x100314e9..: 11025 Hz): "SFLX", u32 length of the rest,
 * u32 (51 in samples seen; unknown), then unsigned 8-bit mono samples. Records are addressed by
 * their PRJ index, as the weapon table (+0x24) and the message table (0x1024f144) do.
 */
#ifndef MW2_SFX_H
#define MW2_SFX_H

#include "prj.h"

typedef struct sfx_s sfx;

/* Opens an SDL audio device (SDL_INIT_AUDIO must be initialised). NULL if unavailable. */
sfx *sfx_create(prj_archive *a, int dos);
void sfx_destroy(sfx *s);
/* Play SNDS record index (1-based PRJ index) at the requested engine level.
 * Pan ranges from -1 (left) to 1 (right). The DOS mixer clamps after
 * scaling by the Effects slider, including requests above level 127. */
void sfx_play(sfx *s, int index, int level, float pan);
/* an engine pan (0..127, 0x40 centre) as the port's pan (-1 left .. 1 right: the far side scaled by 1 - |pan|):
 * pan < 0x40 turns the left channel down (DOSBox: 0x2f right of centre), > 0x40 the right (0x4f: R 0.75) */
static inline float sfx_pan(int p)
{
    float l = p >= 63 ? 1.0f : (float)(2 * p) / 128.0f, r = 127 - p >= 63 ? 1.0f : (float)(2 * (127 - p)) / 128.0f;
    return l < 1.0f ? 1.0f - l : r < 1.0f ? r - 1.0f : 0.0f;
}
/* The EFFECTS and VOICE sliders (MW2SND.CFG +4 / +8, 16.16): every sound scaled by effects, voice lines (sfx_play_voice)
 * by voice instead. */
void sfx_set_gains(sfx *s, float effects, float voice);
int sfx_play_voice(sfx *s, int index, float volume);
/* Play both parts on one voice. DOS feeds the reserved suffix on a game update. */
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
 * their pan is mirrored (DOSBox: an LRM explosion straight ahead with the view glanced right is heard on the right).
 * Volume and delay by the 3D distance */
void sfx_play_at3(sfx *s, int index, float dx, float dy, float dz, float listener_yaw, int half);
void sfx_play_positional(sfx *s, int index, int volume_percent, int pan, double delay);
/* DOS one-shots reserve a channel immediately and wait for the simulation tick. */
void sfx_play_dos_positional(sfx *s, int index, int volume_percent, int pan, int tick, int delay);
void sfx_dos_update(sfx *s, int tick);
/* the engine's positional pan (0x10032c10) for that vector: 15..111, and as the port's pan */
int   sfx_pos_pan_engine(float dx, float dz, float listener_yaw);
float sfx_pos_pan(float dx, float dz, float listener_yaw);
/* Play caller-owned unsigned 8-bit mono PCM at `rate` Hz (data must stay valid while playing).
 * loop = 1 repeats until sfx_stop_loops. Returns 0 on success. */
int  sfx_play_pcm(sfx *s, const unsigned char *pcm, int len, int rate, float volume, int loop);
void sfx_stop_loops(sfx *s);
/* the in-game menu's pause (engine 0x10031f30 / 0x10031f50): one-shot effects end, voice, loops and music hold */
void sfx_pause(sfx *s, int on);
/* 1 while a voice is playing sound `index` */
int  sfx_playing(sfx *s, int index);
/* 1 while a voice-channel sound (sfx_play_voice) plays */
int  sfx_voice_busy(sfx *s);
/* stop the voice-channel sound `index` (the end sequence's flush cutting a message line, 0x10031640) */
void sfx_stop_voice(sfx *s, int index);
/* decode an SFLX sound (a SNDS record or a disc .SFL file) to unsigned 8-bit at 11025 Hz; free(*out). Bytes, or -1 */
int  sfx_decode_sflx(const unsigned char *rec, size_t len, unsigned char **out);
/* Play caller-owned 8-bit PCM on the voice channel at rate Hz. Returns 0 if queued, -1 if silent or unavailable. */
int sfx_play_pcm_voice(sfx *s, const unsigned char *pcm, int len, int rate, float volume);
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
extern double sfx_log_time;

#endif
