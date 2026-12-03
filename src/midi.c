#define _POSIX_C_SOURCE 200809L
#include "midi.h"

#include <alsa/asoundlib.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static struct {
    snd_rawmidi_t *input, *output;
    uint8_t bytes[64], status, number;
    size_t cursor, length;
    bool have_number;
    unsigned knob[RB_MIDI_FX_DEPTH + 1][2], fx_targets;
    bool knob_seen[RB_MIDI_FX_DEPTH + 1][2];
    uint8_t pending[192];
    size_t pending_count;
    RbMidiDeck previous[2];
    bool feedback_sent;
    bool meter_sent[2];
    uint8_t meter[2];
    int64_t keep_alive_at;
} midi;

int rb_flx4_card(void)
{
    int card = -1;
    while (snd_card_next(&card) >= 0 && card >= 0) {
        char *name = NULL;
        if (snd_card_get_name(card, &name) < 0) continue;
        bool matches = strstr(name, "FLX4") != NULL;
        free(name);
        if (matches) return card;
    }
    return -1;
}

static bool send(const uint8_t *bytes, size_t count)
{
    if (!midi.output || count > sizeof(midi.pending) - midi.pending_count) return false;
    memcpy(midi.pending + midi.pending_count, bytes, count);
    midi.pending_count += count;
    return true;
}

bool rb_midi_open(const char *device)
{
    if (device && !strcmp(device, "off")) return false;
    if (midi.input) return true;
    char address[32];
    if (!device || !*device || !strcmp(device, "auto")) {
        int card = rb_flx4_card();
        if (card < 0) return false;
        snprintf(address, sizeof(address), "hw:%d,0", card);
        device = address;
    }
    if (snd_rawmidi_open(&midi.input, &midi.output, device, SND_RAWMIDI_NONBLOCK) < 0)
        return snd_rawmidi_open(&midi.input, NULL, device, SND_RAWMIDI_NONBLOCK) >= 0;
    const uint8_t vinyl[] = {0x90, 0x17, 0x7f, 0x91, 0x17, 0x7f};
    send(vinyl, sizeof(vinyl));
    return true;
}

void rb_midi_close(void)
{
    if (midi.input) snd_rawmidi_close(midi.input);
    if (midi.output) snd_rawmidi_close(midi.output);
    memset(&midi, 0, sizeof(midi));
}

static uint8_t meter_value(uint16_t peak)
{
    /* Q15 peak cutoffs for -36, -24, -12, -6 and -1 dBFS. */
    static const uint16_t cutoffs[] = {519, 2068, 8231, 16423, 29205};
    static const uint8_t lamps[] = {0, 0x26, 0x41, 0x57, 0x65, 0x77};
    unsigned band = 0;
    while (band < sizeof(cutoffs) / sizeof(*cutoffs) && peak >= cutoffs[band]) ++band;
    return lamps[band];
}

void rb_midi_feedback(const RbMidiDeck decks[2], int64_t now)
{
    if (!midi.output) return;
    if (now >= midi.keep_alive_at) {
        const uint8_t query[] = {0xf0, 0, 0x40, 5, 0, 0, 4, 5, 0, 0x50, 2, 0xf7};
        if (send(query, sizeof(query))) midi.keep_alive_at = now + 200;
    }
    for (unsigned i = 0; i < 2; ++i) {
        const RbMidiDeck *deck = &decks[i], *old = &midi.previous[i];
        uint8_t meter = meter_value(deck->peak);
        if ((!midi.meter_sent[i] || meter != midi.meter[i]) &&
            send((uint8_t[]){(uint8_t)(0xb0 + i), 0x02, meter}, 3)) {
            midi.meter[i] = meter;
            midi.meter_sent[i] = true;
        }
        const uint8_t channel = (uint8_t)(0x90 + i);
        const uint8_t lamps[] = {channel, 0x0b, deck->playing ? 0x7f : 0,
                                 channel, 0x10, deck->looping ? 0x7f : 0,
                                 channel, 0x11, deck->looping ? 0x7f : 0,
                                 channel, 0x54, deck->monitor ? 0x7f : 0,
                                 channel, 0x58, deck->synced ? 0x7f : 0,
                                 channel, 0x5c, deck->master ? 0x7f : 0};
        if (!midi.feedback_sent || deck->playing != old->playing || deck->looping != old->looping ||
            deck->synced != old->synced || deck->master != old->master || deck->monitor != old->monitor)
            send(lamps, sizeof(lamps));
        if (deck->loaded && !old->loaded) send((uint8_t[]){0x9f, (uint8_t)i, 0x7f}, 3);
        uint8_t changed = midi.feedback_sent ? deck->cues ^ old->cues : 0xff;
        for (unsigned pad = 0; pad < 8; ++pad)
            if (changed & (1u << pad))
                send((uint8_t[]){(uint8_t)(0x97 + 2 * i), (uint8_t)pad,
                                 (deck->cues & (1u << pad)) ? 0x7f : 0}, 3);
        midi.previous[i] = *deck;
    }
    midi.feedback_sent = true;
    if (midi.pending_count) {
        ssize_t written = snd_rawmidi_write(midi.output, midi.pending, midi.pending_count);
        if (written > 0) {
            midi.pending_count -= (size_t)written;
            memmove(midi.pending, midi.pending + written, midi.pending_count);
        } else if (written < 0 && written != -EAGAIN && written != -EINTR) {
            rb_midi_close();
        }
    }
}

