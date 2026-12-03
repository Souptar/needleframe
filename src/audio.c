#define _POSIX_C_SOURCE 200809L
#include <alsa/asoundlib.h>
#include <alloca.h>
#include <errno.h>
#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <sndfile.h>
#include <string.h>
#include "audio.h"

#define RB_PCM_BUFFER_US 75000u
#define RB_PCM_PERIOD_US 6000u

#define RB_DELAY_FRAMES (RB_RATE * 3 + 1)
#define RB_ROOM_LEFT 1423u
#define RB_ROOM_RIGHT 2017u
#define RB_GRAIN_HOP 512u
#define RB_GRAIN_OVERLAP 128u
#define RB_GRAIN_SEARCH 448u

typedef struct {
    uint64_t expected;
    unsigned index, speed, natural_step;
    bool valid;
    int16_t block[RB_GRAIN_HOP][2], tail[RB_GRAIN_OVERLAP][2];
} RbStretch;

struct RbDsp {
    int low[2], wide[2], filtered[2];
    RbEffect last_effect;
    unsigned write_index, delay_age;
    RbStretch stretch;
    int16_t delay[RB_DELAY_FRAMES][2];
};

static uint64_t position_ms(const RbDeck *d, double ms)
{
    const double units = ms * ((double)d->rate * RB_ONE / 1000.0);
    const uint64_t length = d->frames * RB_ONE;
    if (units <= 0) return 0;
    return units < length ? (uint64_t)llround(units) : length;
}

double rb_deck_seconds(const RbDeck *d)
{
    return d->rate ? (double)d->position / d->rate / RB_ONE : 0;
}

void rb_deck_close(RbDeck *d)
{
    if (d->file) sf_close(d->file);
    free(d->dsp);
    rb_analysis_free(&d->analysis);
    memset(d, 0, sizeof(*d));
}

bool rb_deck_load(RbDeck *d, const char *path, const char *analysis_path, double bpm)
{
    SF_INFO format = {0};
    SNDFILE *source = sf_open(path, SFM_READ, &format);
    if (!source) return false;
    if (format.frames <= 0 || (uint64_t)format.frames > UINT64_MAX / RB_ONE ||
        format.samplerate < 8000 || format.samplerate > 192000 ||
        (format.channels != 1 && format.channels != 2)) {
        sf_close(source);
        return false;
    }
    RbAnalysis analysis = {0};
    if (analysis_path && rb_analysis_load(&analysis, analysis_path)) {
        sf_close(source);
        return false;
    }
    RbDsp *dsp = calloc(1, sizeof(*dsp));
    if (!dsp) {
        rb_analysis_free(&analysis);
        sf_close(source);
        return false;
    }
    rb_deck_close(d);
    d->file = source;
    d->dsp = dsp;
    d->frames = (uint64_t)format.frames;
    d->rate = (unsigned)format.samplerate;
    d->channels = (unsigned)format.channels;
    d->step = (unsigned)llround((double)d->rate / RB_RATE * RB_ONE);
    dsp->stretch.natural_step = d->step;
    d->channel_gain = 100;
    d->trim = 100;
    d->effect_mix = 50;
    d->effect_beat = RB_FX_BEAT_DEFAULT;
    d->manual_bpm = isfinite(bpm) && bpm >= 20 && bpm <= 400 ? bpm : 0;
    d->analysis = analysis;
    memcpy(d->cue, analysis.cues, sizeof(d->cue));
    d->quantize = true;
    sf_count_t cached = sf_readf_short(source, d->cache, RB_CACHE_FRAMES);
    if (cached <= 0) {
        rb_deck_close(d);
        return false;
    }
    d->cache_count = (unsigned)cached;
    return true;
}

size_t rb_deck_beat(const RbDeck *d, double at)
{
    size_t i = 0, end = d->analysis.beat_count;
    while (i < end) {
        size_t mid = i + (end - i) / 2;
        if (d->analysis.beats[mid].time_ms <= at) i = mid + 1;
        else end = mid;
    }
    return i ? i - 1 : 0;
}

static double beat_bpm(const RbDeck *d, size_t index)
{
    return d->analysis.beat_count ? d->analysis.beats[index].bpm100 / 100.0 : d->manual_bpm;
}

double rb_deck_bpm(const RbDeck *d)
{
    if (!d->file) return 0;
    return beat_bpm(d, rb_deck_beat(d, rb_deck_seconds(d) * 1000)) *
           d->step * ((double)RB_RATE / RB_ONE) / d->rate;
}

