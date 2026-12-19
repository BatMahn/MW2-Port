#include "sfx.c"

static void refill(sfx *mixer, float *out)
{
    memset(out, 0, DOS_DMA_FRAMES * 2 * sizeof *out);
    mix_voices(mixer, out, DOS_DMA_FRAMES);
    for (int i = 0; i < DOS_DMA_FRAMES * 2; i++) out[i] = dos_dac_level(out[i]);
}

static int test_dos_speech(sfx *mixer)
{
    enum { FRAMES = DOS_DMA_FRAMES, SAMPLES = FRAMES };
    unsigned char head[SAMPLES], suffix[SAMPLES];
    float buffer[FRAMES * 2];
    memset(head, 160, sizeof head);
    memset(suffix, 192, sizeof suffix);
    mixer->rate = SFX_OUTPUT_RATE;
    mixer->cache[65] = (clip){.data = head, .len = SAMPLES, .dos_chunk = SAMPLES};
    mixer->cache[80] = (clip){.data = suffix, .len = SAMPLES, .dos_chunk = SAMPLES};
    if (!sfx_play_voice_pair(mixer, 65, 80, 1.0f)) return 1;
    refill(mixer, buffer);
    if (buffer[0] != 0 || !sfx_voice_busy(mixer)) {
        fprintf(stderr, "DOS speech began before the first game feed\n");
        return 1;
    }
    sfx_dos_update(mixer, 1, -1, 180 * 65536);
    sfx_dos_update(mixer, 2, -1, 180 * 65536);
    refill(mixer, buffer);
    const float head_level = 25.0f / 128.0f, suffix_level = 50.0f / 128.0f;
    if (buffer[0] != head_level || buffer[1] != buffer[0] || !sfx_voice_busy(mixer)) {
        fprintf(stderr, "DOS radio head lost its samples, stereo balance, or channel\n");
        return 1;
    }
    refill(mixer, buffer);
    refill(mixer, buffer);
    if (buffer[0] != 0 || buffer[FRAMES * 2 - 1] != 0 || !sfx_voice_busy(mixer) || mixer->v[0].index != 80) {
        fprintf(stderr, "DOS radio suffix must wait silently on the original channel\n");
        return 1;
    }
    sfx_dos_update(mixer, 3, -1, 180 * 65536);
    refill(mixer, buffer);
    if (buffer[0] != suffix_level || buffer[1] != buffer[0] || !sfx_voice_busy(mixer)) {
        fprintf(stderr, "DOS radio suffix did not start on its feed or retain the channel for its end marker\n");
        return 1;
    }
    sfx_dos_update(mixer, 4, -1, 0);
    refill(mixer, buffer);
    if (buffer[0] != 0 || sfx_voice_busy(mixer)) {
        fprintf(stderr, "DOS radio suffix did not retire after its end marker\n");
        return 1;
    }

    if (sfx_play_pcm_voice(mixer, head, SAMPLES, 11025, 1.0f, SAMPLES) != 0) return 1;
    refill(mixer, buffer);
    if (buffer[0] != 0 || !sfx_voice_busy(mixer)) {
        fprintf(stderr, "DOS file-backed speech began before its game feed\n");
        return 1;
    }
    sfx_dos_update(mixer, 5, -1, 0);
    sfx_dos_update(mixer, 6, -1, 0);
    refill(mixer, buffer);
    if (buffer[0] != head_level || sfx_voice_busy(mixer)) {
        fprintf(stderr, "DOS file-backed speech did not play and retire on its feed\n");
        return 1;
    }
    return 0;
}

static void test_music(void *user, float *out, int frames)
{
    (void)user;
    for (int i = 0; i < frames * 2; i++) out[i] = -1.0f / 1024.0f;
}

