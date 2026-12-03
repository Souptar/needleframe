#include "surface.h"

#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#define RGB(r,g,b) ((uint16_t)(((r) & 248) << 8 | ((g) & 252) << 3 | (b) >> 3))

typedef struct {
    unsigned offset;
    int x, y, width, height, advance;
} Glyph;

typedef struct { const Glyph *glyph; const uint8_t *pixels; } Face;
#include "font-atlas.h"

enum { SMALL, LABEL, BODY, BUTTON, TITLE, TIME };
static const uint16_t base = RGB(13, 17, 20), header = RGB(24, 30, 33);
static const uint16_t panel = RGB(28, 35, 39), recessed = RGB(16, 22, 24);
static const uint16_t stroke = RGB(65, 81, 87), soft_stroke = RGB(43, 55, 59);
static const uint16_t ink = RGB(238, 245, 242), muted = RGB(175, 193, 191);
static const uint16_t dimmed = RGB(134, 153, 152), focus = RGB(35, 64, 65);
static const uint16_t deck_color[2] = {RGB(106, 224, 201), RGB(251, 183, 105)};
static const uint16_t meter_color = RGB(156, 222, 129);
static uint16_t *canvas;

typedef struct { int x, y, w, h; } Rect;

static void fill(Rect rect, uint16_t color)
{
    const int x0 = rect.x < 0 ? 0 : rect.x;
    const int y0 = rect.y < 0 ? 0 : rect.y;
    const int x1 = rect.x + rect.w > RB_WIDTH ? RB_WIDTH : rect.x + rect.w;
    const int y1 = rect.y + rect.h > RB_HEIGHT ? RB_HEIGHT : rect.y + rect.h;
    for (int y = y0; y < y1; ++y) {
        uint16_t *row = canvas + y * RB_WIDTH;
        for (int x = x0; x < x1; ++x) row[x] = color;
    }
}

static void outline(Rect r, uint16_t c)
{
    fill((Rect){r.x, r.y, r.w, 1}, c);
    fill((Rect){r.x, r.y + r.h - 1, r.w, 1}, c);
    fill((Rect){r.x, r.y, 1, r.h}, c);
    fill((Rect){r.x + r.w - 1, r.y, 1, r.h}, c);
}

static uint16_t blend(uint16_t a, uint16_t b, unsigned alpha)
{
    if (alpha >= 248) return b;
    unsigned back = 255 - alpha;
    unsigned red = ((a >> 11) * back + (b >> 11) * alpha + 127) / 255;
    unsigned green = (((a >> 5) & 63) * back + ((b >> 5) & 63) * alpha + 127) / 255;
    unsigned blue = ((a & 31) * back + (b & 31) * alpha + 127) / 255;
    return (uint16_t)(red << 11 | green << 5 | blue);
}

static unsigned glyph_index(unsigned point)
{
    if (point >= 32 && point <= 126) return point - 32;
    if (point >= 160 && point <= 255) return 95 + point - 160;
    for (unsigned i = 191; i < sizeof(font_codes) / sizeof(*font_codes); ++i)
        if (font_codes[i] == point) return i;
    return '?' - 32;
}

static void draw_glyph(const Face *face, const Glyph *g, int x, int baseline, uint16_t color)
{
    for (int row = 0; row < g->height; ++row) {
        int y = baseline + g->y + row;
        if (y < 0 || y >= RB_HEIGHT) continue;
        for (int col = 0; col < g->width; ++col) {
            int px = x + g->x + col;
            unsigned opacity = face->pixels[g->offset + row * g->width + col];
            if (opacity && px >= 0 && px < RB_WIDTH) {
                uint16_t *out = canvas + y * RB_WIDTH + px;
                *out = blend(*out, color, opacity);
            }
        }
    }
}

static const Glyph *next_glyph(const Face *face, const char **text, mbstate_t *state)
{
    wchar_t point;
    size_t used = mbrtowc(&point, *text, MB_CUR_MAX, state);
    if (used == (size_t)-1 || used == (size_t)-2 || used == 0) {
        memset(state, 0, sizeof(*state));
        point = '?';
        used = 1;
    }
    *text += used;
    return &face->glyph[glyph_index((unsigned)point)];
}

static void text(int x, int baseline, int width, int style, uint16_t color, const char *s)
{
    const Face *face = &fonts[style];
    const int end = x + width;
    const Glyph *ellipsis = &face->glyph[glyph_index(8230)];
    bool known_fit = false;
    mbstate_t state = {0};
    while (*s) {
        const Glyph *g = next_glyph(face, &s, &state);
        if (!known_fit && x + g->advance + (*s ? ellipsis->advance : 0) > end) {
            int measured = x + g->advance;
            const char *rest = s;
            mbstate_t tail_state = state;
            while (*rest && measured <= end) measured += next_glyph(face, &rest, &tail_state)->advance;
            if (measured > end) {
                if (x + ellipsis->advance <= end) draw_glyph(face, ellipsis, x, baseline, color);
                return;
            }
            known_fit = true;
        }
        draw_glyph(face, g, x, baseline, color);
        x += g->advance;
    }
}