static double beat_time(const RbDeck *d, size_t index)
{
    return d->analysis.beat_count ? d->analysis.beats[index].time_ms :
           index * (60000.0 / d->manual_bpm);
}

static size_t grid_beat(const RbDeck *d, double ms)
{
    if (d->analysis.beat_count) return rb_deck_beat(d, ms);
    return d->manual_bpm ? (size_t)(ms * d->manual_bpm / 60000.0) : 0;
}

static size_t nearest_beat(const RbDeck *d, double ms)
{
    size_t index = grid_beat(d, ms);
    if ((!d->analysis.beat_count || index + 1 < d->analysis.beat_count) &&
        beat_time(d, index + 1) - ms < ms - beat_time(d, index)) ++index;
    return index;
}

void rb_deck_cue(RbDeck *d, unsigned slot, bool set)
{
    if (!d->file || slot >= sizeof(d->cue) / sizeof(*d->cue)) return;
    if (set) {
        double ms = rb_deck_seconds(d) * 1000;
        if (d->quantize && (d->analysis.beat_count || d->manual_bpm))
            ms = beat_time(d, nearest_beat(d, ms));
        if (ms <= UINT32_MAX && position_ms(d, ms) / RB_ONE < d->frames)
            d->cue[slot] = (RbCue){.time_ms = (uint32_t)llround(ms), .set = true};
    } else if (d->cue[slot].set) {
        d->position = position_ms(d, d->cue[slot].time_ms);
        d->looping = false;
        if (d->cue[slot].loop) {
            d->loop_start = d->position;
            d->loop_end = position_ms(d, d->cue[slot].loop_end_ms);
            d->looping = d->loop_start < d->loop_end;
        }
    }
}

bool rb_deck_loop(RbDeck *d)
{
    if (d->looping) {
        d->looping = false;
        return true;
    }
    if (!d->file || (!d->analysis.beat_count && !d->manual_bpm)) return false;
    size_t first = grid_beat(d, rb_deck_seconds(d) * 1000);
    if (d->analysis.beat_count) {
        if (d->analysis.beat_count < 5) return false;
        if (first > d->analysis.beat_count - 5) first = d->analysis.beat_count - 5;
    }
    const double start_ms = beat_time(d, first);
    const double stop_ms = beat_time(d, first + 4);
    if (stop_ms > (double)d->frames / d->rate * 1000) return false;
    d->loop_start = position_ms(d, start_ms);
    d->loop_end = position_ms(d, stop_ms);
    if (d->position < d->loop_start || d->position >= d->loop_end) d->position = d->loop_start;
    return d->looping = d->loop_end > d->loop_start;
}

static double beat_duration(const RbDeck *d, size_t index)
{
    if (d->analysis.beat_count && index + 1 < d->analysis.beat_count)
        return beat_time(d, index + 1) - beat_time(d, index);
    const double bpm = beat_bpm(d, index);
    return bpm > 0 ? 60000 / bpm : 0;
}

bool rb_deck_sync(RbDeck *d, const RbDeck *leader)
{
    if (!d->file || !leader->file || (!d->analysis.beat_count && !d->manual_bpm) ||
        (!leader->analysis.beat_count && !leader->manual_bpm)) return false;
    const double current = rb_deck_seconds(d) * 1000;
    const double reference = rb_deck_seconds(leader) * 1000;
    const size_t a = grid_beat(d, current), b = grid_beat(leader, reference);
    const double da = beat_duration(d, a), db = beat_duration(leader, b);
    if (da <= 0 || db <= 0) return false;
    const double speed = da / db * (double)leader->step * RB_RATE / RB_ONE / leader->rate;
    if (speed < 0.5 || speed > 2.0) return false;
    double phase = (reference - beat_time(leader, b)) / db;
    phase -= floor(phase);
    double target = beat_time(d, a) + phase * da;
    if (target - current > da / 2 && a > 0)
        target = beat_time(d, a - 1) + phase * beat_duration(d, a - 1);
    else if (current - target > da / 2 && (!d->analysis.beat_count || a + 1 < d->analysis.beat_count))
        target = beat_time(d, a + 1) + phase * beat_duration(d, a + 1);
    if (target < 0 || target >= (double)d->frames / d->rate * 1000) return false;
    d->position = position_ms(d, target);
    d->step = (unsigned)llround(speed * d->rate / RB_RATE * RB_ONE);
    if (d->looping && (d->position < d->loop_start || d->position >= d->loop_end))
        d->looping = false;
    return true;
}

