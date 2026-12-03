#define _XOPEN_SOURCE 700
#define _DEFAULT_SOURCE
#include <dirent.h>
#include <errno.h>
#include <glob.h>
#include <limits.h>
#include <locale.h>
#include <math.h>
#include <ncurses.h>
#include <pthread.h>
#include <signal.h>
#include <sndfile.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include "audio.h"
#include "cues.h"
#include "display.h"
#include "midi.h"
#include "mouse.h"

typedef struct {
    char *path, *analysis, *title, *artist;
    float bpm;
    unsigned duration;
} Entry;
static RbDeck deck[2] = {{.channel_gain = 100, .trim = 100, .quantize = true},
                         {.channel_gain = 100, .trim = 100, .quantize = true}};
static RbTransport transport[2] = { RB_TRANSPORT_DEFAULT, RB_TRANSPORT_DEFAULT };
static RbAudio audio;
static RbView view, previous;
static Entry *library;
static Entry **visible, *loaded[2];
static size_t count, capacity, visible_count;
static unsigned selected, focused, fader = 50, volume = 100;
static unsigned mix_peak[2];
static pthread_mutex_t deck_lock = PTHREAD_MUTEX_INITIALIZER;
static bool audio_exit, audio_failed;
static bool auto_flx4, phones_ready;
static int requested_card = -1, active_card = -1;
static unsigned headphone_mix;
static int mouse_fd = -1;
static bool mouse_down, graphical;
static RbUiHit mouse_hold;
static uint8_t overview[2][RB_OVERVIEW_BARS];
static volatile sig_atomic_t stopped;

static void stop(int unused) { (void)unused; stopped = 1; }
static int64_t now_ms(void);

static const char *filename(const char *path)
{
    const char *sep = strrchr(path, '/');
    return sep ? sep + 1 : path;
}

static bool audio_file(const char *path)
{
    const char *last = strrchr(path, '.');
    if (!last) return false;
    static const char *const types[] = {".wav", ".flac", ".mp3", ".aiff", ".aif", ".ogg"};
    for (size_t i = 0; i < sizeof(types) / sizeof(*types); ++i)
        if (!strcasecmp(last, types[i])) return true;
    return false;
}

static bool add_entry(const char *path, const char *analysis)
{
    struct stat status;
    if (stat(path, &status) || !S_ISREG(status.st_mode) || !audio_file(path)) return true;
    if (count == capacity) {
        if (capacity > SIZE_MAX / 2 / sizeof(*library)) return false;
        size_t next_capacity = capacity ? capacity * 2 : 32;
        Entry *next = realloc(library, next_capacity * sizeof(*library));
        if (!next) return false;
        library = next;
        capacity = next_capacity;
    }
    Entry entry = {.path = strdup(path), .analysis = analysis ? strdup(analysis) : NULL};
    SF_INFO format = {0};
    SNDFILE *source = sf_open(path, SFM_READ, &format);
    if (source) {
        const char *title = sf_get_string(source, SF_STR_TITLE);
        const char *artist = sf_get_string(source, SF_STR_ARTIST);
        if (title && *title) entry.title = strdup(title);
        if (artist && *artist) entry.artist = strdup(artist);
        if (format.samplerate > 0 && format.frames > 0)
            entry.duration = (unsigned)(format.frames / format.samplerate);
        sf_close(source);
    }
    if (!entry.path || (analysis && !entry.analysis)) {
        free(entry.path);
        free(entry.analysis);
        free(entry.title);
        free(entry.artist);
        return false;
    }
    entry.bpm = rb_analysis_first_bpm(analysis);
    library[count++] = entry;
    return true;
}

static const char *entry_title(const Entry *entry)
{
    return entry->title ? entry->title : filename(entry->path);
}

static int entry_order(const void *a, const void *b)
{
    const Entry *left = *(Entry *const *)a, *right = *(Entry *const *)b;
    int direction = view.sort_reverse ? -1 : 1;
    if (view.sort == RB_SORT_BPM && left->bpm != right->bpm) {
        if (!left->bpm || !right->bpm) return left->bpm ? -1 : 1;
        return left->bpm < right->bpm ? -direction : direction;
    }
    if (view.sort == RB_SORT_DURATION && left->duration != right->duration)
        return left->duration < right->duration ? -direction : direction;
    int order = strcasecmp(entry_title(left), entry_title(right));
    return order < 0 ? -direction : order > 0 ? direction : strcmp(left->path, right->path);
}

static void filter_library(void)
{
    Entry *selection = selected < visible_count ? visible[selected] : NULL;
    visible_count = 0;
    for (size_t i = 0; i < count; ++i) {
        Entry *e = &library[i];
        if (!view.query[0] || strcasestr(entry_title(e), view.query) ||
            (e->artist && strcasestr(e->artist, view.query))) visible[visible_count++] = e;
    }
    qsort(visible, visible_count, sizeof(*visible), entry_order);
    selected = 0;
    for (size_t i = 0; i < visible_count; ++i)
        if (visible[i] == selection) { selected = (unsigned)i; break; }
    view.first_row = 0;
}

static bool read_library(const char *root, bool usb)
{
    char path[PATH_MAX];
    if (usb) {
        if (snprintf(path, sizeof(path), "%s/PIONEER/USBANLZ/*/*/ANLZ*.DAT", root) >= (int)sizeof(path))
            return false;
        glob_t analyses = {0};
        if (glob(path, GLOB_NOSORT, NULL, &analyses)) {
            globfree(&analyses);
            return false;
        }
        for (size_t i = 0; i < analyses.gl_pathc; ++i) {
            char source[PATH_MAX];
            const char *analysis = analyses.gl_pathv[i];
            if (rb_analysis_source(analysis, source, sizeof(source)) ||
                strncmp(source, "/Contents/", 10) || strstr(source, "/../") ||
                snprintf(path, sizeof(path), "%s%s", root, source) >= (int)sizeof(path))
                continue;
            if (!add_entry(path, analysis)) { globfree(&analyses); return false; }
        }
        globfree(&analyses);
    } else {
        DIR *dir = opendir(root);
        if (!dir) return false;
        struct dirent *entry;
        while ((entry = readdir(dir))) {
            if (entry->d_name[0] == '.' || !audio_file(entry->d_name)) continue;
            if (snprintf(path, sizeof(path), "%s/%s", root, entry->d_name) >= (int)sizeof(path)) continue;
            char companion[PATH_MAX];
            int len = snprintf(companion, sizeof(companion), "%s.DAT", path);
            const char *analysis = len >= 0 && len < (int)sizeof(companion) && !access(companion, R_OK) ?
                                   companion : NULL;
            if (!add_entry(path, analysis)) { closedir(dir); return false; }
        }
        closedir(dir);
    }
    visible = count ? malloc(count * sizeof(*visible)) : NULL;
    if (!visible) return false;
    filter_library();
    return true;
}