enum {
    X_MARGIN = 12, OUTER_WIDTH = 816, DECK_WIDTH = 322, SECOND_DECK = 506,
    DECK_TOP = 131, DECK_BOTTOM = 345, LIBRARY_BOTTOM = 502,
    TITLE_COLUMN = 149, ARTIST_COLUMN = 480, BPM_COLUMN = 649, TIME_COLUMN = 732,
    MIX_LEFT = 343, MIX_WIDTH = 154
};

static const Rect performance_tab = {12, 6, 116, 24};
static const Rect browse_tab = {132, 6, 86, 24};
static const Rect console_tab = {740, 6, 88, 24};
static const Rect manual_loop[] = {{291, 6, 32, 24}, {327, 6, 39, 24}, {370, 6, 62, 24}};
static const char *const manual_loop_label[] = {"In", "Out", "Reloop"};
static const RbUiAction manual_loop_action[] = {RB_UI_LOOP_IN, RB_UI_LOOP_OUT, RB_UI_RELOOP};
static const Rect crossfade_track = {369, 305, 101, 15};
static const Rect volume_track = {401, 321, 87, 12};
static const char *const deck_name[2] = {"A", "B"};
static const char *const mode_labels[RB_PAD_MODES] = {"Hot Cue", "Jump", "Loop", "FX"};
static const char *const pad_labels[RB_PAD_MODES][RB_PAD_COUNT] = {
    {"A", "B", "C", "D", "E", "F", "G", "H"},
    {"-16", "-8", "-4", "-1", "+1", "+4", "+8", "+16"},
    {"1/8", "1/4", "1/2", "1", "2", "4", "8", "16"},
    {"Echo", "Dub", "Echo+", "Verb", "Gate", "Gate+", "Chop", "Wash"}
};

typedef struct { Rect box; RbUiAction action; const char *label; int value; } DeckButton;
static const DeckButton deck_buttons[] = {
    {{10, 250, 47, 23}, RB_UI_PLAY, "Play", 0},
    {{61, 250, 38, 23}, RB_UI_CUE, "Cue", 0},
    {{103, 250, 42, 23}, RB_UI_SYNC, "Sync", 0},
    {{149, 250, 48, 23}, RB_UI_MASTER, "Master", 0},
    {{201, 250, 23, 23}, RB_UI_QUANTIZE, "Q", 0},
    {{228, 250, 38, 23}, RB_UI_KEY_LOCK, "Key", 0},
    {{270, 250, 42, 23}, RB_UI_LOAD, "Load", 0},
    {{10, 278, 22, 20}, RB_UI_LOOP_LENGTH, "-", -1},
    {{36, 278, 61, 20}, RB_UI_LOOP, NULL, 0},
    {{101, 278, 22, 20}, RB_UI_LOOP_LENGTH, "+", 1}
};

static int bounded(int number, int lower, int upper)
{
    return number < lower ? lower : number > upper ? upper : number;
}

static bool inside(Rect rect, int x, int y)
{
    return x >= rect.x && x < rect.x + rect.w && y >= rect.y && y < rect.y + rect.h;
}

static int deck_x(int deck) { return deck ? SECOND_DECK : X_MARGIN; }
static int mixer_x(int deck) { return deck ? 451 : 351; }
static int library_top(bool browse) { return browse ? 42 : 350; }
static int library_rows_y(bool browse) { return library_top(browse) + 46; }
static int row_height(bool browse) { return browse ? 20 : 17; }
static int deck_info_x(int deck) { return deck_x(deck) + (deck ? 10 : 103); }
static Rect overview_rect(int deck) { return (Rect){deck_info_x(deck), 218, 209, 24}; }
static Rect pitch_rect(int deck) { return (Rect){deck_info_x(deck) + 107, 197, 102, 15}; }
static Rect mode_rect(int deck, int mode)
{
    static const int offset[] = {131, 185, 231, 277};
    static const int width[] = {50, 42, 42, 35};
    return (Rect){deck_x(deck) + offset[mode], 278, width[mode], 20};
}
static Rect pad_rect(int deck, int pad) { return (Rect){deck_x(deck) + 10 + 76 * (pad % 4), 303 + 19 * (pad / 4), 74, 17}; }
static Rect eq_rect(int deck, int band) { return (Rect){mixer_x(deck), 151 + 18 * (2 - band), 38, 17}; }
static Rect filter_rect(int deck) { return (Rect){mixer_x(deck), 205, 38, 17}; }
static Rect channel_rect(int deck) { return (Rect){mixer_x(deck) + (deck ? 16 : 4), 249, 18, 52}; }
static Rect phones_rect(int deck) { return (Rect){mixer_x(deck), 226, 38, 18}; }
static Rect search_rect(bool browse) { return (Rect){436, library_top(browse) + 4, 385, 22}; }
static Rect search_clear_rect(bool browse) { return (Rect){796, library_top(browse) + 5, 24, 20}; }
static Rect browse_load_rect(int deck) { return (Rect){154 + 69 * deck, library_top(true) + 4, 65, 22}; }
static Rect row_rect(bool browse, int row)
{
    const int height = row_height(browse);
    return (Rect){TITLE_COLUMN, library_rows_y(browse) + height * row, 670, height};
}