static int test_dos_dac(void)
{
    unsigned char pcm[] = {129, 127, 255, 0};
    clip sound = {.data = pcm, .len = (int)sizeof pcm};
    const voice first = {.c = &sound, .step = 1, .l = 0.5f, .r = 1, .dos_buffer = -1};
    sfx mixer = {.dos = 1, .music = test_music};
    mixer.v[0] = mixer.v[1] = first;
    dos_dma_start(&mixer);
    float first_half[DOS_DMA_OUTPUT_FRAMES * 2];
    mix(&mixer, (Uint8 *)first_half, sizeof first_half);
    float out[16 * 2];
    mix(&mixer, (Uint8 *)out, 3 * 2 * (int)sizeof *out);
    mix(&mixer, (Uint8 *)(out + 6), (int)sizeof out - 3 * 2 * (int)sizeof *out);
    const float left[] = {1.0f / 128.0f, -1.0f / 128.0f, 127.0f / 128.0f, -1.0f};
    const float right[] = {2.0f / 128.0f, -2.0f / 128.0f, 127.0f / 128.0f, -1.0f};
    for (int i = 0; i < 16; i++) {
        const float music = -1.0f / 1024.0f;
        if (out[2 * i] != fmaxf(-1, left[i / 4] + music) || out[2 * i + 1] != fmaxf(-1, right[i / 4] + music)) {
            fprintf(stderr, "DOS DAC did not quantize the effects sum before adding music\n");
            return 1;
        }
    }
    mixer.v[0] = mixer.v[1] = first;
    mixer.v[0].l = 0.5f + 1.0f / 1024.0f;
    mixer.v[1].l = 0.5f - 1.0f / 1024.0f;
    float digital[DOS_DMA_FRAMES * 2];
    refill(&mixer, digital);
    if (digital[0] != 0 || digital[2] != -2.0f / 128.0f) {
        fprintf(stderr, "DOS DAC kept fractions that Miles drops from each contribution\n");
        return 1;
    }
    return 0;
}

static int test_dos_pan(sfx *mixer)
{
    enum { SAMPLES = 2 * DOS_DMA_FRAMES };
    unsigned char pcm[SAMPLES];
    float out[DOS_DMA_FRAMES * 2];
    memset(pcm, 192, sizeof pcm);
    mixer->cache[316] = (clip){.data = pcm, .len = SAMPLES, .dos_chunk = SAMPLES};

    sfx_play_dos_positional(mixer, 316, 100, 0, 0, 0, 0, 0);
    sfx_dos_update(mixer, 1, -1, -90 * 65536);
    refill(mixer, out);
    if (out[0] != 50.0f / 128.0f || out[1] != 11.0f / 128.0f) {
        fprintf(stderr, "DOS pan 15 did not favour the left speaker\n");
        return 1;
    }
    sfx_dos_update(mixer, 2, -1, 90 * 65536);
    refill(mixer, out);
    if (out[0] != 12.0f / 128.0f || out[1] != 50.0f / 128.0f) {
        fprintf(stderr, "DOS pan 111 did not favour the right speaker\n");
        return 1;
    }
    return 0;
}

static int test_dos_dma(void)
{
    unsigned char pcm[3 * DOS_DMA_FRAMES];
    float half[DOS_DMA_OUTPUT_FRAMES * 2];
    memset(pcm, 160, sizeof pcm);
    clip sound = {.data = pcm, .len = (int)sizeof pcm};
    sfx mixer = {.dos = 1};
    mixer.v[0] = (voice){.c = &sound, .step = 1, .l = 1, .r = 1, .dos_buffer = -1};
    dos_dma_start(&mixer);

    mix(&mixer, (Uint8 *)half, 220 * 2 * (int)sizeof *half);
    if (mixer.v[0].pos != 0) {
        fprintf(stderr, "DOS DMA mixed before the first 5 ms poll\n");
        return 1;
    }
    mix(&mixer, (Uint8 *)half, 2 * (int)sizeof *half);
    if (half[0] != 0 || mixer.v[0].pos != DOS_DMA_FRAMES) {
        fprintf(stderr, "DOS DMA first poll did not fill the inactive half\n");
        return 1;
    }
    mix(&mixer, (Uint8 *)half, (DOS_DMA_OUTPUT_FRAMES - 221) * 2 * (int)sizeof *half);
    if (half[0] != 0 || mixer.v[0].pos != DOS_DMA_FRAMES) return 1;

    mix(&mixer, (Uint8 *)half, sizeof half);
    if (half[0] != 0.25f || mixer.v[0].pos != 2 * DOS_DMA_FRAMES) return 1;
    mix(&mixer, (Uint8 *)half, sizeof half);
    if (half[0] != 0.25f || mixer.v[0].c || mixer.dos_dma_frame != 0) {
        fprintf(stderr, "DOS DMA did not retire the handle at its last refill\n");
        return 1;
    }
    mix(&mixer, (Uint8 *)half, sizeof half);
    if (half[0] != 0.25f || half[DOS_DMA_OUTPUT_FRAMES * 2 - 1] != 0.25f) {
        fprintf(stderr, "DOS DMA lost the last half after retiring its handle\n");
        return 1;
    }
    mix(&mixer, (Uint8 *)half, sizeof half);
    if (half[0] != 0 || mixer.dos_dma_state != DOS_DMA_RUNNING) return 1;
    mix(&mixer, (Uint8 *)half, 512 * 2 * (int)sizeof *half);
    if (half[0] != 0 || mixer.dos_dma_state != DOS_DMA_DRAINING) return 1;
    mix(&mixer, (Uint8 *)half, (DOS_DMA_OUTPUT_FRAMES - 512) * 2 * (int)sizeof *half);
    if (mixer.dos_dma_state != DOS_DMA_STOPPED) {
        fprintf(stderr, "DOS DMA did not stop at the boundary after three empty refills\n");
        return 1;
    }
    return 0;
}

