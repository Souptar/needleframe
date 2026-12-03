#include "anlz.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

enum { TAG_BYTES = 12, ANALYSIS_MAX_BYTES = 16 * 1024 * 1024 };

static uint16_t read_u16(const uint8_t *bytes)
{
    return (uint16_t)((uint16_t)bytes[0] << 8 | bytes[1]);
}

static uint32_t read_u32(const uint8_t *bytes)
{
    return (uint32_t)read_u16(bytes) << 16 | read_u16(bytes + 2);
}

static int invalid(void)
{
    errno = EINVAL;
    return -1;
}

static int read_bytes(FILE *file, void *dest, size_t count)
{
    if (fread(dest, 1, count, file) == count) return 0;
    if (!ferror(file)) errno = EINVAL;
    return -1;
}

static int read_at(FILE *file, uint32_t offset, void *dest, size_t count)
{
    if (fseek(file, (long)offset, SEEK_SET) != 0) return -1;
    return read_bytes(file, dest, count);
}

static int load_beats(FILE *file, RbAnalysis *analysis, uint32_t offset,
                      uint32_t header, uint32_t size)
{
    if (analysis->beats) return 0;
    if (header < 24) return invalid();
    uint8_t field[4];
    if (read_at(file, offset + 20, field, sizeof(field)) < 0) return -1;
    uint32_t count = read_u32(field);
    if (count > (size - header) / 8) return invalid();
    if (!count) return 0;
    analysis->beats = malloc((size_t)count * sizeof(*analysis->beats));
    if (!analysis->beats) return -1;
    if (fseek(file, (long)(offset + header), SEEK_SET) != 0) return -1;
    uint8_t bytes[128 * 8];
    for (uint32_t first = 0; first < count;) {
        uint32_t batch = count - first < 128 ? count - first : 128;
        if (read_bytes(file, bytes, batch * 8) < 0) return -1;
        for (uint32_t i = 0; i < batch; ++i) {
            const uint8_t *entry = bytes + i * 8;
            RbBeat beat = {.time_ms = read_u32(entry + 4), .bpm100 = read_u16(entry + 2),
                           .number = read_u16(entry)};
            if (first + i && beat.time_ms < analysis->beats[first + i - 1].time_ms)
                return invalid();
            analysis->beats[first + i] = beat;
        }
        first += batch;
    }
    analysis->beat_count = count;
    return 0;
}

static int load_wave(FILE *file, RbAnalysis *analysis, uint32_t offset,
                     uint32_t header, uint32_t size, bool detail)
{
    if (analysis->wave && (analysis->detail || !detail)) return 0;
    if (header < (detail ? 24u : 20u)) return invalid();
    uint8_t fields[8];
    if (read_at(file, offset + 12, fields, sizeof(fields)) < 0) return -1;
    uint32_t count = read_u32(fields + (detail ? 4 : 0));
    if ((detail && read_u32(fields) != 1) || count > size - header) return invalid();
    if (!count) return 0;
    uint8_t *wave = malloc(count);
    if (!wave) return -1;
    if (read_at(file, offset + header, wave, count) < 0) {
        free(wave);
        return -1;
    }
    for (uint32_t i = 0; i < count; ++i) wave[i] &= 31;
    free(analysis->wave);
    analysis->wave = wave;
    analysis->wave_count = count;
    analysis->detail = detail;
    return 0;
}

static int load_cues(FILE *file, RbAnalysis *analysis, uint32_t offset,
                     uint32_t header, uint32_t size, bool extended)
{
    if (header < (extended ? 20u : 24u)) return invalid();
    uint8_t fields[8];
    if (read_at(file, offset + 12, fields, sizeof(fields)) < 0) return -1;
    if (read_u32(fields) != 1) return 0;
    uint16_t count = read_u16(fields + (extended ? 4 : 6));
    uint32_t at = header;
    for (uint16_t i = 0; i < count; ++i) {
        uint8_t entry[40];
        size_t used = extended ? 28 : sizeof(entry);
        if (used > size - at) return invalid();
        if (read_at(file, offset + at, entry, used) < 0) return -1;
        uint32_t length = read_u32(entry + 8);
        uint32_t entry_header = read_u32(entry + 4);
        if (memcmp(entry, extended ? "PCP2" : "PCPT", 4) || length < used ||
            length > size - at || entry_header < TAG_BYTES || entry_header > length)
            return invalid();
        at += length;

        uint32_t hot = read_u32(entry + 12);
        if (hot < 1 || hot > 8) continue;
        RbCue *cue = &analysis->cues[hot - 1];
        if (!extended && (cue->set || read_u32(entry + 16) == 0)) continue;
        uint8_t kind = entry[extended ? 16 : 28];
        if (kind != 1 && kind != 2) continue;
        uint32_t time = read_u32(entry + (extended ? 20 : 32));
        uint32_t end = read_u32(entry + (extended ? 24 : 36));
        if (time == UINT32_MAX) continue;
        bool loop = kind == 2 && end > time && end != UINT32_MAX;
        *cue = (RbCue){.time_ms = time, .loop_end_ms = loop ? end : 0, .set = true, .loop = loop};
    }
    return 0;
}