static Rect sort_rect(bool browse, RbSort sort)
{
    static const int x[] = {TITLE_COLUMN, BPM_COLUMN, TIME_COLUMN};
    static const int w[] = {ARTIST_COLUMN - TITLE_COLUMN, TIME_COLUMN - BPM_COLUMN, 87};
    return (Rect){x[sort], library_rows_y(browse) - 19, w[sort], 19};
}

int rb_surface_rows(bool browse)
{
    return (LIBRARY_BOTTOM - library_rows_y(browse)) / row_height(browse);
}

static bool deck_button_enabled(const RbView *view, int deck, RbUiAction action)
{
    const RbDeckView *d = &view->decks[deck];
    switch (action) {
    case RB_UI_LOAD: return view->selected_track;
    case RB_UI_MASTER: return d->loaded;
    case RB_UI_SYNC: return d->loaded && d->bpm > 0 && view->decks[1 - deck].bpm > 0;
    case RB_UI_LOOP: case RB_UI_LOOP_LENGTH: return d->loop_available;
    default: return d->loaded;
    }
}

static bool pad_enabled(const RbDeckView *deck, int pad)
{
    if (!deck->loaded || !pad_labels[deck->mode][pad]) return false;
    return (deck->mode != RB_PAD_JUMP && deck->mode != RB_PAD_LOOP) || deck->loop_available;
}

static RbUiHit slider_hit(RbUiAction action, int deck, int index, Rect rect, int x, int max)
{
    x = bounded(x, rect.x, rect.x + rect.w - 1);
    const int value = ((x - rect.x) * max + (rect.w - 1) / 2) / (rect.w - 1);
    return (RbUiHit){.action = action, .deck = deck, .index = index, .value = value,
                     .continuous = action != RB_UI_SEEK};
}

static RbUiHit channel_hit(int deck, Rect rect, int y)
{
    const int position = bounded(rect.y + rect.h - 1 - y, 0, rect.h - 1);
    const int value = (position * 100 + (rect.h - 1) / 2) / (rect.h - 1);
    return (RbUiHit){.action = RB_UI_CHANNEL, .deck = deck, .value = value, .continuous = true};
}

RbUiHit rb_surface_drag(RbUiHit hit, int x, int y)
{
    Rect rect;
    switch (hit.action) {
    case RB_UI_EQ: rect = eq_rect(hit.deck, hit.index); break;
    case RB_UI_FILTER: rect = filter_rect(hit.deck); break;
    case RB_UI_CHANNEL: return channel_hit(hit.deck, channel_rect(hit.deck), y);
    case RB_UI_PITCH: rect = pitch_rect(hit.deck); break;
    case RB_UI_CROSSFADE: rect = crossfade_track; break;
    case RB_UI_VOLUME: rect = volume_track; break;
    default: return hit;
    }
    return slider_hit(hit.action, hit.deck, hit.index, rect, x, 100);
}

RbUiHit rb_surface_hit(const RbView *view, int x, int y)
{
    if (inside(performance_tab, x, y)) return (RbUiHit){.action = RB_UI_BROWSE};
    if (inside(browse_tab, x, y)) return (RbUiHit){.action = RB_UI_BROWSE, .value = 1};
    if (inside(console_tab, x, y)) return (RbUiHit){.action = RB_UI_CONSOLE};
    if (view->browse && view->selected_track) {
        for (int deck = 0; deck < 2; ++deck)
            if (inside(browse_load_rect(deck), x, y)) return (RbUiHit){.action = RB_UI_LOAD, .deck = deck};
    }
    if (!view->browse) {
        if (view->decks[view->focused_deck].loaded)
            for (size_t i = 0; i < sizeof(manual_loop) / sizeof(*manual_loop); ++i)
                if (inside(manual_loop[i], x, y))
                    return (RbUiHit){.action = manual_loop_action[i], .deck = view->focused_deck};
        for (int deck = 0; deck < 2; ++deck) {
            const RbDeckView *d = &view->decks[deck];
            for (size_t i = 0; i < sizeof(deck_buttons) / sizeof(*deck_buttons); ++i) {
                DeckButton button = deck_buttons[i];
                button.box.x += deck_x(deck);
                if (inside(button.box, x, y) && deck_button_enabled(view, deck, button.action))
                    return (RbUiHit){.action = button.action, .deck = deck, .value = button.value};
            }
            for (int mode = 0; mode < RB_PAD_MODES; ++mode)
                if (inside(mode_rect(deck, mode), x, y))
                    return (RbUiHit){.action = RB_UI_MODE, .deck = deck, .index = mode};
            for (int pad = 0; pad < RB_PAD_COUNT; ++pad)
                if (inside(pad_rect(deck, pad), x, y) && pad_enabled(d, pad))
                    return (RbUiHit){.action = RB_UI_PAD, .deck = deck, .index = pad};
            Rect overview = overview_rect(deck), pitch = pitch_rect(deck);
            if (d->loaded && inside(overview, x, y)) return slider_hit(RB_UI_SEEK, deck, 0, overview, x, 1000);
            if (d->loaded && inside(pitch, x, y)) return slider_hit(RB_UI_PITCH, deck, 0, pitch, x, 100);
            if (d->loaded && view->headphones && inside(phones_rect(deck), x, y))
                return (RbUiHit){.action = RB_UI_PHONES, .deck = deck};
            for (int band = 0; band < 3; ++band) {
                Rect eq = eq_rect(deck, band);
                if (inside(eq, x, y)) return slider_hit(RB_UI_EQ, deck, band, eq, x, 100);
            }
            Rect filter = filter_rect(deck), channel = channel_rect(deck);
            if (inside(filter, x, y)) return slider_hit(RB_UI_FILTER, deck, 0, filter, x, 100);
            if (inside(channel, x, y)) return channel_hit(deck, channel, y);
        }
        if (inside(crossfade_track, x, y)) return slider_hit(RB_UI_CROSSFADE, 0, 0, crossfade_track, x, 100);
        if (inside(volume_track, x, y)) return slider_hit(RB_UI_VOLUME, 0, 0, volume_track, x, 100);
    }
    if (view->query[0] && inside(search_clear_rect(view->browse), x, y))
        return (RbUiHit){.action = RB_UI_CLEAR_SEARCH};
    if (inside(search_rect(view->browse), x, y)) return (RbUiHit){.action = RB_UI_SEARCH};
    for (int sort = RB_SORT_TITLE; sort <= RB_SORT_DURATION; ++sort)
        if (inside(sort_rect(view->browse, (RbSort)sort), x, y))
            return (RbUiHit){.action = RB_UI_SORT, .index = sort};
    for (int row = 0; row < view->row_count && row < rb_surface_rows(view->browse); ++row)
        if (inside(row_rect(view->browse, row), x, y))
            return (RbUiHit){.action = RB_UI_SELECT, .index = view->rows[row].index};
    return (RbUiHit){0};
}