static bool fill_cache(RbDeck *d, uint64_t frame)
{
    const uint64_t end = d->cache_start + d->cache_count;
    if (d->cache_count && frame >= end - 1 && frame <= end) {
        const unsigned last = (d->cache_count - 1) * d->channels;
        for (unsigned c = 0; c < d->channels; ++c) d->cache[c] = d->cache[last + c];
        const sf_count_t count = sf_readf_short(d->file, d->cache + d->channels, RB_CACHE_FRAMES - 1);
        d->cache_start = end - 1;
        d->cache_count = count >= 0 ? (unsigned)count + 1 : 0;
        return d->cache_count && frame < d->cache_start + d->cache_count;
    }
    const uint64_t back = d->cache_count && frame < d->cache_start ? RB_CACHE_FRAMES / 2 : 0;
    d->cache_start = frame > back ? frame - back : 0;
    d->cache_count = 0;
    if (sf_seek(d->file, (sf_count_t)d->cache_start, SEEK_SET) != (sf_count_t)d->cache_start) return false;
    sf_count_t count = sf_readf_short(d->file, d->cache, RB_CACHE_FRAMES);
    if (count <= 0) return false;
    d->cache_count = (unsigned)count;
    return frame < d->cache_start + d->cache_count;
}

static bool read_stereo(RbDeck *d, uint64_t position, uint64_t end, int sample[2])
{
    if (position >= end) return false;
    const uint64_t frame = position / RB_ONE;
    if (frame < d->cache_start || frame >= d->cache_start + d->cache_count ||
        (frame + 1 < d->frames && frame + 1 >= d->cache_start + d->cache_count)) {
        if (!fill_cache(d, frame)) return false;
    }
    unsigned index = (unsigned)(frame - d->cache_start) * d->channels;
    unsigned next = index;
    if (frame + 1 < d->cache_start + d->cache_count && end - position > RB_ONE) next += d->channels;
    int frac = (int)(position & (RB_ONE - 1)) >> 1;
    for (unsigned c = 0; c < 2; ++c) {
        unsigned channel = d->channels == 1 ? 0 : c;
        int a = d->cache[index + channel];
        int b = d->cache[next + channel];
        sample[c] = a + ((b - a) * frac >> 15);
    }
    return true;
}

static int16_t clip(int value)
{
    return value < INT16_MIN ? INT16_MIN : value > INT16_MAX ? INT16_MAX : (int16_t)value;
}

static unsigned seam_distance(const int16_t (*a)[2], const int16_t (*b)[2])
{
    unsigned error = 0;
    for (unsigned i = 0; i < RB_GRAIN_OVERLAP; i += 4) {
        int left = (a[i][0] - b[i][0]) / 256;
        int right = (a[i][1] - b[i][1]) / 256;
        error += (unsigned)(left * left + right * right);
    }
    return error;
}

static unsigned choose_seam(const RbStretch *stretch, const int16_t (*input)[2],
                            unsigned last, unsigned center)
{
    unsigned best = center, error = seam_distance(stretch->tail, input + center);
    for (unsigned offset = 0; offset <= last; offset += 8) {
        unsigned score = seam_distance(stretch->tail, input + offset);
        if (score < error) { best = offset; error = score; }
    }
    const unsigned upper = best + 7 < last ? best + 7 : last;
    for (unsigned offset = best > 7 ? best - 7 : 0; offset <= upper; ++offset) {
        unsigned score = seam_distance(stretch->tail, input + offset);
        if (score < error) { best = offset; error = score; }
    }
    return best;
}

