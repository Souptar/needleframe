#ifndef PI_DJ_PERFORMANCE_H
#define PI_DJ_PERFORMANCE_H

#include <stdbool.h>
#include <stdint.h>

#define DJ_DETAIL_BARS 144
#define DJ_BEAT_MARKS 48
#define DJ_HOT_CUES 4

typedef struct {
    uint32_t position, frames, rate;
    float tempo, speed, first_beat;
    const int16_t *pcm;
    bool cue_set[DJ_HOT_CUES], looping;
    uint32_t cue[DJ_HOT_CUES], loop_start, loop_end;
} DjTimeline;

typedef struct {
    int column;
    bool bar;
} DjBeatMark;

typedef struct {
    uint8_t peak[DJ_DETAIL_BARS];
    DjBeatMark beats[DJ_BEAT_MARKS];
    int beat_count, cue[DJ_HOT_CUES], loop_left, loop_right;
} DjPerformance;

/* The center is the current playhead. The window spans eight playback seconds. */
void dj_performance_window(DjPerformance *out, const DjTimeline *track);
/* A complete four-beat loop must fit within the source track. */
bool dj_four_beat_loop_fits(uint32_t frames, uint32_t rate, float tempo);
bool dj_four_beat_range(const DjTimeline *track, uint32_t *start, uint32_t *end);
/* Match one deck to a reference once, in source-frame beat coordinates. */
bool dj_match_deck(const DjTimeline *deck, const DjTimeline *reference,
                   uint32_t *position, float *speed);

#endif