static void button(const RbView *view, Rect rect, const char *label, uint16_t color,
                   bool enabled, bool active)
{
    const bool hot = enabled && view->pointer && inside(rect, view->pointer_x, view->pointer_y);
    fill(rect, active && enabled ? color : hot ? focus : recessed);
    outline(rect, hot ? color : active && enabled ? color : soft_stroke);
    int label_width = 0;
    for (const unsigned char *p = (const unsigned char *)label; *p; ++p)
        label_width += fonts[SMALL].glyph[glyph_index(*p)].advance;
    const int inset = rect.w - label_width > 4 ? (rect.w - label_width) / 2 : 2;
    text(rect.x + inset, rect.y + rect.h / 2 + 4, rect.w - inset - 2, SMALL,
         enabled ? active ? base : ink : dimmed, label);
}

static void time_label(char *buffer, size_t size, unsigned seconds)
{
    snprintf(buffer, size, "%02u:%02u", seconds / 60, seconds % 60);
}

static void slider(Rect rect, int value, uint16_t tint, bool centered)
{
    const int middle = rect.y + rect.h / 2;
    const int left = rect.x + 3;
    const int right = rect.x + rect.w - 4;
    const int knob = left + (right - left) * bounded(value, 0, 100) / 100;
    const int start = centered ? (left + right) / 2 : left;
    fill((Rect){left, middle - 1, right - left + 1, 3}, stroke);
    if (knob != start)
        fill((Rect){knob < start ? knob : start, middle - 1, abs(knob - start) + 1, 3}, tint);
    fill((Rect){knob - 2, middle - 4, 5, 9}, ink);
}

static void line(int x, int y, int end_x, int end_y, uint16_t color)
{
    const int dx = abs(end_x - x), dy = -abs(end_y - y);
    const int sx = x < end_x ? 1 : -1, sy = y < end_y ? 1 : -1;
    int error = dx + dy;
    for (;;) {
        canvas[y * RB_WIDTH + x] = color;
        if (x == end_x && y == end_y) break;
        const int doubled = 2 * error;
        if (doubled >= dy) { error += dy; x += sx; }
        if (doubled <= dx) { error += dx; y += sy; }
    }
}

/* Clockwise unit vectors at 32 stops, scaled by 64. */
static const int8_t dial_points[][2] = {
    {0,-64}, {12,-63}, {24,-59}, {36,-53}, {45,-45}, {53,-36}, {59,-24}, {63,-12},
    {64,0}, {63,12}, {59,24}, {53,36}, {45,45}, {36,53}, {24,59}, {12,63},
    {0,64}, {-12,63}, {-24,59}, {-36,53}, {-45,45}, {-53,36}, {-59,24}, {-63,12},
    {-64,0}, {-63,-12}, {-59,-24}, {-53,-36}, {-45,-45}, {-36,-53}, {-24,-59}, {-12,-63}
};
enum { DIAL_STOPS = sizeof(dial_points) / sizeof(*dial_points) };

static void dial_tick(int x, int y, int inner, int outer, int stop, uint16_t color)
{
    const int dx = dial_points[stop][0], dy = dial_points[stop][1];
    line(x + dx * inner / 64, y + dy * inner / 64,
         x + dx * outer / 64, y + dy * outer / 64, color);
}