static void build_overview(unsigned index, const RbAnalysis *analysis)
{
    memset(overview[index], 0, sizeof(overview[index]));
    for (size_t i = 0; i < analysis->wave_count; ++i) {
        size_t bin = i * RB_OVERVIEW_BARS / analysis->wave_count;
        unsigned height = analysis->wave[i] * 8;
        if (height > overview[index][bin]) overview[index][bin] = (uint8_t)height;
    }
}

static void load(unsigned index)
{
    if (selected >= visible_count) return;
    Entry *entry = visible[selected];
    RbDeck next = {0};
    RbTransport next_transport = RB_TRANSPORT_DEFAULT;
    if (!rb_deck_load(&next, entry->path, entry->analysis, 0)) {
        snprintf(view.message, sizeof(view.message), "Could not load track");
        return;
    }
    rb_cues_read(entry->path, &next, &next_transport);
    build_overview(index, &next.analysis);
    pthread_mutex_lock(&deck_lock);
    RbDeck previous_deck = deck[index];
    next.channel_gain = previous_deck.channel_gain;
    next.trim = previous_deck.trim;
    next.quantize = previous_deck.quantize;
    next.key_lock = previous_deck.key_lock;
    next.monitor = previous_deck.monitor;
    memcpy(next.eq, previous_deck.eq, sizeof(next.eq));
    next.filter = previous_deck.filter;
    next_transport.pad_mode = transport[index].pad_mode;
    next_transport.pitch_range = transport[index].pitch_range;
    deck[index] = next;
    transport[index] = next_transport;
    if (!deck[1 - index].file) view.master_deck = (int)index;
    pthread_mutex_unlock(&deck_lock);
    rb_deck_close(&previous_deck);
    loaded[index] = entry;
    RbDeckView *out = &view.decks[index];
    snprintf(out->title, sizeof(out->title), "%s", entry_title(entry));
    snprintf(out->artist, sizeof(out->artist), "%s", entry->artist ? entry->artist : "");
    snprintf(view.message, sizeof(view.message), "%s",
             entry->analysis ? "Beat grid and waveform loaded" : "Track loaded");
}

static void toggle_display(void)
{
    if (graphical) {
        rb_display_close();
        graphical = false;
        clearok(stdscr, TRUE);
    } else graphical = rb_display_open();
    memset(&previous, 0, sizeof(previous));
}

static int limited(int x, int max)
{
    return x < 0 ? 0 : x > max ? max : x;
}

static void select_relative(int delta)
{
    if (visible_count) selected = limited((int)selected + delta, (int)visible_count - 1);
}

static void save_cues(unsigned index)
{
    if (!loaded[index]) return;
    RbCue hot[8], memory[8];
    pthread_mutex_lock(&deck_lock);
    memcpy(hot, deck[index].cue, sizeof(hot));
    memcpy(memory, transport[index].memory, sizeof(memory));
    if (loaded[index] == loaded[1 - index]) {
        memcpy(deck[1 - index].cue, hot, sizeof(hot));
        memcpy(transport[1 - index].memory, memory, sizeof(memory));
    }
    pthread_mutex_unlock(&deck_lock);
    if (!rb_cues_write(loaded[index]->path, hot, memory))
        snprintf(view.message, sizeof(view.message), "Cue changes could not be saved");
}

static void cue_pad(unsigned index, unsigned pad, int action)
{
    if (pad >= RB_PAD_COUNT || !loaded[index]) return;
    pthread_mutex_lock(&deck_lock);
    RbDeck *d = &deck[index];
    bool save = action == 1 || action == 2 || (!action && !d->cue[pad].set);
    if (action == 2) d->cue[pad] = (RbCue){0};
    else {
        rb_deck_cue(d, pad, save);
        if (!action && !save && d->position / RB_ONE < d->frames) d->playing = true;
    }
    pthread_mutex_unlock(&deck_lock);
    if (save) save_cues(index);
}

static void memory_cue(unsigned index, int direction, bool remove)
{
    pthread_mutex_lock(&deck_lock);
    bool ok = rb_transport_memory(&deck[index], &transport[index], direction, remove);
    pthread_mutex_unlock(&deck_lock);
    if (!ok) {
        snprintf(view.message, sizeof(view.message), "%s",
                 direction ? "No memory cue in that direction" : "Memory cue unavailable here");
    } else {
        snprintf(view.message, sizeof(view.message), "%s",
                 direction ? "Memory cue recalled" : remove ? "Memory cue removed" : "Memory cue saved");
        if (!direction) save_cues(index);
    }
}

static void apply_fx(RbDeck *d, RbTransport *t, unsigned pad, bool release, bool momentary)
{
    static const RbEffect types[] = {RB_FX_ECHO, RB_FX_ECHO, RB_FX_ECHO, RB_FX_REVERB,
                                   RB_FX_TRANS, RB_FX_TRANS, RB_FX_TRANS, RB_FX_REVERB};
    static const unsigned depth[] = {24, 40, 56, 70, 25, 50, 75, 100};
    pad %= sizeof(types) / sizeof(*types);
    if (release || (!momentary && t->fx_pad == (int)pad)) {
        if (t->fx_pad == (int)pad) {
            d->effect = RB_FX_NONE;
            t->fx_pad = -1;
        }
    } else {
        d->effect = types[pad];
        d->effect_mix = depth[pad];
        t->fx_pad = (int)pad;
    }
}

