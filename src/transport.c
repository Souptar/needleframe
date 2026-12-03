#include "transport.h"

#include <math.h>

static const double lengths[RB_LOOP_SIZES] = {.125, .25, .5, 1, 2, 4, 8, 16};

double rb_loop_beats(unsigned size)
{
    return lengths[size < RB_LOOP_SIZES ? size : RB_LOOP_SIZES - 1];
}

int rb_jump_beats(unsigned pad)
{
    static const int jumps[] = {-16, -8, -4, -1, 1, 4, 8, 16};
    return pad < sizeof(jumps) / sizeof(*jumps) ? jumps[pad] : 0;
}

bool rb_has_grid(const RbDeck *d)
{
    return d->file && (d->analysis.beat_count || d->manual_bpm > 0);
}

static double beat_length(const RbDeck *d, size_t i)
{
    if (!d->analysis.beat_count) return d->manual_bpm > 0 ? 60000 / d->manual_bpm : 0;
    const RbBeat *beat = d->analysis.beats;
    if (i + 1 < d->analysis.beat_count && beat[i + 1].time_ms > beat[i].time_ms)
        return beat[i + 1].time_ms - beat[i].time_ms;
    return beat[i].bpm100 ? 6000000.0 / beat[i].bpm100 : 500;
}

static double beat_axis(const RbDeck *d, double ms)
{
    if (!d->analysis.beat_count) return ms / beat_length(d, 0);
    size_t i = rb_deck_beat(d, ms);
    return (double)i + (ms - d->analysis.beats[i].time_ms) / beat_length(d, i);
}

static double axis_ms(const RbDeck *d, double axis)
{
    if (!d->analysis.beat_count) return axis * beat_length(d, 0);
    size_t i = axis < 0 ? 0 : axis >= d->analysis.beat_count ?
               d->analysis.beat_count - 1 : (size_t)axis;
    return d->analysis.beats[i].time_ms + (axis - i) * beat_length(d, i);
}

static double milliseconds(const RbDeck *d, uint64_t position)
{
    return (double)position / RB_ONE / d->rate * 1000;
}

static uint64_t frame_at(const RbDeck *d, double ms)
{
    double frame = ms * d->rate * RB_ONE / 1000;
    uint64_t end = d->frames * RB_ONE;
    if (!(frame > 0)) return 0;
    return frame < end ? (uint64_t)(frame + .5) : end;
}

static void move(RbDeck *d, uint64_t position)
{
    d->position = position;
    if (d->looping && (position < d->loop_start || position >= d->loop_end)) d->looping = false;
}

static uint64_t quantized(const RbDeck *d)
{
    if (!d->quantize || !rb_has_grid(d)) return d->position;
    double axis = beat_axis(d, milliseconds(d, d->position));
    return frame_at(d, axis_ms(d, round(axis)));
}

void rb_transport_seek(RbDeck *d, double fraction)
{
    if (d->file && d->frames && isfinite(fraction))
        move(d, (uint64_t)(fmin(1, fmax(0, fraction)) * (d->frames - 1)) * RB_ONE);
}

void rb_transport_expire_cue(RbDeck *d, RbTransport *t, int64_t now)
{
    if (!t->cue_recall_at || now < t->cue_recall_at) return;
    t->cue_recall_at = 0;
    if (!d->playing && d->position == t->cue_position) move(d, d->transport_cue);
}

bool rb_transport_cue(RbDeck *d, RbTransport *t, bool pressed, int64_t now)
{
    enum { DOUBLE_TAP_MS = 250 };
    if (!d->file) return false;
    rb_transport_expire_cue(d, t, now);
    if (!pressed) {
        t->cue_released = true;
        if (d->previewing) {
            move(d, d->transport_cue);
            d->playing = d->previewing = false;
        }
    } else if (d->playing) {
        t->cue_recall_at = 0;
        move(d, d->transport_cue);
        d->playing = d->looping = false;
    } else if (d->position == d->transport_cue) {
        t->cue_recall_at = 0;
        d->playing = d->previewing = d->position / RB_ONE < d->frames;
    } else if (t->cue_recall_at && d->position == t->cue_position) {
        if (!t->cue_released) return false;
        t->cue_recall_at = 0;
        d->transport_cue = quantized(d);
        move(d, d->transport_cue);
        return true;
    } else {
        /* Keep the paused playhead in place until the second tap has had time to arrive. */
        t->cue_position = d->position;
        t->cue_recall_at = now + DOUBLE_TAP_MS;
        t->cue_released = false;
    }
    return false;
}