static void dial_ring(int x, int y, int radius, uint16_t color)
{
    for (int stop = 0; stop < DIAL_STOPS; ++stop) {
        const int8_t *a = dial_points[stop], *b = dial_points[(stop + 1) % DIAL_STOPS];
        line(x + a[0] * radius / 64, y + a[1] * radius / 64,
             x + b[0] * radius / 64, y + b[1] * radius / 64, color);
    }
}

static void clock_text(int x, int baseline, int face, uint16_t color, const char *label)
{
    int width = 0;
    for (const unsigned char *p = (const unsigned char *)label; *p; ++p)
        width += fonts[face].glyph[glyph_index(*p)].advance;
    text(x - width / 2, baseline, width, face, color, label);
}

static void jog_display(const RbDeckView *deck, int number)
{
    const int x = deck_x(number) + (number ? 269 : 53), y = 206;
    const uint16_t tint = deck_color[number];
    dial_ring(x, y, 37, stroke);
    dial_ring(x, y, 29, soft_stroke);
    const int elapsed = bounded((int)(deck->progress * DIAL_STOPS), 0, DIAL_STOPS);
    for (int i = 0; i < DIAL_STOPS; ++i)
        dial_tick(x, y, i % 4 ? 33 : 31, 35, i, i < elapsed ? tint : soft_stroke);
    if (!deck->loaded) {
        clock_text(x, y + 4, SMALL, dimmed, "--:--");
        return;
    }
    const unsigned position = (unsigned)(deck->progress * deck->duration * (DIAL_STOPS * 5.0f / 9.0f));
    dial_tick(x, y, 28, 38, position % DIAL_STOPS, tint);
    char time[18], remaining[18];
    time_label(time, sizeof(time), deck->elapsed);
    const unsigned left = deck->elapsed < deck->duration ? deck->duration - deck->elapsed : 0;
    remaining[0] = '-';
    time_label(remaining + 1, sizeof(remaining) - 1, left);
    clock_text(x, y + 1, BODY, ink, time);
    clock_text(x, y + 16, SMALL, muted, remaining);
}

static void top_bar(const RbView *view)
{
    fill((Rect){0, 0, RB_WIDTH, 35}, header);
    fill((Rect){0, 34, RB_WIDTH, 1}, stroke);
    button(view, performance_tab, "Performance", ink, true, !view->browse);
    button(view, browse_tab, "Browse", ink, true, view->browse);
    button(view, console_tab, "Console", muted, true, false);
    if (!view->browse) {
        int deck = view->focused_deck;
        text(234, 23, 55, SMALL, deck_color[deck], deck ? "Loop B" : "Loop A");
        for (size_t i = 0; i < sizeof(manual_loop) / sizeof(*manual_loop); ++i)
            button(view, manual_loop[i], manual_loop_label[i], deck_color[deck],
                   view->decks[deck].loaded, i == 2 && view->decks[deck].looping);
    }
    uint16_t state = view->audio ? meter_color : deck_color[1];
    fill((Rect){572, 16, 5, 5}, state);
    text(584, 23, 70, SMALL, muted, view->controller_audio ? "FLX4 audio" :
         view->audio ? "Audio ready" : "No audio");
    text(656, 23, 80, SMALL, muted, view->midi ? "FLX4 linked" : "Keyboard");
}

static void detail_wave(const RbDeckView *deck, int number)
{
    const Rect box = {X_MARGIN, 40 + number * 43, OUTER_WIDTH, 42};
    const int start = box.x + 26, width = box.w - 28, center = box.y + 20;
    const uint16_t tint = deck_color[number];
    fill(box, recessed);
    outline(box, soft_stroke);
    text(box.x + 9, center + 4, 17, LABEL, tint, deck_name[number]);
    fill((Rect){start, center, width, 1}, soft_stroke);
    if (deck->loaded) {
        const DjPerformance *w = &deck->detail;
        if (w->loop_left >= 0 && w->loop_right > w->loop_left) {
            int left = start + w->loop_left * width / DJ_DETAIL_BARS;
            int right = start + w->loop_right * width / DJ_DETAIL_BARS;
            fill((Rect){left, box.y + 2, right - left, box.h - 4}, blend(recessed, tint, 47));
            fill((Rect){left, box.y + 2, right - left, 2}, tint);
        }
        for (int i = 0; i < w->beat_count; ++i) {
            const DjBeatMark beat = w->beats[i];
            int x = start + beat.column * width / DJ_DETAIL_BARS;
            fill((Rect){x, box.y + 3, 1, box.h - 6}, beat.bar ? stroke : soft_stroke);
            fill((Rect){x, box.y + box.h - (beat.bar ? 7 : 4), 1, beat.bar ? 5 : 2},
                 beat.bar ? muted : stroke);
        }
        const uint16_t tail = blend(recessed, tint, 157);
        for (int n = 0; n < DJ_DETAIL_BARS; ++n) {
            if (!w->peak[n]) continue;
            const int height = 1 + w->peak[n] * 15 / 255;
            const int x = start + n * width / DJ_DETAIL_BARS;
            fill((Rect){x, center - height, n < DJ_DETAIL_BARS / 2 ? 3 : 2, height * 2 + 1},
                 n < DJ_DETAIL_BARS / 2 ? tint : tail);
        }
        for (int pad = 0; pad < RB_PAD_COUNT; ++pad) {
            const int marker = deck->cue_marker[pad];
            if (!deck->cue_set[pad] || marker < 0 || marker >= DJ_DETAIL_BARS) continue;
            const int x = start + marker * width / DJ_DETAIL_BARS;
            fill((Rect){x, box.y + 3, 1, box.h - 7}, tint);
            fill((Rect){x, box.y + 3, 5, 4}, tint);
        }
    }
    const int playhead = start + width / 2;
    fill((Rect){playhead, box.y + 2, 1, box.h - 4}, ink);
    fill((Rect){playhead - 2, box.y + 1, 5, 2}, tint);
}