static void performance_pad(unsigned index, RbPadMode mode, unsigned pad, bool release, bool momentary)
{
    if (pad >= RB_PAD_COUNT || !loaded[index]) return;
    if (mode == RB_PAD_CUE && !release) {
        cue_pad(index, pad, 0);
        return;
    }
    pthread_mutex_lock(&deck_lock);
    RbDeck *d = &deck[index];
    RbTransport *t = &transport[index];
    if (mode == RB_PAD_FX) apply_fx(d, t, pad, release, momentary);
    if (mode == RB_PAD_JUMP && !release) {
        int jumps = rb_jump_beats(pad) * (momentary && t->jump_page ? 2 : 1);
        if (!rb_transport_jump(d, jumps))
            snprintf(view.message, sizeof(view.message), "Beat Jump needs a beat grid");
    }
    if (mode == RB_PAD_LOOP && !release) {
        bool was_looping = d->looping;
        bool ok = rb_transport_resize(d, t, pad);
        if (ok && !was_looping) ok = rb_transport_loop(d, t);
        if (!ok) snprintf(view.message, sizeof(view.message), "Loop does not fit here");
    }
    pthread_mutex_unlock(&deck_lock);
}

static void control(unsigned index, RbUiAction action, int parameter, int value)
{
    if (action == RB_UI_LOAD) { focused = index; load(index); return; }
    if (action == RB_UI_PAD) {
        focused = index;
        performance_pad(index, (RbPadMode)transport[index].pad_mode, (unsigned)parameter, false, false);
        return;
    }
    if (action != RB_UI_CROSSFADE && action != RB_UI_VOLUME) focused = index;
    pthread_mutex_lock(&deck_lock);
    RbDeck *d = &deck[index];
    RbTransport *t = &transport[index];
    switch (action) {
    case RB_UI_PLAY:
        if (!d->file) break;
        t->cue_recall_at = 0;
        if (d->previewing) { d->previewing = false; break; }
        if (d->position / RB_ONE >= d->frames) d->position = 0;
        d->playing = !d->playing;
        break;
    case RB_UI_CUE:
        if (rb_transport_cue(d, t, value != 0, now_ms()))
            snprintf(view.message, sizeof(view.message), "Deck %c cue set", 'A' + (int)index);
        break;
    case RB_UI_SYNC:
        if (t->synced) t->synced = false;
        else if (rb_deck_sync(d, &deck[1 - index])) {
            view.master_deck = 1 - (int)index;
            transport[1 - index].synced = false;
            t->synced = true;
        } else snprintf(view.message, sizeof(view.message), "Sync needs a beat grid on both decks");
        break;
    case RB_UI_MASTER:
        view.master_deck = (int)index;
        t->synced = false;
        break;
    case RB_UI_QUANTIZE: d->quantize = !d->quantize; break;
    case RB_UI_KEY_LOCK: d->key_lock = !d->key_lock; break;
    case RB_UI_LOOP:
        if (!rb_transport_loop(d, t))
            snprintf(view.message, sizeof(view.message), "Loop needs a beat grid and room before track end");
        break;
    case RB_UI_LOOP_LENGTH:
        rb_transport_resize(d, t, (unsigned)limited((int)t->loop_size + value, RB_LOOP_SIZES - 1));
        break;
    case RB_UI_LOOP_IN: rb_transport_mark(d, t, false); break;
    case RB_UI_LOOP_OUT:
        if (!rb_transport_mark(d, t, true))
            snprintf(view.message, sizeof(view.message), "Set a loop in point first");
        break;
    case RB_UI_RELOOP:
        if (!rb_transport_reloop(d))
            snprintf(view.message, sizeof(view.message), "No stored loop");
        break;
    case RB_UI_MODE: t->pad_mode = limited(parameter, RB_PAD_MODES - 1); break;
    case RB_UI_SEEK: rb_transport_seek(d, value / 1000.0); break;
    case RB_UI_EQ: if (parameter >= 0 && parameter < 3) d->eq[parameter] = 2 * value - 100; break;
    case RB_UI_FILTER: d->filter = 2 * value - 100; break;
    case RB_UI_PITCH:
        t->synced = false;
        rb_transport_speed(d, ((int)value - 50) * (t->pitch_range / 50.0));
        break;
    case RB_UI_CHANNEL: d->channel_gain = (unsigned)value; break;
    case RB_UI_CROSSFADE: fader = (unsigned)value; break;
    case RB_UI_VOLUME: volume = (unsigned)value; break;
    case RB_UI_PHONES:
        if (phones_ready) d->monitor = !d->monitor;
        else snprintf(view.message, sizeof(view.message), "Set a headphone device with RB_PHONES or RB_PCM4");
        break;
    default: break;
    }
    if (index == (unsigned)view.master_deck && transport[1 - index].synced)
        rb_transport_follow(&deck[1 - index], d);
    pthread_mutex_unlock(&deck_lock);
}

static bool search_key(int code)
{
    if (!view.searching) return false;
    size_t length = strlen(view.query);
    if (code == 27 || code == '\n' || code == '\r' || code == KEY_ENTER) {
        view.searching = false;
    } else if (code == KEY_BACKSPACE || code == 8 || code == 127) {
        if (length) {
            do --length; while (length && ((unsigned char)view.query[length] & 0xC0) == 0x80);
            view.query[length] = '\0';
            filter_library();
        }
    } else if (code >= 32 && code <= 255 && length + 1 < sizeof(view.query)) {
        view.query[length] = (char)code;
        view.query[length + 1] = '\0';
        if (code < 128 || (code & 0xC0) == 0x80) filter_library();
    }
    return true;
}

