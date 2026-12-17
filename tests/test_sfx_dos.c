/* Test mixer timing without a host audio callback or game assets. */
#include "../src/sfx.c"
#include <assert.h>

enum { HOST_BLOCK = 2048, HOST_FRAME_BYTES = 2 * sizeof(float) };

static void read_block(sfx *s, float samples[HOST_BLOCK * 2])
{
    /* The SDL request size can change independently of a DOS DMA block. */
    const int first = 333;
    mix(s, (Uint8 *)samples, first * HOST_FRAME_BYTES);
    mix(s, (Uint8 *)(samples + first * 2), (HOST_BLOCK - first) * HOST_FRAME_BYTES);
}

int main(void)
{
    const SDL_AudioSpec format = {SDL_AUDIO_F32, 2, 44100};
    sfx s = {.dos = 1, .rate = format.freq};
    s.stream = SDL_CreateAudioStream(&format, &format);
    assert(s.stream);
    unsigned char head[512], suffix[515];
    memset(head, 192, sizeof head);
    memset(suffix, 160, sizeof suffix);
    s.cache[65] = (clip){head, sizeof head, 0};
    s.cache[80] = (clip){suffix, sizeof suffix, 0};
    float samples[HOST_BLOCK * 2];
    const float head_gain = 50.0f / 128.0f, suffix_gain = 25.0f / 128.0f;

    assert(sfx_play_voice_pair(&s, 65, 80, 1.0f));
    read_block(&s, samples);
    assert(samples[0] == 0 && sfx_voice_busy(&s));

    sfx_dos_update(&s, 100);
    read_block(&s, samples);
    assert(samples[0] == 0 && sfx_voice_busy(&s));
    assert(s.v[0].index == 80 && s.v[0].start_tick == DOS_SPEECH_WAIT_SUFFIX);

    sfx_dos_update(&s, 110);
    read_block(&s, samples);
    assert(samples[0] == head_gain && samples[1] == head_gain);
    assert(samples[HOST_BLOCK * 2 - 2] == (head_gain + 3 * suffix_gain) / 4);
    assert(sfx_voice_busy(&s));

    read_block(&s, samples);
    assert(samples[0] == suffix_gain && !sfx_voice_busy(&s));
    read_block(&s, samples);
    assert(samples[0] == suffix_gain);
    assert(samples[2 * 4 * 2] == suffix_gain && samples[3 * 4 * 2] == 0);

    assert(sfx_play_pcm_voice(&s, head, sizeof head, 11025, 1.0f) == 0);
    sfx_stop_pcm(&s, head);
    sfx_dos_update(&s, 120);
    read_block(&s, samples);
    assert(samples[0] == 0 && !sfx_voice_busy(&s));

    s.cache[70] = (clip){head, sizeof head, 0};
    sfx_play_dos_positional(&s, 70, 100, 64, 120, 5);
    sfx_dos_update(&s, 124);
    read_block(&s, samples);
    assert(samples[0] == 0 && sfx_playing(&s, 70));

    sfx_dos_update(&s, 125);
    read_block(&s, samples);
    assert(samples[0] == 0 && !sfx_playing(&s, 70));
    read_block(&s, samples);
    assert(samples[0] > 0 && samples[0] == samples[1]);

    unsigned char overlap[] = {129, 127, 255, 0};
    s.cache[71] = (clip){overlap, sizeof overlap, 0};
    s.cache[72] = (clip){overlap, sizeof overlap, 0};
    sfx_play(&s, 71, 64, 0.0f);
    sfx_play(&s, 72, 64, 0.0f);
    read_block(&s, samples);
    read_block(&s, samples);
    /* The contributions add before rounding, with signed 8-bit limits. */
    assert(samples[0] == 1.0f / 128.0f);
    assert(samples[8] == -2.0f / 128.0f);
    assert(samples[16] == 127.0f / 128.0f);
    assert(samples[24] == -1.0f);

    unsigned char varying[2048];
    for (size_t i = 0; i < sizeof varying; i++) varying[i] = (unsigned char)(128 + i % 64);
    assert(sfx_play_pcm(&s, varying, sizeof varying, 11466, 1.0f, 1) == 0);
    read_block(&s, samples);
    assert((int)s.v[8].pos == 532);
    sfx_pcm_rate(&s, varying, 9922);
    read_block(&s, samples);
    assert(samples[13 * 4 * 2] == 14.0f / 128.0f);
    assert((int)s.v[8].pos == 993);
    sfx_pcm_rate(&s, varying, 11135);
    read_block(&s, samples);
    assert(samples[6 * 4 * 2] == (varying[532 + 5] - 128) / 128.0f);
    assert((int)s.v[8].pos == 1505);

    SDL_DestroyAudioStream(s.stream);
    return 0;
}