static int test_dos_fixed_pan(SDL_AudioStream *stream)
{
    unsigned char data[2 * DOS_DMA_FRAMES];
    float output[DOS_DMA_OUTPUT_FRAMES * 2];
    sfx mixer = {.dos = 1, .rate = SFX_OUTPUT_RATE, .stream = stream};
    memset(data, 192, sizeof data);
    mixer.cache[219] = (clip){.data = data, .len = (int)sizeof data, .dos_chunk = DOS_DMA_FRAMES};

    sfx_play(&mixer, 219, 100, sfx_pan(111, 1));
    sfx_dos_update(&mixer, -1, 182, -90 * 65536);
    mix(&mixer, (Uint8 *)output, sizeof output);
    if (!sfx_playing(&mixer, 219) || mixer.dos_dma_state != DOS_DMA_STOPPED || mixer.v[0].dos_buffer != 0 ||
        output[DOS_DMA_OUTPUT_FRAMES * 2 - 1] != 0) {
        fprintf(stderr, "DOS fixed-pan cue did not wait for the world feed\n");
        return 1;
    }

    sfx_dos_update(&mixer, 182, -1, -90 * 65536);
    mix(&mixer, (Uint8 *)output, sizeof output);
    if (mixer.dos_dma_state != DOS_DMA_RUNNING || mixer.v[0].dos_buffer != 1 || output[1] != 0) {
        fprintf(stderr, "DOS fixed-pan feed did not start DMA in the inactive half\n");
        return 1;
    }
    sfx_dos_update(&mixer, 183, -1, 90 * 65536);
    mix(&mixer, (Uint8 *)output, sizeof output);
    if (output[0] != 12.0f / 128.0f || output[1] != 50.0f / 128.0f) {
        fprintf(stderr, "DOS fixed-pan cue changed pan with the camera\n");
        return 1;
    }
    sfx_dos_update(&mixer, 184, -1, 0);
    mix(&mixer, (Uint8 *)output, sizeof output);
    if (sfx_playing(&mixer, 219) || output[0] != 12.0f / 128.0f || output[1] != 50.0f / 128.0f) {
        fprintf(stderr, "DOS fixed-pan cue lost its final block or held its handle past the end marker\n");
        return 1;
    }
    return 0;
}

static int test_dos_pause(SDL_AudioStream *stream)
{
    unsigned char speech[4 * DOS_DMA_FRAMES], scenery[4 * DOS_DMA_FRAMES];
    float output[DOS_DMA_OUTPUT_FRAMES * 2];
    sfx mixer = {.dos = 1, .rate = SFX_OUTPUT_RATE, .stream = stream};
    memset(speech, 192, sizeof speech);
    memset(scenery, 160, sizeof scenery);
    mixer.cache[65] = (clip){.data = speech, .len = (int)sizeof speech, .dos_chunk = DOS_DMA_FRAMES};
    if (!sfx_play_voice(&mixer, 65, 1) ||
        sfx_play_pcm(&mixer, scenery, (int)sizeof scenery, DOS_DIGITAL_RATE, 1, 1) != 0) return 1;
    sfx_dos_update(&mixer, 0, -1, 0);
    mix(&mixer, (Uint8 *)output, sizeof output);
    sfx_pause(&mixer, 1);
    mix(&mixer, (Uint8 *)output, sizeof output);
    if (output[0] == 0 || !sfx_voice_busy(&mixer) || mixer.v[0].pos != DOS_DMA_FRAMES ||
        mixer.v[DOS_ONESHOT_CHANNELS].pos != 0) {
        fprintf(stderr, "DOS pause lost staged audio or advanced a paused source\n");
        return 1;
    }
    for (int half = 0; half < 4; half++) mix(&mixer, (Uint8 *)output, sizeof output);
    sfx_pause(&mixer, 0);
    mix(&mixer, (Uint8 *)output, sizeof output);
    if (mixer.dos_dma_state != DOS_DMA_STOPPED || output[0] != 0 || mixer.v[0].pos != DOS_DMA_FRAMES) {
        fprintf(stderr, "DOS pause left audio queued for playback on resume\n");
        return 1;
    }
    sfx_dos_update(&mixer, 1, -1, 0);
    sfx_pcm_rate(&mixer, scenery, DOS_DIGITAL_RATE);
    mix(&mixer, (Uint8 *)output, sizeof output);
    if (mixer.dos_dma_state != DOS_DMA_RUNNING || mixer.v[0].pos != 2 * DOS_DMA_FRAMES ||
        mixer.v[DOS_ONESHOT_CHANNELS].pos != DOS_DMA_FRAMES) {
        fprintf(stderr, "DOS scenery and speech did not continue at their respective sample positions\n");
        return 1;
    }
    return 0;
}

