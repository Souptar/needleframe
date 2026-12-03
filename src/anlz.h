#ifndef RB_PI_ANLZ_H
#define RB_PI_ANLZ_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct {
    uint32_t time_ms;
    uint16_t bpm100, number;
} RbBeat;

typedef struct {
    uint32_t time_ms, loop_end_ms;
    bool set, loop;
} RbCue;

typedef struct {
    RbBeat *beats;
    size_t beat_count;
    RbCue cues[8];
    uint8_t *wave;
    size_t wave_count;
    bool detail;
} RbAnalysis;

/* Takes a DAT or EXT file and merges its adjacent companion when present.
   out must be zero-initialized or previously loaded. Returns -1 on error.
   Wave heights are 0–31, sampled at 150 Hz for detail and evenly over
   the full track for previews. */
int rb_analysis_load(RbAnalysis *out, const char *path);
void rb_analysis_free(RbAnalysis *analysis);
/* Decodes only the embedded audio path into the caller's UTF-8 buffer. */
int rb_analysis_source(const char *path, char *out, size_t capacity);
float rb_analysis_first_bpm(const char *path);

#endif