static void key(int code)
{
    if (search_key(code)) return;
    if (code >= KEY_F(1) && code <= KEY_F(4))
        performance_pad(focused, (RbPadMode)transport[focused].pad_mode, (unsigned)(code - KEY_F(1)), false, false);
    if (code >= KEY_F(5) && code <= KEY_F(8)) cue_pad(focused, (unsigned)(code - KEY_F(5)), 1);
    if (code >= KEY_F(9) && code <= KEY_F(12)) cue_pad(focused, (unsigned)(code - KEY_F(9)), 3);
    switch (code) {
    case 'q': case 27: stopped = 1; break;
    case 7: toggle_display(); break;
    case '/': view.searching = true; break;
    case 'b': view.browse = !view.browse; break;
    case '1': focused = 0; break;
    case '2': focused = 1; break;
    case 'k': case KEY_UP: select_relative(-1); break;
    case 'j': case KEY_DOWN: select_relative(1); break;
    case KEY_NPAGE: select_relative(rb_surface_rows(view.browse)); break;
    case KEY_PPAGE: select_relative(-rb_surface_rows(view.browse)); break;
    case '\n': case '\r': case KEY_ENTER: control(focused, RB_UI_LOAD, 0, 0); break;
    case ' ': control(focused, RB_UI_PLAY, 0, 0); break;
    case 'c': control(focused, RB_UI_CUE, 0, 1); control(focused, RB_UI_CUE, 0, 0); break;
    case 'y': control(focused, RB_UI_SYNC, 0, 0); break;
    case 'g': control(focused, RB_UI_MASTER, 0, 0); break;
    case 'z': control(focused, RB_UI_QUANTIZE, 0, 0); break;
    case 't': control(focused, RB_UI_KEY_LOCK, 0, 0); break;
    case 'l': control(focused, RB_UI_LOOP, 0, 0); break;
    case '[': control(focused, RB_UI_LOOP_LENGTH, 0, -1); break;
    case ']': control(focused, RB_UI_LOOP_LENGTH, 0, 1); break;
    case '\t': control(focused, RB_UI_MODE, (transport[focused].pad_mode + 1) % RB_PAD_MODES, 0); break;
    case KEY_LEFT: performance_pad(focused, RB_PAD_JUMP, 3, false, false); break;
    case KEY_RIGHT: performance_pad(focused, RB_PAD_JUMP, 4, false, false); break;
    case '5': control(0, RB_UI_PHONES, 0, 0); break;
    case '6': control(1, RB_UI_PHONES, 0, 0); break;
    case '<': control(focused, RB_UI_CROSSFADE, 0, limited((int)fader - 5, 100)); break;
    case '>': control(focused, RB_UI_CROSSFADE, 0, limited((int)fader + 5, 100)); break;
    case '-': control(focused, RB_UI_VOLUME, 0, limited((int)volume - 5, 100)); break;
    case '+': control(focused, RB_UI_VOLUME, 0, limited((int)volume + 5, 100)); break;
    case 'm': memory_cue(focused, 0, false); break;
    case 'M': memory_cue(focused, 0, true); break;
    case 'n': memory_cue(focused, 1, false); break;
    case 'p': memory_cue(focused, -1, false); break;
    case 'i': control(focused, RB_UI_LOOP_IN, 0, 0); break;
    case 'o': control(focused, RB_UI_LOOP_OUT, 0, 0); break;
    case 'r': control(focused, RB_UI_RELOOP, 0, 0); break;
    case ',': case '.':
        pthread_mutex_lock(&deck_lock);
        if (deck[focused].rate) {
            double speed = (double)deck[focused].step * RB_RATE / RB_ONE / deck[focused].rate;
            transport[focused].synced = false;
            rb_transport_speed(&deck[focused], 100 * (speed - 1) + (code == '.' ? 1 : -1));
        }
        pthread_mutex_unlock(&deck_lock);
        break;
    default: break;
    }
}

static void midi_fx(const RbMidiEvent *event)
{
    static RbEffect choice[2] = { RB_FX_ECHO, RB_FX_ECHO };
    unsigned targets = event->targets ? event->targets : 1u << event->deck;
    pthread_mutex_lock(&deck_lock);
    for (unsigned index = 0; index < 2; ++index) {
        if (!(targets & (1u << index))) continue;
        RbDeck *d = &deck[index];
        RbTransport *t = &transport[index];
        switch (event->action) {
        case RB_MIDI_FX_TOGGLE:
            d->effect = d->effect == RB_FX_NONE ? choice[index] : RB_FX_NONE;
            t->fx_pad = -1;
            break;
        case RB_MIDI_FX_RELEASE:
            d->effect = RB_FX_NONE;
            t->fx_pad = -1;
            break;
        case RB_MIDI_FX_DEPTH: d->effect_mix = event->value * 100 / 16383; break;
        case RB_MIDI_FX_BEAT_DOWN: case RB_MIDI_FX_BEAT_UP:
            d->effect_beat = (unsigned)limited((int)d->effect_beat +
                             (event->action == RB_MIDI_FX_BEAT_UP ? 1 : -1), 4);
            break;
        case RB_MIDI_FX_SELECT_NEXT: case RB_MIDI_FX_SELECT_PREV:
            if (event->action == RB_MIDI_FX_SELECT_NEXT) choice[index] = choice[index] == RB_FX_REVERB ? RB_FX_ECHO : choice[index] + 1;
            else choice[index] = choice[index] == RB_FX_ECHO ? RB_FX_REVERB : choice[index] - 1;
            if (d->effect != RB_FX_NONE) {
                d->effect = choice[index];
                t->fx_pad = -1;
            }
            break;
        default: break;
        }
    }
    pthread_mutex_unlock(&deck_lock);
}