static void overview_wave(const RbDeckView *deck, int number)
{
    Rect box = overview_rect(number);
    fill(box, recessed);
    outline(box, soft_stroke);
    if (!deck->loaded) return;
    const uint16_t tint = deck_color[number];
    const uint16_t tail = blend(recessed, tint, 133);
    const int middle = box.y + box.h / 2;
    const int stop = bounded((int)(deck->progress * (box.w - 3)), 0, box.w - 3);
    for (int i = 0; i < RB_OVERVIEW_BARS; ++i) {
        int peak = deck->overview[i];
        if (!peak) continue;
        int offset = i * (box.w - 4) / RB_OVERVIEW_BARS;
        int half = 1 + peak * 8 / 255;
        fill((Rect){box.x + 2 + offset, middle - half, 1, 2 * half}, offset <= stop ? tint : tail);
    }
    fill((Rect){box.x + 1 + stop, box.y + 2, 1, box.h - 4}, ink);
}

static bool deck_button_active(const RbView *view, int number, RbUiAction action)
{
    const RbDeckView *deck = &view->decks[number];
    switch (action) {
    case RB_UI_PLAY: return deck->playing;
    case RB_UI_MASTER: return view->master_deck == number;
    case RB_UI_SYNC: return deck->synced;
    case RB_UI_QUANTIZE: return deck->quantize;
    case RB_UI_KEY_LOCK: return deck->key_lock;
    case RB_UI_LOOP: return deck->looping;
    default: return false;
    }
}

static void deck_panel(const RbView *view, int number)
{
    const RbDeckView *deck = &view->decks[number];
    const uint16_t tint = deck_color[number];
    const int x = deck_x(number);
    const Rect panel_box = {x, DECK_TOP, DECK_WIDTH, DECK_BOTTOM - DECK_TOP};
    fill(panel_box, panel);
    outline(panel_box, view->focused_deck == number ? tint : stroke);
    const int chip_x = x + (number ? 293 : 10);
    const int title_x = x + (number ? 10 : 37);
    fill((Rect){chip_x, 139, 19, 20}, recessed);
    text(chip_x + 4, 154, 14, LABEL, tint, deck_name[number]);
    text(title_x, 156, 270, TITLE, ink, deck->loaded ? deck->title : "No track loaded");
    jog_display(deck, number);

    char bpm[24], pitch[22], loop[22];
    const int info = deck_info_x(number);
    if (deck->bpm > 0) snprintf(bpm, sizeof(bpm), "%.1f", deck->bpm);
    else snprintf(bpm, sizeof(bpm), "--");
    text(info, 204, 100, TIME, deck->bpm > 0 ? tint : dimmed, bpm);
    text(info + 107, 189, 48, SMALL, muted, "Tempo");
    text(info + 81, 204, 32, SMALL, muted, "BPM");
    if (deck->loaded) {
        if (deck->artist[0]) text(info, 175, 207, SMALL, muted, deck->artist);
        snprintf(pitch, sizeof(pitch), "%+.1f%%", deck->pitch);
        text(info + 156, 189, 53, SMALL, ink, pitch);
        slider(pitch_rect(number), deck->pitch_position, tint, true);
    } else {
        text(info, 175, 207, SMALL, dimmed, "Select a track to load");
        fill((Rect){info + 110, 203, 95, 3}, soft_stroke);
    }
    overview_wave(deck, number);

    const float beats = deck->loop_beats > 0 ? deck->loop_beats : 4.0f;
    if (beats == .125f) snprintf(loop, sizeof(loop), "1/8 beat");
    else if (beats == .25f) snprintf(loop, sizeof(loop), "1/4 beat");
    else if (beats == .5f) snprintf(loop, sizeof(loop), "1/2 beat");
    else snprintf(loop, sizeof(loop), "%.0f beats", beats);
    for (size_t i = 0; i < sizeof(deck_buttons) / sizeof(*deck_buttons); ++i) {
        DeckButton action = deck_buttons[i];
        action.box.x += x;
        const char *label = action.action == RB_UI_LOOP ? loop : action.label;
        if (action.action == RB_UI_PLAY && deck->playing) label = "Pause";
        button(view, action.box, label, tint, deck_button_enabled(view, number, action.action),
               deck_button_active(view, number, action.action));
    }
    for (int i = 0; i < RB_PAD_MODES; ++i)
        button(view, mode_rect(number, i), mode_labels[i], tint, true, (int)deck->mode == i);
    for (int pad = 0; pad < RB_PAD_COUNT; ++pad) {
        const char *label = pad_labels[deck->mode][pad];
        if (!label) continue;
        const bool active = deck->mode == RB_PAD_CUE ? deck->cue_set[pad]
                           : deck->mode == RB_PAD_FX && deck->fx_pad == pad;
        button(view, pad_rect(number, pad), label, tint, pad_enabled(deck, pad), active);
    }
}

