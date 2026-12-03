#define _POSIX_C_SOURCE 200809L

#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <sndfile.h>

enum {
    WAVE_HZ = 150,
    ONSET_HZ = 50,
    ONSET_MAX = 120 * ONSET_HZ,
    MIN_LAG = 17,
    MAX_LAG = 43,
    MAX_WAVE = 16 * 1024 * 1024 - 52,
};

typedef struct {
    uint8_t *wave;
    uint32_t count;
    float onset[ONSET_MAX];
    unsigned envelope_count;
    double duration_ms, beat_ms, first_ms;
} Analysis;

static unsigned magnitude(int sample)
{
    return (unsigned)(sample < 0 ? -sample : sample);
}

static bool scan_audio(SNDFILE *source, const SF_INFO *format, Analysis *analysis)
{
    if (format->frames <= 0 || format->samplerate < 8000 || format->samplerate > 192000 ||
        (format->channels != 1 && format->channels != 2)) {
        errno = EINVAL;
        return false;
    }
    unsigned rate = (unsigned)format->samplerate;
    uint64_t frames = (uint64_t)format->frames;
    if (frames > (uint64_t)MAX_WAVE * rate / WAVE_HZ) {
        errno = EFBIG;
        return false;
    }
    uint32_t capacity = (uint32_t)((frames * WAVE_HZ + rate - 1) / rate);
    analysis->wave = malloc(capacity);
    if (!analysis->wave) return false;

    short samples[4096];
    unsigned peak = 0, rhythm_peak = 0, phase = 0;
    int low_pass = 0;
    uint64_t received = 0;
    while (received < frames) {
        sf_count_t request = frames - received < 2048 ? (sf_count_t)(frames - received) : 2048;
        sf_count_t count = sf_readf_short(source, samples, request);
        if (count != request) {
            errno = EIO;
            return false;
        }
        received += (uint64_t)count;
        for (sf_count_t i = 0; i < count; ++i) {
            int left = samples[i * format->channels];
            int right = format->channels == 2 ? samples[2 * i + 1] : left;
            unsigned amplitude = magnitude(left);
            if (magnitude(right) > amplitude) amplitude = magnitude(right);
            if (amplitude > peak) peak = amplitude;
            if (analysis->envelope_count < ONSET_MAX) {
                low_pass += ((left + right) / 2 - low_pass) / 64;
                unsigned rhythm = magnitude(low_pass) + amplitude / 4;
                if (rhythm > rhythm_peak) rhythm_peak = rhythm;
            }
            phase += WAVE_HZ;
            if (phase < rate) continue;
            phase -= rate;
            analysis->wave[analysis->count++] = (uint8_t)((peak * 31 + 16384) / 32768);
            peak = 0;
            if (analysis->envelope_count < ONSET_MAX && analysis->count % 3 == 0) {
                analysis->onset[analysis->envelope_count++] = (float)rhythm_peak;
                rhythm_peak = 0;
            }
        }
    }
    if (phase) analysis->wave[analysis->count++] = (uint8_t)((peak * 31 + 16384) / 32768);
    analysis->duration_ms = (double)frames * 1000 / rate;
    return true;
}

static float autocorrelation(const float *signal, unsigned count, unsigned lag)
{
    float product = 0, earlier = 0, later = 0;
    for (unsigned i = lag; i < count; ++i) {
        float a = signal[i - lag], b = signal[i];
        product += a * b;
        earlier += a * a;
        later += b * b;
    }
    return earlier > 0 && later > 0 ? product / sqrtf(earlier * later) : 0;
}

static unsigned correlation_peak(const float *ac, unsigned expected)
{
    unsigned peak = expected;
    if (ac[expected - 1] > ac[peak]) peak = expected - 1;
    if (ac[expected + 1] > ac[peak]) peak = expected + 1;
    return peak;
}

static double correlation_center(const float *ac, unsigned peak)
{
    double weight = ac[peak - 1] + ac[peak] + ac[peak + 1];
    return weight > 0 ? peak + (ac[peak + 1] - ac[peak - 1]) / weight : peak;
}

static void estimate_grid(Analysis *analysis)
{
    unsigned count = analysis->envelope_count;
    if (count < 8 * ONSET_HZ) return;
    float *signal = analysis->onset;
    float previous = signal[0], average = previous, top = 0;
    signal[0] = 0;
    for (unsigned i = 1; i < count; ++i) {
        float level = signal[i];
        float onset = fmaxf(0, level - fmaxf(previous, average));
        average += (level - average) * .16f;
        previous = level;
        signal[i] = onset;
        if (onset > top) top = onset;
    }
    float cutoff = fmaxf(32, top * .075f);
    unsigned peaks = 0;
    for (unsigned i = 1; i + 1 < count; ++i)
        if (signal[i] >= cutoff && signal[i] > signal[i - 1] && signal[i] >= signal[i + 1]) ++peaks;
    if (peaks < 8) return;

    float ac[3 * (MAX_LAG + 2) + 1] = {0};
    for (unsigned i = MIN_LAG - 1; i < sizeof(ac) / sizeof(*ac); ++i)
        ac[i] = autocorrelation(signal, count, i);
    float scores[MAX_LAG + 2] = {0};
    unsigned best = MIN_LAG;
    for (unsigned i = MIN_LAG - 1; i <= MAX_LAG + 1; ++i) {
        float second = ac[correlation_peak(ac, 2 * i)];
        float third = ac[correlation_peak(ac, 3 * i)];
        scores[i] = .65f * ac[i] + .23f * second + .12f * third;
        if (i >= MIN_LAG && i <= MAX_LAG && scores[i] > scores[best]) best = i;
    }
    if (scores[best] < .33f) return;
    if (best >= 2 * MIN_LAG) {
        unsigned half = correlation_peak(ac, (best + 1) / 2);
        if (half >= MIN_LAG && ac[half] >= .9f * ac[best] && scores[half] >= .8f * scores[best])
            best = half;
    }
    double interval = correlation_center(ac, best);
    double refined = interval, weight = 1;
    for (unsigned repeat = 2; repeat <= 3; ++repeat) {
        unsigned peak = correlation_peak(ac, (unsigned)round(repeat * interval));
        if (ac[peak] < .5f * ac[best]) continue;
        refined += correlation_center(ac, peak);
        weight += repeat;
    }
    interval = refined / weight;

    double phase_bins[MAX_LAG + 2] = {0};
    unsigned bins = (unsigned)round(interval);
    unsigned start = 1;
    while (start < count && signal[start] < cutoff) ++start;
    for (unsigned i = start; i < start + 15 * ONSET_HZ && i < count; ++i) {
        unsigned bin = (unsigned)round(fmod(i + .5, interval) * bins / interval) % bins;
        phase_bins[bin] += signal[i];
    }
    unsigned phase = 0;
    for (unsigned i = 1; i < bins; ++i)
        if (phase_bins[i] > phase_bins[phase]) phase = i;
    analysis->beat_ms = interval * 1000 / ONSET_HZ;
    analysis->first_ms = phase * analysis->beat_ms / bins;
}

