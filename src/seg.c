/*
 * seg.c
 *
 * Deterministic, seed-driven sound-effect generator with version support.
 * No external libraries required (only libc + libm). ffmpeg optional for MP3.
 *
 * Build:  clang -O2 -o seg seg.c -lm
 * Usage:  ./seg [seed] [options]
 *
 * Options:
 *   -v, --version          Print version (1.0.0) and exit.
 *   -o, --output FILE    Save to MP3 file (requires ffmpeg).
 *   -c, --config FILE    Load config (INI-style) to override parameters.
 *
 * The seed printed to STDOUT fully determines the sound. Same seed -> same sound.
 * No seed -> a random seed is generated and printed.
 *
 * Optional config (INI-style) format:
 *   seed:          Override seed
 *   f0:            Base frequency (Hz)
 *   reverb:        Reverb room size
 *   echo:          Echo parameter (used for delay)
 *   drive:         Distortion drive level
 *
 * All parameters are derived from the seed via a deterministic PRNG, ensuring
 * identical inputs produce identical outputs.
 */

#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <math.h>
#include <stdint.h>
#include <fcntl.h>
#include <ctype.h>
#include <sys/types.h>
#include <sys/stat.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

#define SR       44100
#define DURATION 0.7f
#define N        ((size_t)(SR * DURATION))

/* ---------- deterministic PRNG (xorshift32) ---------- */
typedef struct { uint32_t s; } rng_t;
static uint32_t rng_u32(rng_t *r) {
    uint32_t x = r->s;
    x ^= x << 13; x ^= x >> 17; x ^= x << 5;
    r->s = x;
    return x;
}
static float rng_f(rng_t *r) {
    return (float)(rng_u32(r) >> 1) / (float)(0x7FFFFFFFu);
}
static int rng_range(rng_t *r, int lo, int hi) {
    return lo + (int)(rng_f(r) * (hi - lo + 1));
}
static float rng_frange(rng_t *r, float lo, float hi) {
    return lo + rng_f(r) * (hi - lo);
}

/* ---------- delay line (float, owns its own buffer) ---------- */
typedef struct { float *buf; int size; int pos; } dline;
static int dline_init(dline *d, int size) {
    if (size < 1) size = 1;
    d->buf = (float *)calloc((size_t)size, sizeof(float));
    if (!d->buf) return -1;
    d->size = size; d->pos = 0;
    return 0;
}
static void dline_free(dline *d) { free(d->buf); d->buf = NULL; }
static float dline_read(dline *d, int delay) {
    if (delay >= d->size) delay = d->size - 1;
    if (delay < 1) delay = 1;
    int idx = d->pos - delay;
    if (idx < 0) idx += d->size;
    return d->buf[idx];
}
static void dline_write(dline *d, float v) {
    d->buf[d->pos] = v;
    d->pos++; if (d->pos >= d->size) d->pos = 0;
}

/* ---------- helper: linear interpolation ---------- */
static float lerp(float a, float b, float t) {
    return a + (b - a) * t;
}

/* ---------- waveform generators ---------- */
static float gen_wave(float theta, int wavetype, float fm_ratio, float fm_depth, float fm_phase) {
    if (wavetype == 1) {
        float pw = 0.6f;
        return (fmodf(theta, 2.0f * M_PI) < 2.0f * M_PI * pw) ? 1.0f : -1.0f;
    }
    if (wavetype == 2) {
        float mod = sinf(theta * fm_ratio + fm_phase);
        return sinf(theta + fm_depth * mod);
    }
    if (wavetype == 3) {
        float s = sinf(theta);
        for (int h = 2; h <= 6; h++) s += 0.4f / (float)h * sinf((float)h * theta);
        return s;
    }
    if (wavetype == 4) {
        return 0.0f;
    }
    return sinf(theta);
}

/* ---------- echo (feedback delay) ---------- */
static void fx_echo(float *b, size_t n, float delay_s, float fb, float wet) {
    if (delay_s <= 0 || fb <= 0 || wet <= 0) return;
    int d = (int)(delay_s * SR);
    if (d < 1) d = 1;
    dline l;
    if (dline_init(&l, d) != 0) return;
    for (size_t i = 0; i < n; i++) {
        float out = b[i] + fb * dline_read(&l, d);
        dline_write(&l, out);
        b[i] = b[i] * (1.0f - wet) + out * wet;
    }
    dline_free(&l);
}