static void stretch_grain(RbDeck *deck, uint64_t end, bool continuous)
{
    RbStretch *stretch = &deck->dsp->stretch;
    const uint64_t native = stretch->natural_step;
    const uint64_t lower_bound = deck->looping && deck->position >= deck->loop_start ? deck->loop_start : 0;
    const uint64_t back = (deck->position - lower_bound) / native;
    const unsigned history = !continuous ? 0 : back > RB_GRAIN_SEARCH ? RB_GRAIN_SEARCH : (unsigned)back;
    const unsigned last = continuous ? history + RB_GRAIN_SEARCH : 0;
    uint64_t position = deck->position - history * native;
    int16_t input[RB_GRAIN_HOP + RB_GRAIN_OVERLAP + 2 * RB_GRAIN_SEARCH][2];
    const unsigned needed = RB_GRAIN_HOP + RB_GRAIN_OVERLAP + last;
    for (unsigned i = 0; i < needed; ++i) {
        if (deck->looping && position >= end && end > deck->loop_start)
            position = deck->loop_start + (position - end) % (end - deck->loop_start);
        int sample[2] = {0};
        read_stereo(deck, position, end, sample);
        input[i][0] = (int16_t)sample[0];
        input[i][1] = (int16_t)sample[1];
        if (position < end) position += native;
    }
    const unsigned start = continuous ? choose_seam(stretch, input, last, history) : 0;
    memcpy(stretch->block, input + start, sizeof(stretch->block));
    if (continuous) {
        for (unsigned i = 0; i < RB_GRAIN_OVERLAP; ++i) {
            for (unsigned ch = 0; ch < 2; ++ch) {
                const int old_weight = (int)(RB_GRAIN_OVERLAP - i);
                int mix = stretch->tail[i][ch] * old_weight + stretch->block[i][ch] * (int)i;
                stretch->block[i][ch] = (int16_t)(mix / (int)RB_GRAIN_OVERLAP);
            }
        }
    }
    memcpy(stretch->tail, input + start + RB_GRAIN_HOP, sizeof(stretch->tail));
    stretch->index = 0;
    stretch->valid = true;
    stretch->speed = deck->step;
}

static void deck_sample(RbDeck *deck, bool key_lock, int sample[2])
{
    if (!deck->playing) return;
    const uint64_t end = deck->looping ? deck->loop_end : deck->frames * RB_ONE;
    if (deck->position >= end && deck->looping) deck->position = deck->loop_start;
    if (deck->position >= end) {
        deck->playing = false;
        return;
    }
    if (deck->jog_direction < 0) {
        const uint64_t limit = deck->looping ? deck->loop_start : 0;
        if (deck->position > limit && read_stereo(deck, deck->position, end, sample)) {
            deck->position = deck->position - limit > deck->step ? deck->position - deck->step : limit;
        }
        return;
    }
    if (key_lock) {
        RbStretch *stretch = &deck->dsp->stretch;
        const bool continuous = stretch->valid && stretch->expected == deck->position && stretch->speed == deck->step;
        if (!continuous || stretch->index == RB_GRAIN_HOP) stretch_grain(deck, end, continuous);
        sample[0] = stretch->block[stretch->index][0];
        sample[1] = stretch->block[stretch->index++][1];
        stretch->expected = deck->position + deck->step;
    } else if (!read_stereo(deck, deck->position, end, sample)) {
        deck->playing = false;
        return;
    }
    deck->position += deck->step;
}

static int control_value(int value)
{
    return value < -100 ? -100 : value > 100 ? 100 : value;
}

static int low_pass(int *state, int input, int coefficient)
{
    *state += (input * 256 - *state) * coefficient / 256;
    return *state / 256;
}

typedef struct {
    int eq[3], filter_coefficient, filter_mix;
    bool equalizing, high_pass;
} RbTone;

static RbTone tone_controls(const RbDeck *deck)
{
    RbTone tone = {0};
    for (unsigned band = 0; band < 3; ++band) {
        tone.eq[band] = control_value(deck->eq[band]) * 128 / 100;
        tone.equalizing |= tone.eq[band] != 0;
    }
    const int filter = control_value(deck->filter);
    const int amount = abs(filter);
    if (amount) {
        tone.high_pass = filter > 0;
        tone.filter_coefficient = tone.high_pass ? 1 + amount * amount / 90 :
                                                  3 + (100 - amount) * (100 - amount) / 85;
        tone.filter_mix = amount < 8 ? amount * 16 : 128;
    }
    return tone;
}

static void process_tone(RbDsp *dsp, const RbTone *tone, int sample[2])
{
    for (unsigned channel = 0; channel < 2; ++channel) {
        int value = sample[channel];
        if (tone->equalizing) {
            int low = low_pass(&dsp->low[channel], value, 9);
            int wide = low_pass(&dsp->wide[channel], value, 75);
            value = clip(value + (low * tone->eq[0] + (wide - low) * tone->eq[1] +
                                  (value - wide) * tone->eq[2]) / 128);
        }
        if (tone->filter_mix) {
            int low = low_pass(&dsp->filtered[channel], value, tone->filter_coefficient);
            int filtered = tone->high_pass ? value - low : low;
            value = clip(value + (filtered - value) * tone->filter_mix / 128);
        }
        sample[channel] = value;
    }
}

