#ifndef RB_AUDIO_H
#define RB_AUDIO_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "anlz.h"

#define RB_RATE 44100
#define RB_PERIOD 256
#define RB_CACHE_FRAMES 4096
#define RB_ONE 65536u
#define RB_FX_BEAT_DEFAULT 2u
#define RB_FX_BEAT_COUNT 5u

typedef enum {
    RB_FX_NONE,
    RB_FX_ECHO,
    RB_FX_TRANS,
    RB_FX_REVERB
} RbEffect;

typedef struct RbDsp RbDsp;

typedef struct {
    void *file;
    RbDsp *dsp;
    uint64_t frames, position, cache_start;
    uint64_t loop_start, loop_end, transport_cue;
    unsigned rate, channels, cache_count, step, channel_gain, trim;
    bool playing, looping, monitor, quantize, previewing, key_lock;
    int eq[3], filter, jog_direction;
    RbEffect effect;
    unsigned effect_mix, effect_beat, meter;
    double manual_bpm;
    RbAnalysis analysis;
    RbCue cue[8];
    int16_t cache[RB_CACHE_FRAMES * 2];
} RbDeck;

typedef struct {
    void *master, *phones;
    unsigned underruns, channels;
} RbAudio;

bool rb_deck_load(RbDeck *deck, const char *path, const char *analysis_path, double bpm);
void rb_deck_close(RbDeck *deck);
void rb_deck_cue(RbDeck *deck, unsigned slot, bool set);
bool rb_deck_loop(RbDeck *deck);
bool rb_deck_sync(RbDeck *deck, const RbDeck *leader);
double rb_deck_bpm(const RbDeck *deck);
double rb_deck_seconds(const RbDeck *deck);
size_t rb_deck_beat(const RbDeck *deck, double at_ms);
void rb_mix(RbDeck deck[2], int16_t *master, int16_t *phones,
            unsigned count, unsigned fader, unsigned volume, unsigned peak[2]);
bool rb_audio_open(RbAudio *audio, const char *master, const char *phones);
bool rb_audio_open_four(RbAudio *audio, const char *device);
bool rb_audio_has_phones(const RbAudio *audio);
bool rb_audio_write(RbAudio *audio, const int16_t *master, const int16_t *phones, unsigned count);
void rb_audio_idle(RbAudio *audio);
void rb_audio_close(RbAudio *audio);

#endif
