#ifndef RB_SURFACE_H
#define RB_SURFACE_H

#include <stdbool.h>
#include <stdint.h>
#include "performance.h"

#define RB_WIDTH 840
#define RB_HEIGHT 525
#define RB_LIBRARY_ROWS 20
#define RB_OVERVIEW_BARS 128
#define RB_PAD_COUNT 8

typedef enum {
    RB_PAD_CUE, RB_PAD_JUMP, RB_PAD_LOOP, RB_PAD_FX, RB_PAD_MODES
} RbPadMode;

typedef enum {
    RB_SORT_TITLE, RB_SORT_BPM, RB_SORT_DURATION
} RbSort;

typedef enum {
    RB_UI_NONE, RB_UI_CONSOLE, RB_UI_BROWSE, RB_UI_SEARCH, RB_UI_CLEAR_SEARCH, RB_UI_SORT,
    RB_UI_SELECT, RB_UI_PLAY, RB_UI_LOAD, RB_UI_CUE, RB_UI_SYNC, RB_UI_MASTER,
    RB_UI_QUANTIZE, RB_UI_KEY_LOCK, RB_UI_LOOP, RB_UI_LOOP_LENGTH, RB_UI_MODE,
    RB_UI_LOOP_IN, RB_UI_LOOP_OUT, RB_UI_RELOOP,
    RB_UI_PAD, RB_UI_SEEK, RB_UI_EQ, RB_UI_FILTER, RB_UI_CHANNEL, RB_UI_PITCH,
    RB_UI_CROSSFADE, RB_UI_PHONES, RB_UI_VOLUME
} RbUiAction;

typedef struct {
    RbUiAction action;
    int deck, index, value;
    bool continuous;
} RbUiHit;

typedef struct {
    char title[256], artist[128];
    bool loaded, playing, looping, loop_available, monitor, quantize, key_lock, synced;
    bool cue_set[RB_PAD_COUNT];
    int cue_marker[RB_PAD_COUNT];
    int fx_pad;
    RbPadMode mode;
    unsigned elapsed, duration;
    float bpm, pitch, progress, loop_beats, level;
    int eq[3], filter, channel, pitch_position;
    DjPerformance detail;
    uint8_t overview[RB_OVERVIEW_BARS];
} RbDeckView;

typedef struct {
    char name[256], artist[128];
    float bpm;
    unsigned duration;
    int index;
} RbLibraryRow;

typedef struct {
    RbDeckView decks[2];
    RbLibraryRow rows[RB_LIBRARY_ROWS];
    int row_count, selected, focused_deck, first_row, total_rows, master_deck;
    float crossfade, level[2];
    int master_volume;
    bool midi, audio, controller_audio, pointer, selected_track, headphones, browse, searching, sort_reverse;
    int pointer_x, pointer_y;
    RbSort sort;
    char folder[128], message[256], query[96];
} RbView;

int rb_surface_rows(bool browse);
/* Sliders report 0..100, except overview seek which reports 0..1000.
   EQ index is 0 low / 1 mid / 2 high; mode and pad use index.
   Loop length value is -1 or +1. Sort index is RbSort. */
RbUiHit rb_surface_hit(const RbView *view, int x, int y);
RbUiHit rb_surface_drag(RbUiHit hit, int x, int y);
void rb_surface_draw(uint16_t *pixels, const RbView *view);

#endif