static void midi_deck(const RbMidiEvent *event)
{
    unsigned index = event->deck;
    unsigned value = event->value;
    RbDeck *d = &deck[index];
    RbTransport *t = &transport[index];
    pthread_mutex_lock(&deck_lock);
    switch (event->action) {
    case RB_MIDI_LOOP_IN: rb_transport_mark(d, t, false); break;
    case RB_MIDI_LOOP_OUT: rb_transport_mark(d, t, true); break;
    case RB_MIDI_LOOP_ACTIVE: rb_transport_reloop(d); break;
    case RB_MIDI_PITCH_RANGE:
        t->pitch_range = t->pitch_range == 6 ? 8 : t->pitch_range == 8 ? 16 : t->pitch_range == 16 ? 50 : 6;
        snprintf(view.message, sizeof(view.message), "Deck %c pitch range: ±%u%%", 'A' + (int)index, t->pitch_range);
        break;
    case RB_MIDI_TRACK_START: rb_transport_seek(d, 0); break;
    case RB_MIDI_JOG_TOUCH:
        if (!d->file) break;
        if (value && !t->jog_touch) {
            if (!t->jog_until) t->normal_step = d->step;
            t->jog_touch = true;
            t->jog_playing = d->playing;
            d->playing = false;
        } else if (!value && t->jog_touch) {
            t->jog_touch = false;
            t->jog_until = 0;
            d->jog_direction = 0;
            d->step = t->normal_step;
            d->playing = t->jog_playing;
        }
        break;
    case RB_MIDI_JOG_SCRATCH: case RB_MIDI_JOG_BEND: case RB_MIDI_JOG_SEARCH:
        if (d->file) {
            const double duration = (double)d->frames / d->rate;
            int delta = (int)value - 64;
            if (event->action == RB_MIDI_JOG_SEARCH || (!d->playing && !t->jog_touch)) {
                double scale = event->action == RB_MIDI_JOG_SEARCH ? .04 : .003;
                rb_transport_seek(d, (rb_deck_seconds(d) + delta * scale) / duration);
            } else if (t->jog_touch && delta) {
                d->jog_direction = delta < 0 ? -1 : 1;
                d->looping = false;
                rb_transport_speed(d, -50 + limited(abs(delta) * 8, 150));
                d->playing = true;
                t->jog_until = now_ms() + 55;
            } else if (delta) {
                if (!t->jog_until) t->normal_step = d->step;
                d->step = (unsigned)(t->normal_step * (1 + fmax(-.12, fmin(.12, delta * .006))));
                t->jog_until = now_ms() + 95;
            }
        }
        break;
    case RB_MIDI_BEAT_PAGE_PREV: case RB_MIDI_BEAT_PAGE_NEXT:
        t->jump_page = event->action == RB_MIDI_BEAT_PAGE_NEXT ? 1 : 0;
        snprintf(view.message, sizeof(view.message), "Deck %c Beat Jump: %s", 'A' + (int)index,
                 t->jump_page ? "long steps" : "short steps");
        break;
    default: break;
    }
    pthread_mutex_unlock(&deck_lock);
}

static void midi_read(void)
{
    RbMidiEvent e;
    for (unsigned i = 0; i < 32 && rb_midi_read(&e); ++i) {
        if (e.deck > 1) continue;
        unsigned index = e.deck;
        int value = (int)e.value;
        int percent = (value * 100 + 8191) / 16383;
        switch (e.action) {
        case RB_MIDI_PLAY: control(index, RB_UI_PLAY, 0, 0); break;
        case RB_MIDI_CUE: control(index, RB_UI_CUE, 0, value); break;
        case RB_MIDI_SYNC: control(index, RB_UI_SYNC, 0, 0); break;
        case RB_MIDI_MASTER: control(index, RB_UI_MASTER, 0, 0); break;
        case RB_MIDI_LOOP: control(index, RB_UI_LOOP, 0, 0); break;
        case RB_MIDI_LOOP_HALF: control(index, RB_UI_LOOP_LENGTH, 0, -1); break;
        case RB_MIDI_LOOP_DOUBLE: control(index, RB_UI_LOOP_LENGTH, 0, 1); break;
        case RB_MIDI_MONITOR: control(index, RB_UI_PHONES, 0, 0); break;
        case RB_MIDI_HEAD_MIX:
            pthread_mutex_lock(&deck_lock);
            headphone_mix = (unsigned)percent;
            pthread_mutex_unlock(&deck_lock);
            break;
        case RB_MIDI_LOAD: control(index, RB_UI_LOAD, 0, 0); break;
        case RB_MIDI_HOT_CUE: cue_pad(index, e.value, 0); break;
        case RB_MIDI_CLEAR_HOT_CUE: cue_pad(index, e.value, 2); break;
        case RB_MIDI_CHANNEL_FADER: control(index, RB_UI_CHANNEL, 0, percent); break;
        case RB_MIDI_TRIM:
            pthread_mutex_lock(&deck_lock);
            deck[index].trim = (e.value * 200 + 8191) / 16383;
            pthread_mutex_unlock(&deck_lock);
            break;
        case RB_MIDI_CROSSFADER: control(index, RB_UI_CROSSFADE, 0, percent); break;
        case RB_MIDI_FILTER: control(index, RB_UI_FILTER, 0, percent); break;
        case RB_MIDI_EQ_LOW: control(index, RB_UI_EQ, 0, percent); break;
        case RB_MIDI_EQ_MID: control(index, RB_UI_EQ, 1, percent); break;
        case RB_MIDI_EQ_HIGH: control(index, RB_UI_EQ, 2, percent); break;
        case RB_MIDI_PITCH:
            pthread_mutex_lock(&deck_lock);
            transport[index].synced = false;
            rb_transport_speed(&deck[index], (value - 8192) * (transport[index].pitch_range / 8192.0));
            transport[index].normal_step = deck[index].step;
            pthread_mutex_unlock(&deck_lock);
            break;
        case RB_MIDI_BROWSE: select_relative(value - 64); break;
        case RB_MIDI_BROWSE_TOGGLE: view.browse = !view.browse; break;
        case RB_MIDI_PAD_MODE: control(index, RB_UI_MODE, value, 0); break;
        case RB_MIDI_BEAT_JUMP: performance_pad(index, RB_PAD_JUMP, e.value, false, true); break;
        case RB_MIDI_BEAT_LOOP: performance_pad(index, RB_PAD_LOOP, e.value, false, false); break;
        case RB_MIDI_PAD_FX: performance_pad(index, RB_PAD_FX, e.value % 8, !e.pressed, true); break;
        case RB_MIDI_MEMORY_PREV: memory_cue(index, -1, false); break;
        case RB_MIDI_MEMORY_NEXT: memory_cue(index, 1, false); break;
        case RB_MIDI_MEMORY_SET: memory_cue(index, 0, false); break;
        case RB_MIDI_MEMORY_DELETE: memory_cue(index, 0, true); break;
        case RB_MIDI_FX_TOGGLE: case RB_MIDI_FX_RELEASE: case RB_MIDI_FX_DEPTH:
        case RB_MIDI_FX_BEAT_DOWN: case RB_MIDI_FX_BEAT_UP:
        case RB_MIDI_FX_SELECT_NEXT: case RB_MIDI_FX_SELECT_PREV:
            midi_fx(&e);
            break;
        default: midi_deck(&e); break;
        }
    }
}

