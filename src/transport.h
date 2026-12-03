#ifndef RB_TRANSPORT_H
#define RB_TRANSPORT_H

#include "audio.h"

#define RB_LOOP_SIZES 8

typedef struct {
    unsigned loop_size;
    bool loop_in_set, synced, jog_touch, jog_playing;
    int pad_mode, fx_pad;
    unsigned pitch_range, jump_page, normal_step;
    int64_t jog_until;
    int64_t cue_recall_at;
    uint64_t cue_position;
    bool cue_released;
    RbCue memory[8];
} RbTransport;

#define RB_TRANSPORT_DEFAULT { .loop_size = 5, .fx_pad = -1, .pitch_range = 8 }

double rb_loop_beats(unsigned size);
int rb_jump_beats(unsigned pad);
bool rb_has_grid(const RbDeck *deck);
void rb_transport_seek(RbDeck *deck, double fraction);
bool rb_transport_cue(RbDeck *deck, RbTransport *transport, bool pressed, int64_t now);
void rb_transport_expire_cue(RbDeck *deck, RbTransport *transport, int64_t now);
bool rb_transport_jump(RbDeck *deck, int beats);
bool rb_transport_loop(RbDeck *deck, const RbTransport *transport);
bool rb_transport_resize(RbDeck *deck, RbTransport *transport, unsigned size);
bool rb_transport_mark(RbDeck *deck, RbTransport *transport, bool end);
bool rb_transport_reloop(RbDeck *deck);
void rb_transport_speed(RbDeck *deck, double percent);
void rb_transport_follow(RbDeck *follower, const RbDeck *leader);
bool rb_transport_memory(RbDeck *deck, RbTransport *transport, int direction, bool remove);

#endif
