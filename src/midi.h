#ifndef RB_MIDI_H
#define RB_MIDI_H

#include <stdbool.h>
#include <stdint.h>

typedef enum {
    RB_MIDI_PLAY,
    RB_MIDI_CUE,
    RB_MIDI_SYNC,
    RB_MIDI_LOOP,
    RB_MIDI_HOT_CUE,
    RB_MIDI_CROSSFADER,
    RB_MIDI_PITCH,
    RB_MIDI_MONITOR,
    RB_MIDI_LOAD,
    RB_MIDI_BROWSE,
    RB_MIDI_CHANNEL_FADER,
    RB_MIDI_CLEAR_HOT_CUE,
    RB_MIDI_EQ_HIGH,
    RB_MIDI_EQ_MID,
    RB_MIDI_EQ_LOW,
    RB_MIDI_FILTER,
    RB_MIDI_TRIM,
    RB_MIDI_LOOP_IN,
    RB_MIDI_LOOP_OUT,
    RB_MIDI_LOOP_HALF,
    RB_MIDI_LOOP_DOUBLE,
    RB_MIDI_LOOP_ACTIVE,
    RB_MIDI_MASTER,
    RB_MIDI_PITCH_RANGE,
    RB_MIDI_TRACK_START,
    RB_MIDI_JOG_TOUCH,
    RB_MIDI_JOG_SCRATCH,
    RB_MIDI_JOG_BEND,
    RB_MIDI_JOG_SEARCH,
    RB_MIDI_MEMORY_PREV,
    RB_MIDI_MEMORY_NEXT,
    RB_MIDI_MEMORY_SET,
    RB_MIDI_MEMORY_DELETE,
    RB_MIDI_BROWSE_TOGGLE,
    RB_MIDI_PAD_MODE,
    RB_MIDI_BEAT_JUMP,
    RB_MIDI_BEAT_LOOP,
    RB_MIDI_BEAT_PAGE_PREV,
    RB_MIDI_BEAT_PAGE_NEXT,
    RB_MIDI_PAD_FX,
    RB_MIDI_FX_TOGGLE,
    RB_MIDI_FX_RELEASE,
    RB_MIDI_FX_BEAT_DOWN,
    RB_MIDI_FX_BEAT_UP,
    RB_MIDI_FX_SELECT_NEXT,
    RB_MIDI_FX_SELECT_PREV,
    RB_MIDI_HEAD_MIX,
    RB_MIDI_FX_DEPTH
} RbMidiAction;

typedef enum {
    RB_MIDI_MODE_HOT_CUE,
    RB_MIDI_MODE_BEAT_JUMP,
    RB_MIDI_MODE_BEAT_LOOP,
    RB_MIDI_MODE_PAD_FX
} RbMidiMode;

typedef struct {
    RbMidiAction action;
    unsigned deck;  /* 0 or 1. Mixer-wide events use 0. */
    unsigned value; /* Knobs and sliders: 0–16383. Browse and jog: 64 + signed steps.
                       Hot cue, beat jump and beat loop pads: 0–7. Pad FX: 0–31.
                       Cue and jog touch: 1 on press, 0 on release. */
    bool pressed;   /* Pad FX sends both press and release for the same slot. */
    unsigned targets; /* Bit 0 and bit 1 identify the FX channels. */
} RbMidiEvent;

typedef struct {
    bool playing, loaded, looping, synced, master, monitor;
    uint8_t cues;
    uint16_t peak;
} RbMidiDeck;

int rb_flx4_card(void);
bool rb_midi_open(const char *device);
bool rb_midi_read(RbMidiEvent *event);
void rb_midi_feedback(const RbMidiDeck decks[2], int64_t now);
void rb_midi_close(void);

#endif