static void put_u16(FILE *file, unsigned value)
{
    fputc((int)((value >> 8) & 255), file);
    fputc((int)(value & 255), file);
}

static void put_u32(FILE *file, uint32_t value)
{
    put_u16(file, value >> 16);
    put_u16(file, value & 65535);
}

static void put_header(FILE *file, const char tag[4], uint32_t header, uint32_t size)
{
    fwrite(tag, 1, 4, file);
    put_u32(file, header);
    put_u32(file, size);
}

static void write_grid(FILE *file, const Analysis *analysis)
{
    uint32_t count = analysis->beat_ms > 0
        ? (uint32_t)ceil((analysis->duration_ms - analysis->first_ms) / analysis->beat_ms) : 0;
    put_header(file, "PMAI", 28, 52 + 8 * count);
    for (int i = 0; i < 4; ++i) put_u32(file, 0);
    put_header(file, "PQTZ", 24, 24 + 8 * count);
    put_u32(file, 0);
    put_u32(file, 0x80000);
    put_u32(file, count);
    if (!count) return;
    unsigned tempo = (unsigned)lround(6000000 / analysis->beat_ms);
    for (uint32_t i = 0; i < count; ++i) {
        put_u16(file, i % 4 + 1);
        put_u16(file, tempo);
        put_u32(file, (uint32_t)lround(analysis->first_ms + i * analysis->beat_ms));
    }
}

static void write_wave(FILE *file, const Analysis *analysis)
{
    put_header(file, "PMAI", 28, 52 + analysis->count);
    for (int i = 0; i < 4; ++i) put_u32(file, 0);
    put_header(file, "PWV3", 24, 24 + analysis->count);
    put_u32(file, 1);
    put_u32(file, analysis->count);
    put_u32(file, 0x960000);
    fwrite(analysis->wave, 1, analysis->count, file);
}

static FILE *create_output(const char *path)
{
    int fd = open(path, O_WRONLY | O_CREAT | O_EXCL, 0600);
    if (fd < 0) return NULL;
    FILE *file = fdopen(fd, "wb");
    if (!file) {
        int saved = errno;
        close(fd);
        unlink(path);
        errno = saved;
    }
    return file;
}

static bool write_pair(const char *dat, const char *ext, const Analysis *analysis)
{
    FILE *grid = create_output(dat);
    if (!grid) return false;
    FILE *wave = create_output(ext);
    if (!wave) {
        int saved = errno;
        fclose(grid);
        unlink(dat);
        errno = saved;
        return false;
    }
    write_grid(grid, analysis);
    write_wave(wave, analysis);
    bool ok = !ferror(grid) && !ferror(wave);
    if (fclose(grid) == EOF) ok = false;
    if (fclose(wave) == EOF) ok = false;
    if (!ok) {
        unlink(dat);
        unlink(ext);
        errno = EIO;
    }
    return ok;
}

int main(int argc, char **argv)
{
    if (argc != 4) {
        fprintf(stderr, "Usage: %s AUDIO_FILE OUTPUT.DAT OUTPUT.EXT\n", argv[0]);
        return 2;
    }
    SF_INFO format = {0};
    SNDFILE *source = sf_open(argv[1], SFM_READ, &format);
    if (!source) {
        fprintf(stderr, "%s: %s\n", argv[1], sf_strerror(NULL));
        return 1;
    }
    Analysis analysis = {0};
    bool scanned = scan_audio(source, &format, &analysis);
    if (!scanned) perror(argv[1]);
    sf_close(source);
    if (!scanned) {
        free(analysis.wave);
        return 1;
    }
    estimate_grid(&analysis);
    bool written = write_pair(argv[2], argv[3], &analysis);
    free(analysis.wave);
    if (!written) {
        perror("Analysis output");
        return 1;
    }
    if (analysis.beat_ms > 0)
        printf("%s: estimated %.2f BPM, %u waveform bins\n", argv[1], 60000 / analysis.beat_ms,
               analysis.count);
    else
        printf("%s: %u waveform bins, no reliable tempo estimate\n", argv[1], analysis.count);
    return 0;
}