static void meter(Rect rect, float normalized, uint16_t tint)
{
    int width = bounded((int)(normalized * rect.w), 0, rect.w);
    fill(rect, recessed);
    rect.w = width;
    fill(rect, tint);
}

static void mixer_knob(Rect hit, int value, uint16_t tint)
{
    const int x = hit.x + hit.w / 2, y = hit.y + hit.h / 2;
    const int stop = (20 + bounded(value, 0, 100) * 24 / 100) % DIAL_STOPS;
    dial_ring(x, y, 7, stroke);
    dial_tick(x, y, 1, 6, stop, tint);
    fill((Rect){x, y + 8, 1, 1}, dimmed);
}

static void channel_fader(Rect track, int level, uint16_t tint)
{
    const int center = track.x + track.w / 2;
    const int handle = track.y + 3 + (track.h - 7) * (100 - bounded(level, 0, 100)) / 100;
    fill((Rect){center - 1, track.y + 2, 3, track.h - 4}, recessed);
    fill((Rect){center, handle, 1, track.y + track.h - 2 - handle}, tint);
    fill((Rect){track.x + 2, handle - 3, track.w - 4, 7}, soft_stroke);
    fill((Rect){track.x + 3, handle, track.w - 6, 1}, ink);
}

static void channel_meter(int x, float level)
{
    enum { SEGMENTS = 10 };
    const int active = bounded((int)(level * SEGMENTS + 0.5f), 0, SEGMENTS);
    for (int i = 0; i < SEGMENTS; ++i) {
        const uint16_t color = i == SEGMENTS - 1 ? RGB(246, 111, 90) :
                               i >= SEGMENTS - 3 ? deck_color[1] : meter_color;
        fill((Rect){x, 295 - i * 5, 6, 4}, i < active ? color : recessed);
    }
}

static void mixer_panel(const RbView *view)
{
    const Rect box = {MIX_LEFT, DECK_TOP, MIX_WIDTH, DECK_BOTTOM - DECK_TOP};
    fill(box, panel);
    outline(box, stroke);
    clock_text(420, 145, SMALL, muted, "Mixer");
    clock_text(420, 163, SMALL, muted, "High");
    clock_text(420, 181, SMALL, muted, "Mid");
    clock_text(420, 199, SMALL, muted, "Low");
    clock_text(420, 217, SMALL, muted, "Filter");
    clock_text(420, 275, SMALL, muted, "Level");
    for (int d = 0; d < 2; ++d) {
        const RbDeckView *deck = &view->decks[d];
        const uint16_t tint = deck_color[d];
        clock_text(mixer_x(d) + 19, 145, SMALL, tint, deck_name[d]);
        for (int band = 0; band < 3; ++band)
            mixer_knob(eq_rect(d, band), (deck->eq[band] + 100) / 2, tint);
        mixer_knob(filter_rect(d), (deck->filter + 100) / 2, tint);
        button(view, phones_rect(d), "Cue", tint, deck->loaded && view->headphones, deck->monitor);
        channel_fader(channel_rect(d), deck->channel, tint);
        channel_meter(d ? 451 : 383, deck->level);
    }
    text(353, 316, 12, SMALL, deck_color[0], "A");
    text(477, 316, 13, SMALL, deck_color[1], "B");
    slider(crossfade_track, (int)(view->crossfade * 100), ink, true);
    text(352, 331, 44, SMALL, muted, "Master");
    slider(volume_track, view->master_volume, meter_color, false);
    text(354, 342, 11, SMALL, muted, "L");
    text(426, 342, 12, SMALL, muted, "R");
    meter((Rect){367, 337, 51, 4}, view->level[0], meter_color);
    meter((Rect){439, 337, 48, 4}, view->level[1], meter_color);
}

