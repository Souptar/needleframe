#define _POSIX_C_SOURCE 200809L
#include "display.h"

#include <errno.h>
#include <fcntl.h>
#include <linux/fb.h>
#include <linux/kd.h>
#include <linux/vt.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

static struct {
    struct fb_fix_screeninfo fixed;
    struct fb_var_screeninfo mode;
    uint8_t *video;
    uint16_t *frame, *previous, *scanline, *source_x;
    unsigned vt, width, height, left, top;
    int tty, fd;
    bool graphics, redraw;
} screen = {.tty = -1, .fd = -1};

static bool foreground(unsigned vt, int fd)
{
    struct vt_stat state;
    return ioctl(fd, VT_GETSTATE, &state) == 0 && state.v_active == vt;
}

static bool supported_mode(const struct fb_fix_screeninfo *fixed,
                           const struct fb_var_screeninfo *mode)
{
    if (fixed->type != FB_TYPE_PACKED_PIXELS || fixed->visual != FB_VISUAL_TRUECOLOR ||
        mode->xres < 640 || mode->yres < 400 || mode->xres > 3840 || mode->yres > 2160 ||
        mode->bits_per_pixel != 16 || mode->nonstd || mode->grayscale ||
        mode->red.offset != 11 || mode->red.length != 5 || mode->red.msb_right ||
        mode->green.offset != 5 || mode->green.length != 6 || mode->green.msb_right ||
        mode->blue.offset != 0 || mode->blue.length != 5 || mode->blue.msb_right)
        return false;

    return 2 * ((uint64_t)mode->xoffset + mode->xres) <= fixed->line_length &&
           (uint64_t)mode->yoffset + mode->yres <= fixed->smem_len / fixed->line_length;
}

bool rb_display_open(void)
{
    if (screen.graphics) return true;
    const char *path = ttyname(STDIN_FILENO);
    char trailing;
    unsigned vt;
    int mode;
    if (!path || sscanf(path, "/dev/tty%u%c", &vt, &trailing) != 1 ||
        !vt || !foreground(vt, STDIN_FILENO) ||
        ioctl(STDIN_FILENO, KDGETMODE, &mode) || mode != KD_TEXT) {
        errno = ENOTTY;
        return false;
    }

    screen.tty = fcntl(STDIN_FILENO, F_DUPFD_CLOEXEC, 3);
    if (screen.tty < 0) return false;
    screen.vt = vt;
    screen.fd = open("/dev/fb0", O_RDWR | O_CLOEXEC);
    if (screen.fd < 0 ||
        ioctl(screen.fd, FBIOGET_FSCREENINFO, &screen.fixed) ||
        ioctl(screen.fd, FBIOGET_VSCREENINFO, &screen.mode))
        goto failed;
    if (!supported_mode(&screen.fixed, &screen.mode)) {
        errno = ENOTSUP;
        goto failed;
    }

    screen.width = screen.mode.xres;
    screen.height = screen.width * RB_HEIGHT / RB_WIDTH;
    if (screen.height > screen.mode.yres) {
        screen.height = screen.mode.yres;
        screen.width = screen.height * RB_WIDTH / RB_HEIGHT;
    }
    screen.left = (screen.mode.xres - screen.width) / 2;
    screen.top = (screen.mode.yres - screen.height) / 2;
    void *video = mmap(NULL, screen.fixed.smem_len, PROT_READ | PROT_WRITE,
                       MAP_SHARED, screen.fd, 0);
    if (video == MAP_FAILED) goto failed;
    screen.video = video;

    screen.frame = malloc(RB_WIDTH * RB_HEIGHT * sizeof(*screen.frame));
    screen.previous = malloc(RB_WIDTH * RB_HEIGHT * sizeof(*screen.previous));
    screen.scanline = malloc(screen.width * sizeof(*screen.scanline));
    screen.source_x = malloc(screen.width * sizeof(*screen.source_x));
    if (!screen.frame || !screen.previous || !screen.scanline || !screen.source_x) goto failed;
    for (unsigned x = 0; x < screen.width; ++x)
        screen.source_x[x] = x * RB_WIDTH / screen.width;

    if (ioctl(screen.tty, KDSETMODE, KD_GRAPHICS)) goto failed;
    screen.graphics = true;
    screen.redraw = true;
    return true;

failed:
    rb_display_close();
    return false;
}

static uint8_t *video_line(unsigned y)
{
    return screen.video + (size_t)(screen.mode.yoffset + y) * screen.fixed.line_length +
           2 * screen.mode.xoffset;
}

void rb_display_draw(const RbView *view)
{
    if (!screen.graphics) return;
    if (!foreground(screen.vt, screen.tty)) {
        screen.redraw = true;
        return;
    }

    rb_surface_draw(screen.frame, view);
    if (screen.redraw && (screen.width != screen.mode.xres || screen.height != screen.mode.yres)) {
        for (unsigned y = 0; y < screen.mode.yres; ++y)
            memset(video_line(y), 0, screen.mode.xres * sizeof(uint16_t));
    }

    const size_t row_bytes = RB_WIDTH * sizeof(uint16_t);
    for (unsigned y = 0; y < RB_HEIGHT; ++y) {
        const uint16_t *row = screen.frame + y * RB_WIDTH;
        const uint16_t *previous = screen.previous + y * RB_WIDTH;
        if (!screen.redraw && !memcmp(row, previous, row_bytes)) continue;

        const uint16_t *output = row;
        if (screen.width == 2 * RB_WIDTH) {
            uint32_t *doubled = (uint32_t *)screen.scanline;
            for (unsigned x = 0; x < RB_WIDTH; ++x)
                doubled[x] = row[x] | ((uint32_t)row[x] << 16);
            output = screen.scanline;
        } else if (screen.width != RB_WIDTH) {
            for (unsigned x = 0; x < screen.width; ++x)
                screen.scanline[x] = row[screen.source_x[x]];
            output = screen.scanline;
        }

        const unsigned start = (y * screen.height + RB_HEIGHT - 1) / RB_HEIGHT;
        const unsigned stop = ((y + 1) * screen.height + RB_HEIGHT - 1) / RB_HEIGHT;
        for (unsigned out_y = start; out_y < stop; ++out_y)
            memcpy(video_line(screen.top + out_y) + 2 * screen.left,
                   output, screen.width * sizeof(uint16_t));
    }

    uint16_t *scratch = screen.previous;
    screen.previous = screen.frame;
    screen.frame = scratch;
    screen.redraw = false;
}

void rb_display_close(void)
{
    const int saved_errno = errno;
    if (screen.graphics) ioctl(screen.tty, KDSETMODE, KD_TEXT);
    if (screen.video) munmap(screen.video, screen.fixed.smem_len);
    if (screen.fd >= 0) close(screen.fd);
    if (screen.tty >= 0) close(screen.tty);
    free(screen.frame);
    free(screen.previous);
    free(screen.scanline);
    free(screen.source_x);
    memset(&screen, 0, sizeof(screen));
    screen.tty = screen.fd = -1;
    errno = saved_errno;
}