typedef struct {
    RbEffect effect;
    unsigned delay, phase;
    int wet;
} RbFx;

static RbFx effect_controls(RbDeck *deck)
{
    RbFx fx = {.effect = deck->effect};
    if (!deck->dsp) return (RbFx){0};
    const unsigned amount = deck->effect_mix < 100 ? deck->effect_mix : 100;
    fx.wet = (int)amount * 128 / 100;
    if (!fx.wet) fx.effect = RB_FX_NONE;
    if (fx.effect != deck->dsp->last_effect) {
        deck->dsp->delay_age = deck->dsp->write_index = 0;
        deck->dsp->last_effect = fx.effect;
    }
    if (fx.effect == RB_FX_ECHO || fx.effect == RB_FX_TRANS) {
        double bpm = rb_deck_bpm(deck);
        if (!(bpm > 0) || !isfinite(bpm)) bpm = 120;
        const unsigned subdivision = deck->effect_beat < RB_FX_BEAT_COUNT ? deck->effect_beat : RB_FX_BEAT_DEFAULT;
        const double delay = 7.5 * (1u << subdivision) * RB_RATE / bpm;
        fx.delay = delay < 128 ? 128 : delay >= RB_DELAY_FRAMES ? RB_DELAY_FRAMES - 1 : (unsigned)round(delay);
        if (fx.effect == RB_FX_TRANS) {
            const double ms = rb_deck_seconds(deck) * 1000;
            const size_t beat = grid_beat(deck, ms);
            const double start = deck->analysis.beat_count || deck->manual_bpm ? beat_time(deck, beat) : 0;
            const double position = ms > start && deck->step ? (ms - start) * deck->rate * RB_ONE /
                                       (1000.0 * deck->step) : 0;
            fx.phase = (unsigned)fmod(position, fx.delay);
        }
    }
    return fx;
}

static unsigned tap_index(unsigned cursor, unsigned delay)
{
    return cursor >= delay ? cursor - delay : cursor + RB_DELAY_FRAMES - delay;
}

static void process_effect(RbDsp *dsp, RbFx *fx, int sample[2])
{
    if (fx->effect == RB_FX_TRANS) {
        const unsigned half = fx->delay / 2;
        unsigned envelope = 128;
        if (fx->phase >= half)
            envelope = fx->phase < half + 32 ? 128 - (fx->phase - half) * 4 : 0;
        if (fx->phase < 32) envelope = fx->phase * 4;
        int gain = 128 - (128 - (int)envelope) * fx->wet / 128;
        sample[0] = sample[0] * gain / 128;
        sample[1] = sample[1] * gain / 128;
        if (++fx->phase >= fx->delay) fx->phase = 0;
        return;
    }
    const unsigned cursor = dsp->write_index;
    const unsigned distance_a = fx->effect == RB_FX_ECHO ? fx->delay : RB_ROOM_LEFT;
    const unsigned distance_b = fx->effect == RB_FX_ECHO ? fx->delay : RB_ROOM_RIGHT;
    const int a = dsp->delay_age >= distance_a ? dsp->delay[tap_index(cursor, distance_a)][0] : 0;
    const int b = dsp->delay_age >= distance_b ? dsp->delay[tap_index(cursor, distance_b)][1] : 0;
    if (fx->effect == RB_FX_ECHO) {
        dsp->delay[cursor][0] = clip(sample[0] + a / 2);
        dsp->delay[cursor][1] = clip(sample[1] + b / 2);
        sample[0] = clip(sample[0] + a * fx->wet / 128);
        sample[1] = clip(sample[1] + b * fx->wet / 128);
    } else {
        dsp->delay[cursor][0] = clip(sample[0] + (a + b) / 4);
        dsp->delay[cursor][1] = clip(sample[1] + (a + b) / 4);
        sample[0] = clip(sample[0] + (3 * a + b) * fx->wet / 512);
        sample[1] = clip(sample[1] + (a + 3 * b) * fx->wet / 512);
    }
    dsp->write_index = cursor + 1 == RB_DELAY_FRAMES ? 0 : cursor + 1;
    if (dsp->delay_age < RB_DELAY_FRAMES) ++dsp->delay_age;
}

