#define _XOPEN_SOURCE 700
#include "cues.h"

#include <errno.h>
#include <inttypes.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static bool state_path(char *out, size_t capacity, const char *track, bool create)
{
    char folder[PATH_MAX];
    const char *state = getenv("XDG_STATE_HOME");
    const char *home = getenv("HOME");
    if ((!state || !*state) && (!home || !*home)) return false;
    int length = state && *state ? snprintf(folder, sizeof(folder), "%s", state) :
                                  snprintf(folder, sizeof(folder), "%s/.local/state", home);
    if (length <= 0 || (size_t)length + sizeof("/rb-pi") > sizeof(folder)) return false;
    if (create) {
        char *start = folder[0] == '/' ? folder + 1 : folder;
        for (char *sep = start; *sep; ++sep) {
            if (*sep != '/') continue;
            *sep = '\0';
            bool ok = !mkdir(folder, 0700) || errno == EEXIST;
            *sep = '/';
            if (!ok) return false;
        }
        if (mkdir(folder, 0700) && errno != EEXIST) return false;
    }
    strcat(folder, "/rb-pi");
    if (create && mkdir(folder, 0700) && errno != EEXIST) return false;
    char resolved[PATH_MAX];
    const char *path = realpath(track, resolved) ? resolved : track;
    uint64_t hash = UINT64_C(14695981039346656037);
    for (; *path; ++path) hash = (hash ^ (unsigned char)*path) * UINT64_C(1099511628211);
    length = snprintf(out, capacity, "%s/%016" PRIx64 ".cues", folder, hash);
    return length > 0 && (size_t)length < capacity;
}

bool rb_cues_read(const char *track, RbDeck *d, RbTransport *t)
{
    char path[PATH_MAX];
    if (!d->file || !state_path(path, sizeof(path), track, false)) return false;
    FILE *file = fopen(path, "r");
    if (!file) return false;
    char version[32];
    RbCue points[16] = {0};
    bool valid = fgets(version, sizeof(version), file) && !strcmp(version, "rb-pi cues 1\n");
    const double duration_ms = (double)d->frames / d->rate * 1000;
    for (unsigned i = 0; valid && i < 16; ++i) {
        unsigned set, loop;
        uint32_t start, end;
        valid = fscanf(file, "%u %" SCNu32 " %u %" SCNu32, &set, &start, &loop, &end) == 4 &&
                set <= 1 && loop <= 1 && (!set || start < duration_ms) &&
                (!loop || (end > start && end <= duration_ms));
        if (valid) points[i] = (RbCue){.set = set, .time_ms = start, .loop = loop, .loop_end_ms = end};
    }
    fclose(file);
    if (!valid) return false;
    memcpy(d->cue, points, sizeof(d->cue));
    memcpy(t->memory, points + 8, sizeof(t->memory));
    return true;
}

bool rb_cues_write(const char *track, const RbCue hot[8], const RbCue memory[8])
{
    char path[PATH_MAX], temporary[PATH_MAX];
    if (!state_path(path, sizeof(path), track, true)) return false;
    if (snprintf(temporary, sizeof(temporary), "%s.XXXXXX", path) >= (int)sizeof(temporary)) return false;
    int fd = mkstemp(temporary);
    if (fd < 0) return false;
    FILE *file = fdopen(fd, "w");
    if (!file) {
        close(fd);
        unlink(temporary);
        return false;
    }
    bool ok = fprintf(file, "rb-pi cues 1\n") > 0;
    for (unsigned i = 0; ok && i < 16; ++i) {
        const RbCue *point = i < 8 ? &hot[i] : &memory[i - 8];
        ok = fprintf(file, "%u %" PRIu32 " %u %" PRIu32 "\n", (unsigned)point->set, point->time_ms,
                     (unsigned)point->loop, point->loop_end_ms) > 0;
    }
    if (fclose(file)) ok = false;
    if (ok && !rename(temporary, path)) return true;
    unlink(temporary);
    return false;
}