static void library_panel(const RbView *view)
{
    const int top = library_top(view->browse), list_y = library_rows_y(view->browse);
    const int rows = rb_surface_rows(view->browse);
    fill((Rect){X_MARGIN, top, OUTER_WIDTH, LIBRARY_BOTTOM - top}, panel);
    outline((Rect){X_MARGIN, top, OUTER_WIDTH, LIBRARY_BOTTOM - top}, stroke);
    fill((Rect){X_MARGIN + 1, top + 1, 134, LIBRARY_BOTTOM - top - 2}, recessed);
    fill((Rect){147, top + 1, 1, LIBRARY_BOTTOM - top - 2}, soft_stroke);
    fill((Rect){149, list_y - 19, 670, 19}, header);

    text(22, top + 21, 120, BODY, ink, "Library");
    text(22, top + 43, 112, SMALL, muted, view->folder[0] ? view->folder : "Tracks");
    char count[54];
    if (view->row_count)
        snprintf(count, sizeof(count), "%d–%d of %d", view->first_row + 1,
                 view->first_row + view->row_count, view->total_rows);
    else snprintf(count, sizeof(count), "0 tracks");
    text(22, top + 66, 116, SMALL, dimmed, count);

    Rect search = search_rect(view->browse);
    fill(search, recessed);
    outline(search, view->searching ? deck_color[0] : stroke);
    if (view->browse) {
        button(view, browse_load_rect(0), "Load A", deck_color[0], view->selected_track, false);
        button(view, browse_load_rect(1), "Load B", deck_color[1], view->selected_track, false);
    }
    if (view->query[0]) {
        text(search.x + 10, search.y + 15, search.w - 43, SMALL, ink, view->query);
        button(view, search_clear_rect(view->browse), "X", muted, true, false);
    } else text(search.x + 10, search.y + 15, search.w - 20, SMALL, muted, "Search tracks");

    static const char *const titles[] = {"Title", "BPM", "Time"};
    text(ARTIST_COLUMN + 10, list_y - 5, BPM_COLUMN - ARTIST_COLUMN - 20, SMALL, muted, "Artist");
    for (int i = RB_SORT_TITLE; i <= RB_SORT_DURATION; ++i) {
        const Rect column = sort_rect(view->browse, (RbSort)i);
        const bool hot = view->pointer && inside(column, view->pointer_x, view->pointer_y);
        if (hot) fill(column, focus);
        text(column.x + 10, list_y - 5, column.w - 21, SMALL,
             (int)view->sort == i ? ink : muted, titles[i]);
        if ((int)view->sort == i) {
            const int x = column.x + (i == RB_SORT_TITLE ? 45 : 48);
            const int y = list_y - 13;
            for (int n = 0; n < 3; ++n) {
                const int width = 2 * n + 1;
                fill((Rect){x - n, y + (view->sort_reverse ? 2 - n : n), width, 1}, deck_color[0]);
            }
        }
    }
    for (int i = 0; i < view->row_count && i < rows; ++i) {
        const RbLibraryRow *item = &view->rows[i];
        const Rect rect = row_rect(view->browse, i);
        const bool chosen = view->selected == item->index;
        const bool hot = view->pointer && inside(rect, view->pointer_x, view->pointer_y);
        const int baseline = rect.y + rect.h / 2 + 4;
        fill(rect, chosen || hot ? focus : i % 2 ? panel : recessed);
        if (chosen) fill((Rect){rect.x, rect.y + 2, 2, rect.h - 4}, deck_color[0]);
        text(TITLE_COLUMN + 10, baseline, ARTIST_COLUMN - TITLE_COLUMN - 18, SMALL, ink, item->name);
        text(ARTIST_COLUMN + 10, baseline, BPM_COLUMN - ARTIST_COLUMN - 18, SMALL, muted, item->artist);
        char bpm[24], duration[24];
        if (item->bpm > 0) snprintf(bpm, sizeof(bpm), "%.1f", item->bpm);
        else snprintf(bpm, sizeof(bpm), "--");
        if (item->duration > 0) time_label(duration, sizeof(duration), item->duration);
        else snprintf(duration, sizeof(duration), "--");
        text(BPM_COLUMN + 10, baseline, 65, SMALL, muted, bpm);
        text(TIME_COLUMN + 10, baseline, 67, SMALL, muted, duration);
    }
    if (!view->row_count)
        text(159, list_y + 25, 400, BODY, muted, view->query[0] ? "No tracks match the search" : "No tracks");
    if (view->total_rows > rows) {
        const int height = LIBRARY_BOTTOM - 4 - list_y;
        const int thumb = bounded(height * rows / view->total_rows, 8, height);
        const int position = (height - thumb) * view->first_row / (view->total_rows - rows);
        fill((Rect){822, list_y + 2, 3, height}, recessed);
        fill((Rect){822, list_y + 2 + position, 3, thumb}, muted);
    }
}

static void pointer(int x, int y)
{
    for (int i = 0; i < 10; ++i) {
        const int width = 1 + i / 2;
        fill((Rect){x, y + i, width + 2, 1}, base);
        fill((Rect){x + 1, y + i, width, 1}, ink);
    }
}

void rb_surface_draw(uint16_t *pixels, const RbView *view)
{
    canvas = pixels;
    fill((Rect){0, 0, RB_WIDTH, RB_HEIGHT}, base);
    top_bar(view);
    if (!view->browse) {
        detail_wave(&view->decks[0], 0);
        detail_wave(&view->decks[1], 1);
        deck_panel(view, 0);
        mixer_panel(view);
        deck_panel(view, 1);
    }
    library_panel(view);
    text(12, 518, 382, SMALL, muted, view->message);
    text(408, 518, 421, SMALL, muted, "1 / 2 Deck   Enter Load   Space Play   / Search   M/N/P Memory cues");
    if (view->pointer) pointer(view->pointer_x, view->pointer_y);
}