static int read_container(FILE *file, uint32_t *offset, uint32_t *total)
{
    uint8_t tag[TAG_BYTES];
    if (read_bytes(file, tag, sizeof(tag)) < 0) return -1;
    *offset = read_u32(tag + 4);
    *total = read_u32(tag + 8);
    if (memcmp(tag, "PMAI", 4) || *offset < TAG_BYTES || *offset > *total ||
        *total > ANALYSIS_MAX_BYTES)
        return invalid();
    if (fseek(file, 0, SEEK_END) != 0) return -1;
    long length = ftell(file);
    if (length < 0) return -1;
    if ((unsigned long)length != *total) return invalid();
    return 0;
}

static int read_tag(FILE *file, uint32_t offset, uint32_t total, uint8_t tag[TAG_BYTES],
                    uint32_t *header, uint32_t *size)
{
    if (total - offset < TAG_BYTES) return invalid();
    if (read_at(file, offset, tag, TAG_BYTES) < 0) return -1;
    *header = read_u32(tag + 4);
    *size = read_u32(tag + 8);
    if (*header < TAG_BYTES || *header > *size || *size > total - offset) return invalid();
    return 0;
}

static int load_file(FILE *file, RbAnalysis *analysis)
{
    uint32_t offset, total;
    if (read_container(file, &offset, &total) < 0) return -1;

    while (offset < total) {
        uint8_t tag[TAG_BYTES];
        uint32_t header, size;
        if (read_tag(file, offset, total, tag, &header, &size) < 0) return -1;

        int result = 0;
        if (!memcmp(tag, "PQTZ", 4)) result = load_beats(file, analysis, offset, header, size);
        else if (!memcmp(tag, "PWV3", 4)) result = load_wave(file, analysis, offset, header, size, true);
        else if (!memcmp(tag, "PWAV", 4)) result = load_wave(file, analysis, offset, header, size, false);
        else if (!memcmp(tag, "PCOB", 4)) result = load_cues(file, analysis, offset, header, size, false);
        else if (!memcmp(tag, "PCO2", 4)) result = load_cues(file, analysis, offset, header, size, true);
        if (result < 0) return -1;
        offset += size;
    }
    return 0;
}

static size_t encode_utf8(char *out, size_t capacity, uint32_t code)
{
    size_t width;
    uint8_t prefix;
    if (code < 0x80) { width = 1; prefix = 0; }
    else if (code < 0x800) { width = 2; prefix = 0xc0; }
    else if (code < 0x10000) { width = 3; prefix = 0xe0; }
    else { width = 4; prefix = 0xf0; }
    if (capacity <= width) return 0;
    for (size_t i = width - 1; i > 0; --i) {
        out[i] = (char)(0x80 | (code & 63));
        code >>= 6;
    }
    out[0] = (char)(prefix | code);
    return width;
}