static void mouse_activate(RbUiHit hit)
{
    switch (hit.action) {
    case RB_UI_NONE: break;
    case RB_UI_CONSOLE: toggle_display(); break;
    case RB_UI_BROWSE: view.browse = hit.value != 0; break;
    case RB_UI_SEARCH: view.searching = true; break;
    case RB_UI_CLEAR_SEARCH: view.query[0] = '\0'; filter_library(); break;
    case RB_UI_SORT:
        if (view.sort == (RbSort)hit.index) view.sort_reverse = !view.sort_reverse;
        else { view.sort = (RbSort)hit.index; view.sort_reverse = false; }
        filter_library();
        break;
    case RB_UI_SELECT:
        if (hit.index >= 0 && (size_t)hit.index < visible_count) selected = (unsigned)hit.index;
        break;
    case RB_UI_CUE: control((unsigned)hit.deck, hit.action, hit.index, 1); break;
    default:
        control(hit.deck >= 0 && hit.deck < 2 ? (unsigned)hit.deck : focused, hit.action, hit.index, hit.value);
        break;
    }
}

static void mouse_read(void)
{
    if (mouse_fd < 0) return;
    DjMouseEvent event;
    for (unsigned i = 0; i < 16 && dj_mouse_read(mouse_fd, &event) == 1; ++i) {
        view.pointer = true;
        view.pointer_x = limited(view.pointer_x + event.dx, RB_WIDTH - 1);
        view.pointer_y = limited(view.pointer_y + event.dy, RB_HEIGHT - 1);
        if (event.scroll) select_relative(-event.scroll);
        RbUiHit hit = rb_surface_hit(&view, view.pointer_x, view.pointer_y);
        if (event.button > 0 && !mouse_down) {
            mouse_down = true;
            mouse_hold = hit;
            mouse_activate(hit);
        } else if (event.button == 0) {
            if (mouse_down && mouse_hold.action == RB_UI_CUE)
                control((unsigned)mouse_hold.deck, RB_UI_CUE, 0, 0);
            mouse_down = false;
        } else if (mouse_down && mouse_hold.continuous &&
                   (mouse_hold.action == RB_UI_CHANNEL ? event.dy : event.dx)) {
            mouse_activate(rb_surface_drag(mouse_hold, view.pointer_x, view.pointer_y));
        }
    }
}

static int column(double ms, double first, double span)
{
    return (int)((ms - first) * DJ_DETAIL_BARS / span);
}

typedef struct {
    double first, span, length, loop_start, loop_end;
    size_t beat_start;
} WaveWindow;

static WaveWindow capture_deck(unsigned index)
{
    const RbDeck *d = &deck[index];
    const RbTransport *t = &transport[index];
    RbDeckView *out = &view.decks[index];
    out->mode = (RbPadMode)t->pad_mode;
    out->fx_pad = t->fx_pad;
    out->loop_beats = (float)rb_loop_beats(t->loop_size);
    out->monitor = d->monitor;
    out->quantize = d->quantize;
    out->key_lock = d->key_lock;
    out->synced = t->synced;
    out->channel = (int)d->channel_gain;
    out->filter = d->filter;
    memcpy(out->eq, d->eq, sizeof(out->eq));
    if (!d->file) return (WaveWindow){0};
    out->loaded = true;
    out->playing = d->playing;
    out->looping = d->looping;
    out->loop_available = rb_has_grid(d);
    out->elapsed = (unsigned)rb_deck_seconds(d);
    out->duration = (unsigned)(d->frames / d->rate);
    out->bpm = (float)rb_deck_bpm(d);
    const double speed = d->step * ((double)RB_RATE / RB_ONE) / d->rate;
    out->pitch = (float)((speed - 1) * 100);
    out->pitch_position = limited((int)lround(50 + out->pitch * 50 / t->pitch_range), 100);
    out->level = d->playing ? d->meter / 32768.0f : 0;
    out->progress = (float)((double)d->position / RB_ONE / d->frames);
    const double span = 8000 * speed;
    const double first = rb_deck_seconds(d) * 1000 - span / 2;
    return (WaveWindow){first, span, (double)d->frames / d->rate * 1000,
                        (double)d->loop_start / RB_ONE / d->rate * 1000,
                        (double)d->loop_end / RB_ONE / d->rate * 1000, rb_deck_beat(d, first)};
}

static void project_wave(unsigned index, WaveWindow window)
{
    if (!window.span) return;
    /* Track analysis and cue storage are changed only by the UI thread. */
    const RbDeck *d = &deck[index];
    RbDeckView *out = &view.decks[index];
    memcpy(out->overview, overview[index], sizeof(out->overview));
    DjPerformance *w = &out->detail;
    memset(w, 0, sizeof(*w));
    w->loop_left = w->loop_right = -1;
    const double span = window.span, first = window.first;
    const double end = first + span;
    const double bins_per_ms = d->analysis.detail ? .15 : d->analysis.wave_count / window.length;
    for (unsigned c = 0; c < RB_PAD_COUNT; ++c) {
        const double ms = d->cue[c].time_ms;
        out->cue_set[c] = d->cue[c].set;
        out->cue_marker[c] = d->cue[c].set && ms >= first && ms < end ? column(ms, first, span) : -1;
    }
    if (out->looping) {
        const double start = window.loop_start, stop_ms = window.loop_end;
        if (start < end && stop_ms > first) {
            w->loop_left = start < first ? 0 : column(start, first, span);
            w->loop_right = stop_ms >= end ? DJ_DETAIL_BARS : column(stop_ms, first, span);
        }
    }
    for (size_t i = window.beat_start; i < d->analysis.beat_count && w->beat_count < DJ_BEAT_MARKS; ++i) {
        const RbBeat *beat = &d->analysis.beats[i];
        if (beat->time_ms >= end) break;
        if (beat->time_ms >= first)
            w->beats[w->beat_count++] = (DjBeatMark){column(beat->time_ms, first, span), beat->number == 1};
    }
    for (unsigned i = 0; i < DJ_DETAIL_BARS && d->analysis.wave_count; ++i) {
        const double at = first + (i + .5) * span / DJ_DETAIL_BARS;
        if (at < 0) continue;
        size_t bin = (size_t)(at * bins_per_ms);
        if (bin < d->analysis.wave_count) w->peak[i] = d->analysis.wave[bin] * 8;
    }
}

