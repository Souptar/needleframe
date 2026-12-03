#ifndef RB_CUES_H
#define RB_CUES_H

#include <stdbool.h>
#include "transport.h"

bool rb_cues_read(const char *track, RbDeck *deck, RbTransport *transport);
bool rb_cues_write(const char *track, const RbCue hot[8], const RbCue memory[8]);

#endif
