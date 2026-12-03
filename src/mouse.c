#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <linux/input.h>
#include <stdio.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include "mouse.h"

static int bit_set(const unsigned long *bits, unsigned bit)
{
    const unsigned size = 8 * sizeof(*bits);
    return (bits[bit / size] & (1ul << (bit % size))) != 0;
}

int dj_mouse_open(void)
{
    for (int index = 0; index < 32; ++index) {
        char path[40];
        snprintf(path, sizeof(path), "/dev/input/event%d", index);
        int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        if (fd < 0) continue;
        unsigned long rel[REL_MAX / (8 * sizeof(unsigned long)) + 1] = {0};
        unsigned long keys[KEY_MAX / (8 * sizeof(unsigned long)) + 1] = {0};
        if (ioctl(fd, EVIOCGBIT(EV_REL, sizeof(rel)), rel) > 0 &&
            ioctl(fd, EVIOCGBIT(EV_KEY, sizeof(keys)), keys) > 0 &&
            bit_set(rel, REL_X) && bit_set(rel, REL_Y) && bit_set(keys, BTN_LEFT)) return fd;
        close(fd);
    }
    return -1;
}

int dj_mouse_read(int fd, DjMouseEvent *out)
{
    struct input_event event;
    ssize_t count = read(fd, &event, sizeof(event));
    if (count < 0 && (errno == EAGAIN || errno == EINTR)) return 0;
    if (count != sizeof(event)) return -1;
    *out = (DjMouseEvent){.button = -1};
    if (event.type == EV_REL) {
        if (event.code == REL_X) out->dx = event.value;
        if (event.code == REL_Y) out->dy = event.value;
        if (event.code == REL_WHEEL) out->scroll = event.value;
    } else if (event.type == EV_KEY && event.code == BTN_LEFT) {
        out->button = event.value != 0;
    }
    return 1;
}