static int load_source(FILE *file, uint32_t offset, uint32_t header, uint32_t size,
                       char *out, size_t capacity)
{
    uint8_t bytes[4];
    if (header < 16) return invalid();
    if (read_at(file, offset + 12, bytes, sizeof(bytes)) < 0) return -1;
    uint32_t remaining = read_u32(bytes);
    if (remaining < 2 || remaining % 2 || remaining > size - header) return invalid();
    if (fseek(file, (long)(offset + header), SEEK_SET) != 0) return -1;
    while (remaining > 0) {
        if (read_bytes(file, bytes, 2) < 0) return -1;
        remaining -= 2;
        uint32_t code = read_u16(bytes);
        if (!code && !remaining) {
            *out = '\0';
            return 0;
        }
        if (!code || (code >= 0xdc00 && code <= 0xdfff)) return invalid();
        if (code >= 0xd800 && code < 0xdc00) {
            if (remaining < 2) return invalid();
            if (read_bytes(file, bytes, 2) < 0) return -1;
            remaining -= 2;
            uint16_t low = read_u16(bytes);
            if (low < 0xdc00 || low > 0xdfff) return invalid();
            code = 0x10000 + ((code - 0xd800) << 10) + (low - 0xdc00);
        }
        size_t used = encode_utf8(out, capacity, code);
        if (!used) {
            errno = ENAMETOOLONG;
            return -1;
        }
        out += used;
        capacity -= used;
    }
    return invalid();
}

static int find_source(FILE *file, char *out, size_t capacity)
{
    uint32_t offset, total;
    if (read_container(file, &offset, &total) < 0) return -1;
    while (offset < total) {
        uint8_t tag[TAG_BYTES];
        uint32_t header, size;
        if (read_tag(file, offset, total, tag, &header, &size) < 0) return -1;
        if (!memcmp(tag, "PPTH", 4)) return load_source(file, offset, header, size, out, capacity);
        offset += size;
    }
    errno = ENOENT;
    return -1;
}

int rb_analysis_source(const char *path, char *out, size_t capacity)
{
    if (!capacity) {
        errno = ENAMETOOLONG;
        return -1;
    }
    *out = '\0';
    FILE *file = fopen(path, "rb");
    if (!file) return -1;
    int result = find_source(file, out, capacity);
    int saved = errno;
    fclose(file);
    if (result < 0) {
        *out = '\0';
        errno = saved;
    }
    return result;
}

static FILE *open_companion(const char *path)
{
    size_t length = strlen(path);
    const char *extension = length >= 4 ? path + length - 4 : "";
    const bool dat = strcasecmp(extension, ".dat") == 0;
    if (!dat && strcasecmp(extension, ".ext") != 0) {
        errno = ENOENT;
        return NULL;
    }
    char *other = malloc(length + 1);
    if (!other) return NULL;
    memcpy(other, path, length - 3);
    memcpy(other + length - 3, dat ? "EXT" : "DAT", 4);
    FILE *file = fopen(other, "rb");
    if (!file && errno == ENOENT) {
        memcpy(other + length - 3, dat ? "ext" : "dat", 4);
        file = fopen(other, "rb");
    }
    free(other);
    return file;
}

float rb_analysis_first_bpm(const char *path)
{
    if (!path) return 0;
    FILE *file = fopen(path, "rb");
    if (!file) return 0;
    uint32_t offset, total;
    float bpm = 0;
    if (read_container(file, &offset, &total) == 0) {
        while (offset < total) {
            uint8_t tag[TAG_BYTES];
            uint32_t header, size;
            if (read_tag(file, offset, total, tag, &header, &size) < 0) break;
            if (!memcmp(tag, "PQTZ", 4) && header >= 24 && size - header >= 8) {
                uint8_t count[4], beat[8];
                if (!read_at(file, offset + 20, count, sizeof(count)) &&
                    read_u32(count) && !read_at(file, offset + header, beat, sizeof(beat)))
                    bpm = read_u16(beat + 2) / 100.0f;
                break;
            }
            offset += size;
        }
    }
    fclose(file);
    return bpm;
}

int rb_analysis_load(RbAnalysis *out, const char *path)
{
    RbAnalysis analysis = {0};
    FILE *file = fopen(path, "rb");
    if (!file) return -1;
    int result = load_file(file, &analysis);
    fclose(file);
    if (result == 0) {
        file = open_companion(path);
        if (file) {
            result = load_file(file, &analysis);
            fclose(file);
        } else if (errno != ENOENT) {
            result = -1;
        }
    }
    if (result < 0) {
        rb_analysis_free(&analysis);
        return -1;
    }
    rb_analysis_free(out);
    *out = analysis;
    return 0;
}

void rb_analysis_free(RbAnalysis *analysis)
{
    free(analysis->beats);
    free(analysis->wave);
    *analysis = (RbAnalysis){0};
}