/* ---------- reverb (Schroeder) ---------- */
static void fx_reverb(float *b, size_t n, float room, float damp) {
    if (room <= 0) return;
    static const int comb_base[4] = {1116, 1188, 1277, 1356};
    static const int ap_base[2]   = {556, 441};
    float comb_gain = 0.25f;
    dline comb[4]; dline ap[2];
    int csize[4], asize[2];

    for (int i = 0; i < 4; i++) {
        csize[i] = (int)(comb_base[i] * room);
        if (dline_init(&comb[i], csize[i]) != 0) {
            for (int k=0;k<i;k++) dline_free(&comb[k]);
            for (int k=0;k<2;k++) dline_free(&ap[k]);
            return;
        }
    }
    for (int i = 0; i < 2; i++) {
        asize[i] = (int)(ap_base[i] * room);
        if (dline_init(&ap[i], asize[i]) != 0) {
            for (int k=0;k<4;k++) dline_free(&comb[k]);
            for (int k=0;k<i;k++) dline_free(&ap[k]);
            return;
        }
    }

    float comb_fb = 0.80f - 0.15f * damp;
    float ap_fb   = 0.5f;

    float *tmp = (float *)calloc(n, sizeof(float));
    if (!tmp) {
        for (int i=0;i<4;i++) dline_free(&comb[i]);
        for (int i=0;i<2;i++) dline_free(&ap[i]);
        return;
    }
    for (int c = 0; c < 4; c++) {
        for (size_t i = 0; i < n; i++) {
            float y = b[i] + comb_fb * dline_read(&comb[c], csize[c]);
            dline_write(&comb[c], y);
            tmp[i] += y * comb_gain;
        }
    }
    for (size_t i = 0; i < n; i++) b[i] = tmp[i];
    free(tmp);

    for (int a = 0; a < 2; a++) {
        for (size_t i = 0; i < n; i++) {
            float input   = b[i];
            float delayed = dline_read(&ap[a], asize[a]);
            float output  = -ap_fb * input + delayed;
            dline_write(&ap[a], input + ap_fb * output);
            b[i] = output;
        }
    }

    for (int i = 0; i < 4; i++) dline_free(&comb[i]);
    for (int i = 0; i < 2; i++) dline_free(&ap[i]);
}

/* ---------- ADSR envelope ---------- */
static void apply_adsr(float *b, size_t n, float attack_s, float decay_s, float sustain_level, float release_s) {
    int a = (int)(attack_s * SR);
    int d = (int)(decay_s * SR);
    int r_start = (int)((N - 1) * 0.8f);
    for (size_t i = 0; i < n; i++) {
        float env = 1.0f;
        if (i < a) env = (float)i / a;
        else if (i < a + d) env = 1.0f - (float)(i - a) / d;
        else if (i < r_start) env = sustain_level;
        else env = (float)(r_start - i) / (float)(r_start - (int)n);
        if (env < 0) env = 0;
        b[i] *= env;
    }
}

/* ---------- stereo widening ---------- */
static void fx_stereo_widen(float *b, size_t n, float delay_s, float mix) {
    if (delay_s <= 0 || mix <= 0) return;
    int d = (int)(delay_s * SR);
    if (d < 10) d = 10;
    dline l;
    if (dline_init(&l, d) != 0) return;
    for (size_t i = 0; i < n; i++) {
        float delayed = dline_read(&l, d);
        dline_write(&l, b[i]);
        float side = delayed * mix;
        if (i >= d) {
            float mono = b[i - d] * (1.0f - mix);
            b[i] = mono + side;
        }
    }
    dline_free(&l);
}

/* ---------- compressor ---------- */
static void fx_compressor(float *b, size_t n, float amount) {
    if (amount <= 0) return;
    float max = 0.0f;
    for (size_t i = 0; i < n; i++) {
        float a = fabsf(b[i]);
        if (a > max) max = a;
    }
    for (size_t i = 0; i < n; i++) {
        b[i] /= (1.0f + amount * max);
    }
}

/* ---------- soft wave‑shaping distortion ---------- */
static float softclip(float x) {
    if (x > 1.0f) x = 1.0f;
    if (x < -1.0f) x = -1.0f;
    return tanhf(x);
}

/* ---------- config parser ---------- */
static int parse_config(const char *path, int *out_seed, float *params) {
    FILE *f = fopen(path, "r");
    if (!f) return -1;
    char line[128];
    while (fgets(line, sizeof(line), f)) {
        char key[64], val[64];
        if (sscanf(line, "%[^:]: %s", key, val) != 2) continue;
        for (int i = 0; key[i]; i++) key[i] = tolower((unsigned char)key[i]);
        if (strcmp(key, "seed") == 0) *out_seed = atoi(val);
        else if (strcmp(key, "f0") == 0) params[0] = atof(val);
        else if (strcmp(key, "reverb") == 0) params[1] = atof(val);
        else if (strcmp(key, "echo") == 0) params[2] = atof(val);
        else if (strcmp(key, "drive") == 0) params[3] = atof(val);
    }
    fclose(f);
    return 0;
}

