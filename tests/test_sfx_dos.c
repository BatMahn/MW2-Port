/* Test cancelled speech and changing DOS scenery pitch without a host callback. */
#include "../src/sfx.c"
#include <assert.h>

static void mix_block(sfx *s, float *samples)
{
    const int first = 333;
    const int frame_bytes = 2 * sizeof(float);
    mix(s, (Uint8 *)samples, first * frame_bytes);
    mix(s, (Uint8 *)(samples + first * 2), (DOS_DMA_OUTPUT_FRAMES - first) * frame_bytes);
}

int main(void)
{
    const SDL_AudioSpec format = {SDL_AUDIO_F32, 2, SFX_OUTPUT_RATE};
    sfx s = {.dos = 1, .rate = format.freq};
    s.stream = SDL_CreateAudioStream(&format, &format);
    assert(s.stream);
    unsigned char head[DOS_DMA_FRAMES];
    memset(head, 192, sizeof head);
    float samples[DOS_DMA_OUTPUT_FRAMES * 2];

    assert(sfx_play_pcm_voice(&s, head, sizeof head, DOS_DIGITAL_RATE, 1.0f, sizeof head) == 0);
    sfx_stop_pcm(&s, head);
    sfx_dos_update(&s, 120, -1, 0);
    mix_block(&s, samples);
    assert(samples[0] == 0 && !sfx_voice_busy(&s));

    unsigned char varying[2048];
    for (size_t i = 0; i < sizeof varying; i++) varying[i] = (unsigned char)(128 + i % 64);
    assert(sfx_play_pcm(&s, varying, sizeof varying, 11466, 1.0f, 1) == 0);
    mix_block(&s, samples);
    assert((int)s.v[DOS_ONESHOT_CHANNELS].pos == 532);
    sfx_pcm_rate(&s, varying, 9922);
    mix_block(&s, samples);
    assert(samples[13 * DOS_OUTPUT_HOLD * 2] == 14.0f / 128.0f);
    assert((int)s.v[DOS_ONESHOT_CHANNELS].pos == 993);
    sfx_pcm_rate(&s, varying, 11135);
    mix_block(&s, samples);
    assert(samples[6 * DOS_OUTPUT_HOLD * 2] == (varying[532 + 5] - 128) / 128.0f);
    assert((int)s.v[DOS_ONESHOT_CHANNELS].pos == 1505);

    SDL_DestroyAudioStream(s.stream);
    return 0;
}