bool rb_transport_jump(RbDeck *d, int beats)
{
    if (!rb_has_grid(d) || !beats) return false;
    double axis = beat_axis(d, milliseconds(d, d->position));
    uint64_t target = frame_at(d, axis_ms(d, axis + beats));
    if (target >= d->frames * RB_ONE) target = (d->frames - 1) * RB_ONE;
    move(d, target);
    return true;
}

static bool apply_loop(RbDeck *d, uint64_t first, uint64_t last)
{
    if (!d->file || first >= last || last - first < RB_ONE || last > d->frames * RB_ONE) return false;
    d->loop_start = first;
    d->loop_end = last;
    d->looping = true;
    if (d->position < first || d->position >= last) d->position = first;
    return true;
}

static bool beat_loop(RbDeck *d, double start, unsigned size)
{
    const double end = axis_ms(d, start + rb_loop_beats(size));
    if (!(end > 0) || end > milliseconds(d, d->frames * RB_ONE)) return false;
    return apply_loop(d, frame_at(d, axis_ms(d, start)), frame_at(d, end));
}

bool rb_transport_loop(RbDeck *d, const RbTransport *t)
{
    if (d->looping) {
        d->looping = false;
        return true;
    }
    if (!rb_has_grid(d)) return false;
    const double at = beat_axis(d, milliseconds(d, d->position));
    double start = d->quantize ? floor(at + 1e-8) : at;
    const double last = beat_axis(d, milliseconds(d, d->frames * RB_ONE)) - rb_loop_beats(t->loop_size);
    if (start > last) start = d->quantize ? floor(last + 1e-8) : last;
    return beat_loop(d, fmax(0, start), t->loop_size);
}

bool rb_transport_resize(RbDeck *d, RbTransport *t, unsigned size)
{
    if (size >= RB_LOOP_SIZES) return false;
    if (d->looping) {
        if (!rb_has_grid(d)) return false;
        const double start = beat_axis(d, milliseconds(d, d->loop_start));
        if (!beat_loop(d, start, size)) return false;
    }
    t->loop_size = size;
    return true;
}

bool rb_transport_mark(RbDeck *d, RbTransport *t, bool end)
{
    if (!d->file) return false;
    const uint64_t point = quantized(d);
    if (!end) {
        d->looping = false;
        d->loop_start = point;
        d->loop_end = 0;
        return t->loop_in_set = true;
    }
    if (!t->loop_in_set || !apply_loop(d, d->loop_start, point)) return false;
    t->loop_in_set = false;
    return true;
}

bool rb_transport_reloop(RbDeck *d)
{
    if (d->looping) {
        d->looping = false;
        return true;
    }
    return apply_loop(d, d->loop_start, d->loop_end);
}

void rb_transport_speed(RbDeck *d, double percent)
{
    if (d->rate && isfinite(percent))
        d->step = (unsigned)llround(fmin(2, fmax(.5, 1 + percent / 100)) * d->rate * RB_ONE / RB_RATE);
}

void rb_transport_follow(RbDeck *d, const RbDeck *leader)
{
    if (!rb_has_grid(d) || !rb_has_grid(leader)) return;
    const unsigned native = (unsigned)llround((double)d->rate * RB_ONE / RB_RATE);
    if (!d->step || !native) return;
    const double bpm = rb_deck_bpm(d) * native / d->step;
    const double reference = rb_deck_bpm(leader);
    if (bpm > 0 && reference > 0) rb_transport_speed(d, 100 * (reference / bpm - 1));
}

bool rb_transport_memory(RbDeck *d, RbTransport *t, int direction, bool remove)
{
    if (!d->file) return false;
    const double at = milliseconds(d, d->position);
    if (direction) {
        int found = -1;
        double distance = HUGE_VAL;
        for (int i = 0; i < 8; ++i) {
            double gap = ((double)t->memory[i].time_ms - at) * direction;
            if (t->memory[i].set && gap > 1 && gap < distance) {
                distance = gap;
                found = i;
            }
        }
        if (found < 0) return false;
        move(d, frame_at(d, t->memory[found].time_ms));
        return true;
    }
    const uint64_t point = quantized(d);
    double position = milliseconds(d, point);
    if (position < 0 || position > UINT32_MAX || point >= d->frames * RB_ONE) return false;
    const uint32_t ms = (uint32_t)llround(position);
    int slot = -1;
    for (int i = 0; i < 8; ++i) {
        if (t->memory[i].set && t->memory[i].time_ms == ms) {
            if (remove) t->memory[i].set = false;
            return true;
        }
        if (!t->memory[i].set && slot < 0) slot = i;
    }
    if (remove || slot < 0) return false;
    t->memory[slot] = (RbCue){.time_ms = ms, .set = true};
    return true;
}