static void draw(bool use_graphics)
{
    unsigned rows = (unsigned)rb_surface_rows(view.browse);
    unsigned first = (unsigned)view.first_row;
    if (selected < first) first = selected;
    if (selected >= first + rows) first = selected - rows + 1;
    unsigned available = (unsigned)visible_count - first;
    view.first_row = (int)first;
    view.row_count = (int)(available < rows ? available : rows);
    view.total_rows = (int)visible_count;
    view.selected = (int)selected;
    view.selected_track = selected < visible_count;
    view.focused_deck = (int)focused;
    for (int i = 0; i < view.row_count; ++i) {
        unsigned index = first + (unsigned)i;
        const Entry *entry = visible[index];
        RbLibraryRow *row = &view.rows[i];
        snprintf(row->name, sizeof(row->name), "%s", entry_title(entry));
        snprintf(row->artist, sizeof(row->artist), "%s", entry->artist ? entry->artist : "");
        row->index = (int)index;
        row->bpm = entry->bpm;
        row->duration = entry->duration;
    }
    pthread_mutex_lock(&deck_lock);
    view.headphones = phones_ready;
    view.controller_audio = active_card >= 0;
    view.crossfade = fader / 100.0f;
    view.master_volume = (int)volume;
    view.level[0] = mix_peak[0] / 32768.0f;
    view.level[1] = mix_peak[1] / 32768.0f;
    mix_peak[0] = mix_peak[1] = 0;
    WaveWindow windows[2] = {capture_deck(0), capture_deck(1)};
    pthread_mutex_unlock(&deck_lock);
    for (unsigned d = 0; d < 2; ++d) project_wave(d, windows[d]);
    if (!memcmp(&view, &previous, sizeof(view))) return;
    previous = view;
    if (use_graphics) {
        rb_display_draw(&view);
    } else {
        erase();
        printw("%s  |  A %s %02u:%02u  |  B %s %02u:%02u\n", view.folder,
               view.decks[0].playing ? "play" : "stop", view.decks[0].elapsed / 60, view.decks[0].elapsed % 60,
               view.decks[1].playing ? "play" : "stop", view.decks[1].elapsed / 60, view.decks[1].elapsed % 60);
        for (int i = 0; i < view.row_count; ++i)
            printw("%c %s\n", view.rows[i].index == (int)selected ? '>' : ' ', view.rows[i].name);
        printw("\n1/2 Deck  Enter Load  Space Play  y Sync  l Loop  q Quit\n%s", view.message);
        refresh();
    }
}

static bool open_flx4(RbAudio *target, int card)
{
    char pcm[40];
    snprintf(pcm, sizeof(pcm), "plughw:%d,0", card);
    return rb_audio_open_four(target, pcm);
}

static bool switch_output(int card)
{
    RbAudio next = {0};
    if (card >= 0 ? !open_flx4(&next, card) : !rb_audio_open(&next, "default", NULL))
        return false;
    next.underruns = audio.underruns;
    rb_audio_close(&audio);
    audio = next;
    pthread_mutex_lock(&deck_lock);
    active_card = card;
    phones_ready = rb_audio_has_phones(&audio);
    pthread_mutex_unlock(&deck_lock);
    return true;
}

static void *play_audio(void *unused)
{
    (void)unused;
    bool active = false;
    int64_t retry_route_at = 0;
    int16_t master[2 * RB_PERIOD], headphones[2 * RB_PERIOD];
    for (;;) {
        pthread_mutex_lock(&deck_lock);
        bool exit = audio_exit;
        bool playing = deck[0].playing || deck[1].playing;
        int target = requested_card;
        unsigned phones_mix = headphone_mix;
        unsigned lead = (unsigned)view.master_deck;
        if (transport[1 - lead].synced && !transport[1 - lead].jog_until && !transport[1 - lead].jog_touch)
            rb_transport_follow(&deck[1 - lead], &deck[lead]);
        if (!exit && playing)
            rb_mix(deck, master, rb_audio_has_phones(&audio) ? headphones : NULL, RB_PERIOD, fader, volume, mix_peak);
        pthread_mutex_unlock(&deck_lock);
        if (exit) break;
        if (playing) {
            active = true;
            if (phones_mix && rb_audio_has_phones(&audio))
                for (unsigned i = 0; i < 2 * RB_PERIOD; ++i)
                    headphones[i] = (int16_t)((headphones[i] * (int)(100 - phones_mix) +
                                               master[i] * (int)phones_mix) / 100);
            if (rb_audio_write(&audio, master, headphones, RB_PERIOD)) continue;
            if (auto_flx4 && active_card >= 0 && switch_output(-1)) {
                retry_route_at = now_ms() + 2000;
                continue;
            }
            pthread_mutex_lock(&deck_lock);
            audio_failed = true;
            pthread_mutex_unlock(&deck_lock);
            break;
        }
        if (active) rb_audio_idle(&audio);
        active = false;
        if (auto_flx4 && active_card != target && now_ms() >= retry_route_at) {
            if (!switch_output(target)) retry_route_at = now_ms() + 2000;
        }
        nanosleep(&(struct timespec){.tv_nsec = 8000000}, NULL);
    }
    return NULL;
}

static void midi_feedback(int64_t now)
{
    if (!view.midi) return;
    static uint16_t peak[2];
    static int64_t next_meter;
    if (now >= next_meter && !pthread_mutex_trylock(&deck_lock)) {
        for (unsigned i = 0; i < 2; ++i)
            peak[i] = deck[i].playing ? (uint16_t)deck[i].meter : 0;
        pthread_mutex_unlock(&deck_lock);
        next_meter = now + 33;
    }
    RbMidiDeck state[2] = {0};
    for (unsigned i = 0; i < 2; ++i) {
        const RbDeckView *d = &view.decks[i];
        state[i] = (RbMidiDeck){.playing = d->playing, .loaded = d->loaded, .looping = d->looping,
                               .synced = d->synced, .master = view.master_deck == (int)i,
                               .monitor = d->monitor, .peak = peak[i]};
        for (unsigned pad = 0; pad < 8; ++pad)
            if (d->cue_set[pad]) state[i].cues |= (uint8_t)(1u << pad);
    }
    rb_midi_feedback(state, now);
}

