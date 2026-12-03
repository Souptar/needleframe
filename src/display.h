#ifndef RB_DISPLAY_H
#define RB_DISPLAY_H

#include "surface.h"

bool rb_display_open(void);
void rb_display_draw(const RbView *view);
void rb_display_close(void);

#endif