void rb_mix(RbDeck deck[2], int16_t *master, int16_t *phones,
            unsigned count, unsigned fader, unsigned volume, unsigned peak[2])
{
    unsigned gains[2] = {(100 - fader) * volume * 32768 / 10000 * deck[0].channel_gain / 100,
                         fader * volume * 32768 / 10000 * deck[1].channel_gain / 100};
    const RbTone tone[2] = {tone_controls(&deck[0]), tone_controls(&deck[1])};
    RbFx fx[2] = {effect_controls(&deck[0]), effect_controls(&deck[1])};
    bool key_lock[2] = {false};
    for (unsigned i = 0; i < 2; ++i) {
        if (!deck[i].dsp) continue;
        RbStretch *stretch = &deck[i].dsp->stretch;
        key_lock[i] = deck[i].key_lock && !deck[i].jog_direction && deck[i].step != stretch->natural_step;
        if (!key_lock[i]) stretch->valid = false;
    }
    unsigned meter[2] = {0};
    for (unsigned frame = 0; frame < count; ++frame) {
        int a[2] = {0}, b[2] = {0};
        deck_sample(&deck[0], key_lock[0], a);
        deck_sample(&deck[1], key_lock[1], b);
        if (deck[0].trim != 100) {
            a[0] = clip(a[0] * (int)deck[0].trim / 100);
            a[1] = clip(a[1] * (int)deck[0].trim / 100);
        }
        if (deck[1].trim != 100) {
            b[0] = clip(b[0] * (int)deck[1].trim / 100);
            b[1] = clip(b[1] * (int)deck[1].trim / 100);
        }
        if (deck[0].dsp && (tone[0].equalizing || tone[0].filter_mix))
            process_tone(deck[0].dsp, &tone[0], a);
        if (deck[1].dsp && (tone[1].equalizing || tone[1].filter_mix))
            process_tone(deck[1].dsp, &tone[1], b);
        if (fx[0].effect != RB_FX_NONE) process_effect(deck[0].dsp, &fx[0], a);
        if (fx[1].effect != RB_FX_NONE) process_effect(deck[1].dsp, &fx[1], b);
        for (unsigned c = 0; c < 2; ++c) {
            unsigned left = (unsigned)abs(a[c]), right = (unsigned)abs(b[c]);
            if (left > meter[0]) meter[0] = left;
            if (right > meter[1]) meter[1] = right;
            const int mix = ((a[c] * (int)gains[0]) >> 15) + ((b[c] * (int)gains[1]) >> 15);
            master[2 * frame + c] = clip(mix);
            unsigned magnitude = mix < 0 ? (unsigned)-mix : (unsigned)mix;
            if (magnitude > peak[c]) peak[c] = magnitude > 32768 ? 32768 : magnitude;
            if (phones) phones[2 * frame + c] = clip((deck[0].monitor ? a[c] / 2 : 0) +
                                                   (deck[1].monitor ? b[c] / 2 : 0));
        }
    }
    for (unsigned index = 0; index < 2; ++index) {
        unsigned release = (deck[index].meter * 15) / 16;
        deck[index].meter = meter[index] > release ? meter[index] : release;
    }
}

static int configure_pcm(snd_pcm_t *pcm, unsigned channels)
{
    snd_pcm_hw_params_t *hw;
    snd_pcm_sw_params_t *sw;
    snd_pcm_hw_params_alloca(&hw);
    snd_pcm_sw_params_alloca(&sw);
    unsigned rate = RB_RATE, period_us = RB_PCM_PERIOD_US, buffer_us = RB_PCM_BUFFER_US;
    if (snd_pcm_hw_params_any(pcm, hw) < 0 ||
        snd_pcm_hw_params_set_access(pcm, hw, SND_PCM_ACCESS_RW_INTERLEAVED) < 0 ||
        snd_pcm_hw_params_set_format(pcm, hw, SND_PCM_FORMAT_S16_LE) < 0 ||
        snd_pcm_hw_params_set_channels(pcm, hw, channels) < 0 ||
        snd_pcm_hw_params_set_rate_near(pcm, hw, &rate, NULL) < 0 || rate != RB_RATE ||
        snd_pcm_hw_params_set_period_time_near(pcm, hw, &period_us, NULL) < 0 ||
        snd_pcm_hw_params_set_buffer_time_near(pcm, hw, &buffer_us, NULL) < 0 ||
        snd_pcm_hw_params(pcm, hw) < 0) return -1;

    snd_pcm_uframes_t period, buffer;
    if (snd_pcm_get_params(pcm, &buffer, &period) < 0 || !period || buffer <= period ||
        snd_pcm_sw_params_current(pcm, sw) < 0 ||
        snd_pcm_sw_params_set_start_threshold(pcm, sw, buffer - period) < 0 ||
        snd_pcm_sw_params_set_avail_min(pcm, sw, period) < 0 ||
        snd_pcm_sw_params(pcm, sw) < 0) return -1;
    return snd_pcm_prepare(pcm);
}