static int64_t now_ms(void)
{
    struct timespec time;
    clock_gettime(CLOCK_MONOTONIC, &time);
    return (int64_t)time.tv_sec * 1000 + time.tv_nsec / 1000000;
}

static void expire_transport(int64_t now)
{
    pthread_mutex_lock(&deck_lock);
    for (unsigned i = 0; i < 2; ++i) {
        RbTransport *t = &transport[i];
        rb_transport_expire_cue(&deck[i], t, now);
        if (!t->jog_until || t->jog_until > now) continue;
        t->jog_until = 0;
        deck[i].jog_direction = 0;
        deck[i].step = t->normal_step;
        if (t->jog_touch) deck[i].playing = false;
    }
    pthread_mutex_unlock(&deck_lock);
}

int main(int argc, char **argv)
{
    if (argc == 3 && !strcmp(argv[1], "--inspect")) {
        RbAnalysis analysis = {0};
        if (rb_analysis_load(&analysis, argv[2])) {
            perror(argv[2]);
            return 1;
        }
        char source[PATH_MAX] = {0};
        if (!rb_analysis_source(argv[2], source, sizeof(source))) puts(source);
        printf("%zu beats, %zu %s waveform samples\n", analysis.beat_count, analysis.wave_count,
               analysis.detail ? "detail" : "overview");
        if (analysis.beat_count)
            printf("First beat at %u ms, %.2f BPM\n", analysis.beats[0].time_ms, analysis.beats[0].bpm100 / 100.0);
        for (unsigned i = 0; i < 8; ++i)
            if (analysis.cues[i].set) printf("Cue %c at %u ms\n", 'A' + i, analysis.cues[i].time_ms);
        rb_analysis_free(&analysis);
        return 0;
    }
    bool usb = argc > 1 && !strcmp(argv[1], "--usb");
    if (argc != (usb ? 3 : 2)) {
        fprintf(stderr, "Usage: %s [--usb] MUSIC_DIRECTORY | --inspect ANALYSIS.DAT\n", argv[0]);
        return 2;
    }
    const char *root = argv[usb ? 2 : 1];
    if (!read_library(root, usb)) {
        fprintf(stderr, "No supported tracks in %s\n", root);
        return 1;
    }
    const char *output = getenv("RB_PCM");
    const char *quad = getenv("RB_PCM4");
    const char *phones = getenv("RB_PHONES");
    auto_flx4 = !output && !quad && !phones;
    bool audio_ready = false;
    if (auto_flx4) {
        requested_card = rb_flx4_card();
        if (requested_card >= 0 && open_flx4(&audio, requested_card)) {
            active_card = requested_card;
            audio_ready = true;
        }
    }
    if (!audio_ready)
        audio_ready = quad && *quad ? rb_audio_open_four(&audio, quad) :
                      rb_audio_open(&audio, output ? output : "default", phones);
    if (!audio_ready) {
        fputs("Could not open ALSA output\n", stderr);
        return 1;
    }
    const char *setting = getenv("RB_VOLUME");
    if (setting) volume = (unsigned)limited(atoi(setting), 100);
    setlocale(LC_ALL, "");
    initscr();
    cbreak();
    noecho();
    curs_set(0);
    keypad(stdscr, TRUE);
    nodelay(stdscr, TRUE);
    refresh();
    signal(SIGINT, stop);
    signal(SIGTERM, stop);
    graphical = rb_display_open();
    if (graphical) mouse_fd = dj_mouse_open();
    view.audio = true;
    phones_ready = rb_audio_has_phones(&audio);
    view.midi = rb_midi_open(getenv("RB_MIDI"));
    view.pointer_x = RB_WIDTH / 2;
    view.pointer_y = RB_HEIGHT / 2;
    snprintf(view.folder, sizeof(view.folder), "%s", filename(root));
    snprintf(view.message, sizeof(view.message), "%s", usb ? "Rekordbox USB library" : "Local music library");
    pthread_t playback;
    if (pthread_create(&playback, NULL, play_audio, NULL)) {
        rb_display_close();
        endwin();
        fputs("Could not start audio thread\n", stderr);
        return 1;
    }
    /* On Linux nice is per thread. Keep rendering and library work below playback. */
    errno = 0;
    if (nice(5) == -1 && errno) perror("Setting display priority");
    int64_t display_at = 0, midi_at = 0;
    while (!stopped) {
        for (int i = 0, code; i < 8 && (code = getch()) != ERR; ++i) key(code);
        midi_read();
        if (graphical) mouse_read();
        int64_t now = now_ms();
        expire_transport(now);
        if (now >= midi_at) {
            view.midi = rb_midi_open(getenv("RB_MIDI"));
            if (auto_flx4) {
                int card = rb_flx4_card();
                pthread_mutex_lock(&deck_lock);
                requested_card = card;
                pthread_mutex_unlock(&deck_lock);
            }
            midi_at = now + 2000;
        }
        if (now >= display_at) {
            draw(graphical);
            display_at = now_ms() + 100;
        }
        midi_feedback(now);
        pthread_mutex_lock(&deck_lock);
        bool failed = audio_failed;
        pthread_mutex_unlock(&deck_lock);
        if (failed) break;
        nanosleep(&(struct timespec){.tv_nsec = 12000000}, NULL);
    }
    pthread_mutex_lock(&deck_lock);
    audio_exit = true;
    pthread_mutex_unlock(&deck_lock);
    pthread_join(playback, NULL);
    if (mouse_fd >= 0) close(mouse_fd);
    rb_display_close();
    endwin();
    fprintf(stderr, "ALSA underruns: %u\n", audio.underruns);
    rb_midi_close();
    rb_audio_close(&audio);
    for (unsigned i = 0; i < 2; ++i) rb_deck_close(&deck[i]);
    for (size_t i = 0; i < count; ++i) {
        free(library[i].path);
        free(library[i].analysis);
        free(library[i].title);
        free(library[i].artist);
    }
    free(visible);
    free(library);
    return audio_failed ? 1 : 0;
}