static bool emit(RbMidiEvent *event, RbMidiAction action, unsigned deck,
                 unsigned value, bool pressed)
{
    *event = (RbMidiEvent){action, deck, value, pressed, 1u << deck};
    return true;
}

static bool emit_fx(RbMidiEvent *event, RbMidiAction action, unsigned deck, unsigned value)
{
    unsigned targets = midi.fx_targets ? midi.fx_targets : 1u << deck;
    *event = (RbMidiEvent){action, (targets & 1u) ? 0u : 1u, value, true, targets};
    return true;
}

static bool deck_note(unsigned deck, unsigned number, bool down, RbMidiEvent *event)
{
    switch (number) {
    case 0x0c:
        return emit(event, RB_MIDI_CUE, deck, down, down);
    case 0x36: case 0x67:
        return emit(event, RB_MIDI_JOG_TOUCH, deck, down, down);
    case 0x1b:
        return down && emit(event, RB_MIDI_PAD_MODE, deck, RB_MIDI_MODE_HOT_CUE, true);
    case 0x20:
        return down && emit(event, RB_MIDI_PAD_MODE, deck, RB_MIDI_MODE_BEAT_JUMP, true);
    case 0x6d:
        return down && emit(event, RB_MIDI_PAD_MODE, deck, RB_MIDI_MODE_BEAT_LOOP, true);
    case 0x1e: case 0x6b:
        return down && emit(event, RB_MIDI_PAD_MODE, deck, RB_MIDI_MODE_PAD_FX, true);
    }

    if (!down) return false;
    static const struct { unsigned number; RbMidiAction action; } buttons[] = {
        {0x0b, RB_MIDI_PLAY}, {0x0e, RB_MIDI_PLAY}, {0x48, RB_MIDI_TRACK_START},
        {0x10, RB_MIDI_LOOP_IN}, {0x11, RB_MIDI_LOOP_OUT}, {0x4d, RB_MIDI_LOOP},
        {0x50, RB_MIDI_LOOP_ACTIVE}, {0x12, RB_MIDI_LOOP_HALF}, {0x13, RB_MIDI_LOOP_DOUBLE},
        {0x51, RB_MIDI_MEMORY_PREV}, {0x53, RB_MIDI_MEMORY_NEXT},
        {0x3d, RB_MIDI_MEMORY_SET}, {0x3e, RB_MIDI_MEMORY_DELETE},
        {0x54, RB_MIDI_MONITOR}, {0x58, RB_MIDI_SYNC},
        {0x5c, RB_MIDI_MASTER}, {0x60, RB_MIDI_PITCH_RANGE}
    };
    for (size_t i = 0; i < sizeof(buttons) / sizeof(*buttons); ++i) {
        if (buttons[i].number == number) return emit(event, buttons[i].action, deck, 1, true);
    }
    return false;
}

static bool fx_note(unsigned deck, unsigned number, bool down, RbMidiEvent *event)
{
    if ((deck == 0 && number == 0x10) || (deck == 1 && number == 0x11)) {
        if (down) midi.fx_targets |= 1u << deck;
        else midi.fx_targets &= ~(1u << deck);
        return false;
    }
    if (!down) return false;
    switch (number) {
    case 0x47: return emit_fx(event, RB_MIDI_FX_TOGGLE, deck, 1);
    case 0x43: return emit_fx(event, RB_MIDI_FX_RELEASE, deck, 1);
    case 0x4a: return emit_fx(event, RB_MIDI_FX_BEAT_DOWN, deck, 1);
    case 0x4b: return emit_fx(event, RB_MIDI_FX_BEAT_UP, deck, 1);
    case 0x63: return emit_fx(event, RB_MIDI_FX_SELECT_NEXT, deck, 1);
    case 0x64: return emit_fx(event, RB_MIDI_FX_SELECT_PREV, deck, 1);
    default: return false;
    }
}

static bool pad_note(unsigned channel, unsigned number, bool down, RbMidiEvent *event)
{
    unsigned pad = number & 0x0f;
    if (pad >= 8) return false;
    unsigned deck = channel / 2;
    bool shifted = channel & 1u;
    switch (number >> 4) {
    case 0:
        return down && emit(event, shifted ? RB_MIDI_CLEAR_HOT_CUE : RB_MIDI_HOT_CUE, deck, pad, true);
    case 1: case 5: {
        unsigned slot = pad + (shifted ? 8u : 0u) + ((number >> 4) == 5 ? 16u : 0u);
        return emit(event, RB_MIDI_PAD_FX, deck, slot, down);
    }
    case 2:
        if (!down) return false;
        if (!shifted) return emit(event, RB_MIDI_BEAT_JUMP, deck, pad, true);
        if (pad == 6) return emit(event, RB_MIDI_BEAT_PAGE_PREV, deck, 1, true);
        if (pad == 7) return emit(event, RB_MIDI_BEAT_PAGE_NEXT, deck, 1, true);
        return false;
    case 6:
        return down && !shifted && emit(event, RB_MIDI_BEAT_LOOP, deck, pad, true);
    default:
        return false;
    }
}

