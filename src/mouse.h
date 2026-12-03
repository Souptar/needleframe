#ifndef PI_DJ_MOUSE_H
#define PI_DJ_MOUSE_H

/* One relative pointer sample. Read returns 1 for a sample, 0 when drained,
 * and -1 when the input device is gone. Button is -1 when unchanged. */
typedef struct { int dx, dy, scroll, button; } DjMouseEvent;
int dj_mouse_open(void);
int dj_mouse_read(int fd, DjMouseEvent *event);

#endif