static int test_dos_paused_feed(SDL_AudioStream *stream)
{
    unsigned char speech[3 * DOS_DMA_FRAMES];
    float output[DOS_DMA_FRAMES * 2];
    memset(speech, 192, sizeof speech);
    for (int feeds = 0; feeds <= 3; feeds++) {
        sfx mixer = {.dos = 1, .rate = SFX_OUTPUT_RATE, .stream = stream};
        const int length = feeds == 3 ? DOS_DMA_FRAMES : (int)sizeof speech;
        mixer.cache[65] = (clip){.data = speech, .len = length, .dos_chunk = DOS_DMA_FRAMES};
        if (!sfx_play_voice(&mixer, 65, 1)) return 1;
        for (int i = 0; i < (feeds == 3 ? 1 : feeds); i++) sfx_dos_update(&mixer, 0, -1, 0);
        sfx_pause(&mixer, 1);
        sfx_dos_update(&mixer, 0, -1, 0);
        refill(&mixer, output);
        const int playing = feeds < 2;
        if ((output[0] != 0) != playing || mixer.v[0].dos_held == playing) {
            fprintf(stderr, "DOS pause feeder handled speech phase %d incorrectly\n", feeds);
            return 1;
        }
    }
    return 0;
}

int main(void)
{
    enum { FRAMES = DOS_DMA_FRAMES, SAMPLES = 3072 };
    unsigned char data[SAMPLES];
    float buffer[FRAMES * 2];
    sfx mixer = {.dos = 1};
    memset(data, 160, sizeof data);
    mixer.cache[316] = (clip){.data = data, .len = SAMPLES, .dos_chunk = SAMPLES};
    mixer.cache[317] = mixer.cache[316];
    const voice sound = {.c = &mixer.cache[316], .step = 1, .l = 1, .r = 1,
                         .index = 316, .dos_buffer = -1};
    mixer.v[0] = sound;

    for (int block = 0; block < SAMPLES / FRAMES; block++) {
        refill(&mixer, buffer);
        if (sound_at_cap(&mixer, 316, 1, NULL) != (block < SAMPLES / FRAMES - 1)) {
            fprintf(stderr, "DOS effect has the wrong channel state after buffer %d\n", block + 1);
            return 1;
        }
    }
    if (mixer.mixed_frames != SAMPLES || buffer[FRAMES * 2 - 1] <= 0) {
        fprintf(stderr, "DOS effect lost samples at the end of a buffer\n");
        return 1;
    }

    mixer.v[0] = sound;
    const double enhanced_step = 0.25;
    mixer.v[0].step = enhanced_step;
    mixer.v[0].pos = SAMPLES - FRAMES * enhanced_step;
    mixer.v[0].loop = 1;
    mixer.v[1] = sound;
    mixer.v[1].step = enhanced_step;
    mixer.v[1].pos = mixer.v[0].pos;
    mixer.v[1].is_voice = SFX_SPEECH;
    mixer.v[1].suffix = 317;
    mixer.dos = 0;
    mix(&mixer, (Uint8 *)buffer, sizeof buffer);
    mix(&mixer, (Uint8 *)buffer, sizeof buffer);
    mixer.dos = 1;
    if (mixer.v[0].c != sound.c || mixer.v[0].pos != FRAMES * enhanced_step ||
        mixer.v[1].c != &mixer.cache[317] || mixer.v[1].pos != FRAMES * enhanced_step) {
        fprintf(stderr, "Loop or speech continuation lost its channel at the buffer boundary\n");
        return 1;
    }

    const SDL_AudioSpec format = {.format = SDL_AUDIO_F32, .channels = 2, .freq = 44100};
    mixer.stream = SDL_CreateAudioStream(&format, &format);
    if (!mixer.stream) {
        fprintf(stderr, "Could not create the test audio stream: %s\n", SDL_GetError());
        return 1;
    }
    mixer.v[0] = sound;
    mixer.v[0].dos_start = (dos_sound_start){.tick = 12, .clock = DOS_SOUND_INPUT_POSITION};
    mixer.v[0].dos_buffer = 0;
    mixer.v[1] = sound;
    mixer.v[1].dos_start = (dos_sound_start){.tick = 9};
    mixer.v[1].dos_buffer = 0;
    sfx_dos_update(&mixer, -1, 11, 0);
    const int both_pending = mixer.v[0].dos_buffer == 0 && mixer.v[1].dos_buffer == 0;
    sfx_dos_update(&mixer, -1, 12, 0);
    const int input_started = mixer.v[0].dos_buffer == 1 && mixer.v[1].dos_buffer == 0;
    sfx_dos_update(&mixer, 9, -1, 0);
    const int world_started = mixer.v[0].dos_buffer == 1 && mixer.v[1].dos_buffer == 1;
    if (!both_pending || !input_started || !world_started) {
        fprintf(stderr, "DOS positional sounds used the wrong input or world clock\n");
        return 1;
    }

    /* Miles still holds the handle while an already exhausted sample waits
     * for the end marker in the other buffer. */
    mixer.v[1].c = NULL;
    for (int block = 0; block <= SAMPLES / FRAMES; block++)
        refill(&mixer, buffer);
    if (!sound_at_cap(&mixer, 316, 1, NULL) || mixer.v[0].pos != SAMPLES ||
        buffer[0] != 0 || buffer[FRAMES * 2 - 1] != 0) {
        fprintf(stderr, "DOS effect did not wait silently for its end marker\n");
        return 1;
    }
    sfx_dos_update(&mixer, -1, 13, 0);
    refill(&mixer, buffer);
    if (sound_at_cap(&mixer, 316, 1, NULL)) {
        fprintf(stderr, "DOS effect kept its channel after its end marker was consumed\n");
        return 1;
    }

    enum { CHUNK = 8192, TAIL = 4096 };
    unsigned char long_data[CHUNK + TAIL];
    memset(long_data, 160, CHUNK);
    memset(long_data + CHUNK, 192, TAIL);
    mixer.cache[316] = (clip){.data = long_data, .len = CHUNK + TAIL, .dos_chunk = CHUNK};
    mixer.v[0] = sound;
    mixer.v[0].dos_buffer = 0;
    sfx_dos_update(&mixer, 14, -1, 0);
    for (int block = 0; block < CHUNK / FRAMES; block++)
        refill(&mixer, buffer);
    refill(&mixer, buffer);
    if (mixer.v[0].pos != CHUNK || buffer[0] != 0 || buffer[FRAMES * 2 - 1] != 0) {
        fprintf(stderr, "DOS effect played samples from an unfilled buffer\n");
        return 1;
    }
    sfx_dos_update(&mixer, 15, -1, 0);
    sfx_dos_update(&mixer, 16, -1, 0);
    if (mixer.v[0].dos_buffer != 2) {
        fprintf(stderr, "DOS feeder replaced its active buffer before the mixer switched halves\n");
        return 1;
    }
    refill(&mixer, buffer);
    if (mixer.v[0].pos != CHUNK + FRAMES || buffer[0] != 0.5f) {
        fprintf(stderr, "DOS effect did not resume at the start of the supplied buffer\n");
        return 1;
    }
    sfx_dos_update(&mixer, 17, -1, 0);
    for (int block = 1; block < TAIL / FRAMES; block++)
        refill(&mixer, buffer);
    if (sound_at_cap(&mixer, 316, 1, NULL) || buffer[FRAMES * 2 - 1] <= 0) {
        fprintf(stderr, "DOS effect did not finish its last supplied buffer\n");
        return 1;
    }
    const int mixer_result = test_dos_speech(&mixer) || test_dos_pan(&mixer) ||
                             test_dos_fixed_pan(mixer.stream) || test_dos_pause(mixer.stream) ||
                             test_dos_paused_feed(mixer.stream);
    SDL_DestroyAudioStream(mixer.stream);
    return mixer_result || test_dos_dac() || test_dos_dma();
}