static bool note(unsigned channel, unsigned number, bool down, RbMidiEvent *event)
{
    if (channel < 2) return deck_note(channel, number, down, event);
    if (channel == 4 || channel == 5) return fx_note(channel - 4, number, down, event);
    if (channel == 6 && down) {
        if (number == 0x46 || number == 0x47)
            return emit(event, RB_MIDI_LOAD, number - 0x46, 1, true);
        if (number == 0x7a) return emit(event, RB_MIDI_BROWSE_TOGGLE, 0, 1, true);
    }
    if (channel >= 7 && channel <= 10) return pad_note(channel - 7, number, down, event);
    return false;
}

static bool knob(RbMidiEvent *event, RbMidiAction action, unsigned deck, bool fine, unsigned value)
{
    unsigned index = action == RB_MIDI_FX_DEPTH ? 0 : deck;
    unsigned *previous = &midi.knob[action][index];
    unsigned combined = fine ? (*previous & 0x3f80) | value : (*previous & 0x7f) | (value << 7);
    if (combined == *previous && midi.knob_seen[action][index]) return false;
    midi.knob_seen[action][index] = true;
    *previous = combined;
    if (action == RB_MIDI_FX_DEPTH) return emit_fx(event, action, deck, combined);
    return emit(event, action, deck, combined, true);
}

static bool control(unsigned channel, unsigned number, unsigned value, RbMidiEvent *event)
{
    if (channel < 2 && (number == 0x21 || number == 0x22 || number == 0x23 || number == 0x29)) {
        RbMidiAction action = number == 0x29 ? RB_MIDI_JOG_SEARCH :
                              number == 0x22 ? RB_MIDI_JOG_SCRATCH : RB_MIDI_JOG_BEND;
        return value != 64 && emit(event, action, channel, value, true);
    }
    if (channel == 6 && number == 0x40) {
        unsigned delta = value < 64 ? value + 64 : value - 64;
        return value && emit(event, RB_MIDI_BROWSE, 0, delta, true);
    }

    bool fine = number & 0x20;
    unsigned coarse = number & ~0x20u;
    if (channel < 2) {
        switch (coarse) {
        case 0x00: case 0x05: return knob(event, RB_MIDI_PITCH, channel, fine, value);
        case 0x04: return knob(event, RB_MIDI_TRIM, channel, fine, value);
        case 0x07: return knob(event, RB_MIDI_EQ_HIGH, channel, fine, value);
        case 0x0b: return knob(event, RB_MIDI_EQ_MID, channel, fine, value);
        case 0x0f: return knob(event, RB_MIDI_EQ_LOW, channel, fine, value);
        case 0x13: return knob(event, RB_MIDI_CHANNEL_FADER, channel, fine, value);
        default: return false;
        }
    }
    if (channel == 4 || channel == 5)
        return coarse == 0x02 && knob(event, RB_MIDI_FX_DEPTH, channel - 4, fine, value);
    if (channel == 6) {
        if (coarse == 0x0c) return knob(event, RB_MIDI_HEAD_MIX, 0, fine, value);
        if (coarse == 0x1f) return knob(event, RB_MIDI_CROSSFADER, 0, fine, value);
        if (coarse == 0x17 || coarse == 0x18)
            return knob(event, RB_MIDI_FILTER, coarse - 0x17, fine, value);
    }
    return false;
}

static bool receive(uint8_t byte, RbMidiEvent *event)
{
    if (byte >= 0xf8) return false; /* Realtime can appear between data bytes. */
    if (byte & 0x80) {
        midi.status = byte < 0xf0 ? byte : 0;
        midi.have_number = false;
        return false;
    }
    unsigned command = midi.status & 0xf0, channel = midi.status & 0x0f;
    if (!command || command == 0xc0 || command == 0xd0) return false;
    if (!midi.have_number) {
        midi.number = byte;
        midi.have_number = true;
        return false;
    }
    midi.have_number = false;
    if (command == 0x80 || command == 0x90)
        return note(channel, midi.number, command == 0x90 && byte, event);
    return command == 0xb0 && control(channel, midi.number, byte, event);
}

bool rb_midi_read(RbMidiEvent *event)
{
    if (!midi.input) return false;
    if (midi.cursor == midi.length) {
        ssize_t count = snd_rawmidi_read(midi.input, midi.bytes, sizeof(midi.bytes));
        if (count <= 0) {
            if (count < 0 && count != -EAGAIN && count != -EINTR) rb_midi_close();
            return false;
        }
        midi.cursor = 0;
        midi.length = (size_t)count;
    }
    while (midi.cursor < midi.length) {
        if (receive(midi.bytes[midi.cursor++], event)) return true;
    }
    return false;
}