/* ---------- main ---------- */
int main(int argc, char **argv) {
    int seed = -1; // -1 means not yet specified
    char *mp3 = NULL;
    char *config = NULL;
    int i = 1;

    /* ----------- parse flags and arguments ----------- */
    while (i < argc) {
        if (strcmp(argv[i], "-v") == 0 || strcmp(argv[i], "--version") == 0) {
            printf("1.0.0\n");
            return 0;
        } else if (strcmp(argv[i], "--output") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "Error: -o requires a filename\n");
                return 1;
            }
            mp3 = argv[++i];
            i++;
        } else if (strcmp(argv[i], "-o") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "Error: -o requires a filename\n");
                return 1;
            }
            mp3 = argv[++i];
            i++;
        } else if (strcmp(argv[i], "--config") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "Error: -c requires a filename\n");
                return 1;
            }
            config = argv[++i];
            i++;
        } else if (strcmp(argv[i], "-c") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "Error: -c requires a filename\n");
                return 1;
            }
            config = argv[++i];
            i++;
        } else {
            /* non‑flag argument – treat as seed */
            seed = atoi(argv[i]);
            i++;
        }
    }

    /* ----------- read seed from stdin if not supplied on command line ----------- */
    if (seed == -1 && !isatty(fileno(stdin))) {
        char line[64];
        if (fgets(line, sizeof(line), stdin)) {
            char *end;
            long val = strtol(line, &end, 10);
            if (end != line) { /* at least some digits consumed */
                seed = (int)val;
            }
            /* if conversion failed, leave seed as -1 to fall back to random */
        }
        /* if fgets fails, leave seed as -1 */
    }

    /* ----------- parse optional config file ----------- */
    float params[4] = {0};
    if (config) {
        if (parse_config(config, &seed, params) == 0) {
            /* seed may have been overridden by config */
        }
    }

    /* ----------- default seed if still unspecified ----------- */
    if (seed == -1) {
        int fd = open("/dev/urandom", O_RDONLY);
        if (fd < 0) { perror("open"); return 1; }
        ssize_t r = read(fd, &seed, sizeof(seed));
        close(fd);
        if (r != (ssize_t)sizeof(seed)) {
            fprintf(stderr, "Random seed generation failed\n");
            return 1;
        }
        /* allow seed to be zero */
    }
    printf("%d\n", seed);
    fflush(stdout);

    rng_t rng; rng.s = (uint32_t)seed;

    /* ----------- derive parameters from seed ----------- */
    float f0        = rng_frange(&rng, 130.0f, 900.0f);
    int   nharm     = rng_range(&rng, 1, 4);
    int   wavetype  = rng_range(&rng, 0, 2);   /* 0 sine, 1 pulse-width, 2 FM */
    float fm_ratio  = rng_frange(&rng, 2.0f, 8.0f);
    float fm_depth  = rng_frange(&rng, 1.0f, 10.0f);
    float fm_phase  = rng_frange(&rng, 0.0f, 2.0f * M_PI);
    float sweep     = rng_f(&rng) < 0.5f ? rng_frange(&rng, -0.6f, 0.6f) : 0.0f;
    float trem      = rng_f(&rng) < 0.6f ? rng_frange(&rng, 0.1f, 0.9f) : 0.0f;
    float trem_rate = rng_frange(&rng, 4.0f, 14.0f);
    float vib       = rng_f(&rng) < 0.5f ? rng_frange(&rng, 2.0f, 14.0f) : 0.0f;
    float vib_depth = rng_frange(&rng, 1.0f, 12.0f);
    float noise     = rng_f(&rng) < 0.5f ? rng_frange(&rng, 0.02f, 0.25f) : 0.0f;
    int   do_echo   = rng_f(&rng) < 0.6f;
    float echo_delay = rng_frange(&rng, 0.06f, 0.32f);
    float echo_fb    = rng_frange(&rng, 0.2f, 0.6f);
    float echo_wet   = rng_frange(&rng, 0.2f, 0.6f);
    int   do_rev    = rng_f(&rng) < 0.7f;
    float room      = rng_frange(&rng, 0.6f, 1.8f);
    float damp      = rng_frange(&rng, 0.0f, 0.7f);
    int   do_dist   = rng_f(&rng) < 0.35f;
    float drive     = rng_frange(&rng, 1.5f, 5.0f);

    /* ----------- apply config overrides ----------- */
    if (config) {
        if (params[0] > 0) f0 = params[0];
        if (params[1] > 0) room = params[1];
        if (params[2] > 0) echo_delay = rng_frange(&rng, params[2] * 0.5f, params[2]);
        if (params[3] > 0) drive = params[3];
    }

    /* ----------- generate raw waveform ----------- */
    float *buf = (float *)calloc(N, sizeof(float));
    if (!buf) { perror("calloc"); return 1; }

    float atk = 0.005f * SR;
    float rel_start = N * 0.8f;
    for (size_t i = 0; i < N; i++) {
        float t = (float)i / (float)SR;
        float pitch = f0 * (1.0f + sweep * (2.0f - sweep) * t);
        float ph = 2.0f * M_PI * pitch * t;

        float vibHz = (vib > 0) ? vib_depth * sinf(2.0f * M_PI * vib * t) : 0.0f;
        float theta = ph + 2.0f * M_PI * vibHz * t;

        float s = 0.0f;
        for (int h = 1; h <= nharm; h++) {
            float amp = 1.0f / ((float)h * 1.5f);
            float a = theta * (float)h;
            s += amp * gen_wave(a, wavetype, fm_ratio, fm_depth, fm_phase);
        }
        if (noise > 0) {
            s += noise * (rng_f(&rng) * 2.0f - 1.0f);
        }

        float env = 1.0f;
        if (i < atk) env = (float)i / atk;
        else if (i > rel_start) env = (float)(N - i) / (float)(N - rel_start);
        if (env < 0) env = 0;

        float tr = 1.0f;
        if (trem > 0) tr = 1.0f - trem * 0.5f + trem * 0.5f * sinf(2.0f * M_PI * trem_rate * t);

        buf[i] = s * env * tr;
    }

    /* ----------- apply effects in order ----------- */
    if (do_echo) fx_echo(buf, N, echo_delay, echo_fb, echo_wet);
    if (do_rev)  fx_reverb(buf, N, room, damp);
    if (do_dist) for (size_t i = 0; i < N; i++) buf[i] = softclip(buf[i] * drive);

    apply_adsr(buf, N, 0.005f, 0.08f, 0.7f, 0.15f);
    fx_stereo_widen(buf, N, 0.015f, 0.3f);
    fx_compressor(buf, N, 0.6f);

    /* ----------- normalize amplitude ----------- */
    float peak = 0.0f;
    for (size_t i = 0; i < N; i++) {
        float a = fabsf(buf[i]);
        if (a > peak) peak = a;
    }
    float g = (peak > 0.999f) ? (0.95f / peak) : 1.0f;
    for (size_t i = 0; i < N; i++) buf[i] *= g;

    /* ----------- write temporary WAV file ----------- */
    char wav[] = "/tmp/sound_effect.wav";
    FILE *f = fopen(wav, "wb");
    if (!f) { perror("fopen"); free(buf); return 1; }

    size_t data_bytes = N * 2;
    uint8_t header[44];
    memcpy(header, "RIFF", 4);
    uint32_t rl = 36 + (uint32_t)data_bytes;
    header[4]=rl&0xFF; header[5]=(rl>>8)&0xFF; header[6]=(rl>>16)&0xFF; header[7]=(rl>>24)&0xFF;
    memcpy(header+8, "WAVE", 4);
    memcpy(header+12, "fmt ", 4);
    header[16]=16; header[17]=0; header[18]=0; header[19]=0;
    header[20]=1; header[21]=0;
    header[22]=1; header[23]=0;
    uint32_t sr32 = SR;
    header[24]=sr32&0xFF; header[25]=(sr32>>8)&0xFF; header[26]=(sr32>>16)&0xFF; header[27]=(sr32>>24)&0xFF;
    uint32_t br = (uint32_t)(SR * 2);
    header[28]=br&0xFF; header[29]=(br>>8)&0xFF; header[30]=(br>>16)&0xFF; header[31]=(br>>24)&0xFF;
    header[32]=2; header[33]=0;
    header[34]=16; header[35]=0;
    memcpy(header+36, "data", 4);
    header[40]=(uint32_t)data_bytes & 0xFF;
    header[41]=(uint32_t)(data_bytes >> 8) & 0xFF;
    header[42]=(uint32_t)(data_bytes >> 16) & 0xFF;
    header[43]=(uint32_t)(data_bytes >> 24) & 0xFF;

    fwrite(header, 1, 44, f);
    for (size_t i = 0; i < N; i++) {
        int16_t s = (int16_t)(buf[i] * 32767.0f);
        fputc(s & 0xFF, f);
        fputc((s >> 8) & 0xFF, f);
    }
    fclose(f);
    free(buf);

    /* ----------- output handling ----------- */
    if (mp3) {
        char cmd[1024];
        snprintf(cmd, sizeof(cmd),
                 "ffmpeg -y -loglevel error -i \"%s\" -codec:a libmp3lame -qscale:a 2 \"%s\"",
                 wav, mp3);
        system(cmd);
        unlink(wav);
    } else {
        char p[1024];
        snprintf(p, sizeof(p), "afplay \"%s\"", wav);
        system(p);
    }
    return 0;
}