static snd_pcm_t *open_pcm(const char *device, unsigned channels)
{
    snd_pcm_t *pcm;
    if (snd_pcm_open(&pcm, device, SND_PCM_STREAM_PLAYBACK, 0) < 0) return NULL;
    if (!configure_pcm(pcm, channels)) return pcm;
    /* Some PCM plugins don't expose period selection. Keep the compatible path. */
    snd_pcm_hw_free(pcm);
    if (snd_pcm_set_params(pcm, SND_PCM_FORMAT_S16_LE, SND_PCM_ACCESS_RW_INTERLEAVED,
                           channels, RB_RATE, 1, RB_PCM_BUFFER_US) >= 0) return pcm;
    snd_pcm_close(pcm);
    return NULL;
}

bool rb_audio_open(RbAudio *audio, const char *master, const char *phones)
{
    audio->master = open_pcm(master, 2);
    if (!audio->master) return false;
    audio->channels = 2;
    audio->phones = phones && strcmp(master, phones) ? open_pcm(phones, 2) : NULL;
    if (phones && !audio->phones) {
        rb_audio_close(audio);
        return false;
    }
    return true;
}

bool rb_audio_open_four(RbAudio *audio, const char *device)
{
    audio->master = open_pcm(device, 4);
    audio->channels = audio->master ? 4 : 0;
    return audio->master != NULL;
}

bool rb_audio_has_phones(const RbAudio *audio)
{
    return audio->phones || audio->channels == 4;
}

static bool write_pcm(snd_pcm_t *pcm, const int16_t *samples, unsigned count, unsigned channels,
                      unsigned *underruns)
{
    while (count) {
        snd_pcm_sframes_t done = snd_pcm_writei(pcm, samples, count);
        if (done == 0) return false;
        if (done < 0) {
            if (done == -EINTR) continue;
            if (done == -EPIPE) ++*underruns;
            if (snd_pcm_recover(pcm, (int)done, 1) < 0) return false;
            continue;
        }
        samples += channels * done;
        count -= (unsigned)done;
    }
    return true;
}

bool rb_audio_write(RbAudio *audio, const int16_t *master, const int16_t *phones, unsigned count)
{
    if (audio->channels == 4) {
        int16_t interleaved[4 * RB_PERIOD];
        for (unsigned first = 0; first < count;) {
            unsigned block = count - first < RB_PERIOD ? count - first : RB_PERIOD;
            for (unsigned i = 0; i < block; ++i) {
                interleaved[4 * i] = master[2 * (first + i)];
                interleaved[4 * i + 1] = master[2 * (first + i) + 1];
                interleaved[4 * i + 2] = phones[2 * (first + i)];
                interleaved[4 * i + 3] = phones[2 * (first + i) + 1];
            }
            if (!write_pcm(audio->master, interleaved, block, 4, &audio->underruns)) return false;
            first += block;
        }
        return true;
    }
    return write_pcm(audio->master, master, count, 2, &audio->underruns) &&
           (!audio->phones || write_pcm(audio->phones, phones, count, 2, &audio->underruns));
}

void rb_audio_close(RbAudio *audio)
{
    if (audio->phones) snd_pcm_close(audio->phones);
    if (audio->master) snd_pcm_close(audio->master);
    audio->master = audio->phones = NULL;
    audio->channels = 0;
}

void rb_audio_idle(RbAudio *audio)
{
    if (audio->master) {
        snd_pcm_drop(audio->master);
        snd_pcm_prepare(audio->master);
    }
    if (audio->phones) {
        snd_pcm_drop(audio->phones);
        snd_pcm_prepare(audio->phones);
    }
}
