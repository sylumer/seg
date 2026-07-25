# Developer Notes — `seg.c`

These notes describe the internal design, parameter derivation, and extension
points of the seed-driven sound-effect generator. They are intended for anyone
modifying or maintaining the source.

---

## 1. Build & Run

```bash
clang -O2 -o seg seg.c -lm
./seg [seed] [options]
```

Options:
  -v, --version          Print version (1.0.0) and exit.
  -o, --output FILE    Save to MP3 file (requires ffmpeg).
  -c, --config FILE    Load config (INI-style) to override parameters.
  Also, seed can be piped via stdin (e.g., `echo 12345 | ./seg`).

- `-lm` links the math library (required for `sinf`, `tanhf`, etc.).
- `ffmpeg` is **only** needed when `-o <file>.mp3` is used. Without it the
  program generates a temporary WAV in `/tmp` and plays it via `afplay`.
- No other third-party libraries are required — the DSP (echo, reverb, ADSR,
  stereo widener, compressor, distortion) is all hand-rolled in standard C.

---

## 2. Determinism Model

The entire sound is a pure function of the **seed**:

1. If no seed is passed (via argument or stdin), a 32-bit random seed is read from `/dev/urandom`.
2. The seed is printed to **STDOUT** (so the user can reproduce the sound).
3. All parameters are derived from the seed through a single xorshift32 PRNG
   (`rng_t`). Same seed → identical PRNG sequence → identical sound.

> **Important:** any new parameter you add MUST be drawn from the same PRNG
> stream and in a fixed order, otherwise the determinism contract breaks.

---

## 3. Parameter Derivation (seed → sound)

| Parameter        | Source (rng call order)          | Range / values                       |
|------------------|----------------------------------|--------------------------------------|
| `f0`             | `rng_frange(130, 900)`           | base frequency, Hz                   |
| `nharm`          | `rng_range(1, 4)`                | number of harmonics                  |
| `wavetype`       | `rng_range(0, 2)`                | 0 sine, 1 pulse-width, 2 FM          |
| `fm_ratio`       | `rng_frange(2, 8)`               | FM modulator ratio                   |
| `fm_depth`       | `rng_frange(1, 10)`              | FM modulation depth                  |
| `fm_phase`       | `rng_frange(0, 2π)`              | FM modulator phase                   |
| `sweep`          | 50% chance `rng_frange(-0.6,0.6)`| exponential pitch sweep amount       |
| `trem`           | 60% chance `rng_frange(0.1,0.9)` | tremolo depth                        |
| `trem_rate`      | `rng_frange(4, 14)`              | tremolo rate, Hz                     |
| `vib`            | 50% chance `rng_frange(2, 14)`   | vibrato rate, Hz                     |
| `vib_depth`      | `rng_frange(1, 12)`              | vibrato depth, cents-ish             |
| `noise`          | 50% chance `rng_frange(0.02,0.25)`| white-noise mix                     |
| `do_echo`        | 60% chance                       | echo on/off                          |
| `echo_delay/fb/wet`| `rng_frange(...)`              | echo params                          |
| `do_rev`         | 70% chance                       | reverb on/off                        |
| `room` / `damp`  | `rng_frange(...)`                | Schroeder reverb size / damping      |
| `do_dist`        | 35% chance                       | distortion on/off                    |
| `drive`          | `rng_frange(1.5, 5)`             | distortion drive                     |

---

## 4. Signal Chain

```
seed ──► rng ──► params
                 │
                 ▼
   [oscillator]  sine / pulse-width / FM  (+ harmonics, noise, vibrato, sweep)
                 │
                 ▼
   [tremolo]  amplitude modulation
                 │
                 ▼
   [echo]     feedback delay (optional)
                 │
                 ▼
   [reverb]   Schroeder (4 combs + 2 allpass) (optional)
                 │
                 ▼
   [distort]  soft clip (tanhf) (optional)
                 │
                 ▼
   [ADSR]     attack/decay/sustain/release shaping
                 │
                 ▼
   [stereo widen] short delay on side (mono buffer, pseudo-stereo)
                 │
                 ▼
   [compressor] peak reduction
                 │
                 ▼
   [normalize] scale to 0.95 peak
                 │
                 ▼
   WAV (16-bit PCM) ──► afplay  OR  ──► ffmpeg ──► MP3
```

---

## 5. Key Implementation Notes

### 5.1 Delay lines
Every delay effect owns its **own** `float` buffer via `dline_init`. The
previous segfaults were caused by sharing one buffer across multiple lines and
by writing past its end. Current code allocates per-line and frees on exit.

`dline_read` clamps `delay` to `[1, size-1]` so an out-of-range value can never
index outside the allocated buffer.

### 5.2 Numerical stability
- All processing is in `float`, range roughly `[-1, 1]`.
- `softclip()` uses `tanhf` — bounded, never overflows.
- Final `normalize` scales the whole buffer so peak ≤ 0.95, preventing 16-bit
  integer overflow on write.
- The compressor divides by `(1 + amount * max)` — `max` is measured first, so
  the result is always ≤ 1.

### 5.3 Envelope
A simple 4-stage ADSR is applied after the effects. Attack and release are
linear; you can switch to exponential ramps if you want softer attacks.

### 5.4 Pseudo-stereo
`fx_stereo_widen` does **not** produce a true stereo file (the WAV writer is
mono). It widens the *perceived* image by mixing in a short delayed copy. If
you want real stereo, change the WAV header to 2 channels and interleave L/R.

---

## 5. Config Override (`-c`)

A minimal line-based parser reads `key: value` pairs:

```
seed: 12345
f0: 440
reverb: 1.2
echo: 0.2
drive: 3.0
```

Only a few keys are wired up (see `parse_config`). To add more, extend the
`if/else` chain and the `params[]` array. The parser is intentionally naive —
it lower-cases keys and expects numeric values.

---

## 6. Extension Checklist

When adding a new effect:

1. Add a `fx_*` function that operates **in place** on `float *buf, size_t n`.
2. Draw any new parameters from `rng` **before** the synthesis loop, in a fixed
   position (to preserve determinism).
3. Decide deterministically whether to enable it (probability draw) or let
   config override it.
4. Insert the call at the right point in the signal chain (§4).
5. Keep buffers owned per-effect; free them.
6. Re-run the segfault smoke test (§8).

---

## 7. Smoke Test

```bash
# Build
clang -O2 -o seg seg.c -lm

# Run 20 random seeds — should never crash, always print a seed
for i in $(seq 1 20); do ./seg >/dev/null || echo "CRASH on run $i"; done

# Reproducibility
A=$(./seg 12345); B=$(./seg 12345)
[ "$A" = "$B" ] && echo "deterministic OK"

# Version
./seg --version  # should print 1.0.0

# Stdin seed
echo 54321 | ./seg  # should print 54321 and play the sound for seed 54321
```

If `ffmpeg` is installed, also verify MP3 export:

```bash
./seg 12345 -o test.mp3 && ls -l test.mp3
```

---

## Annex A: Config File Keys — Full Reference

Detail behind the summary in §5, covering every key `parse_config()`
recognises, its parsing, and its effective range once applied.

| Key (case-insensitive) | Parsed as | Overrides | Accepted / effective range | Notes |
|---|---|---|---|---|
| `seed` | `atoi(val)` → `int` | Sound seed | Full 32-bit signed range: `-2147483648` to `2147483647` | Same `-1` sentinel quirk as the CLI seed — a config value of `-1` is indistinguishable from "unspecified" and falls through to a random seed. Config parsing runs *after* CLI parsing, so this key overwrites a CLI-supplied seed. |
| `f0` | `atof(val)` → `float` | Base oscillator frequency `f0` (normally randomized 130–900 Hz) | Any value `> 0` is applied verbatim, no upper bound and no clamping | `if (params[0] > 0) f0 = params[0];`. Zero, negative, or non-numeric (`atof` → `0`) values are silently ignored, keeping the RNG-derived value. |
| `reverb` | `atof(val)` → `float` | Reverb `room` size (normally randomized 0.6–1.8) | Any value `> 0` accepted, no clamp | `if (params[1] > 0) room = params[1];`. Only audible if `do_rev` was already true (70% chance from the RNG) — this key cannot force reverb on. |
| `echo` | `atof(val)` → `float` | Echo delay time (normally randomized 0.06–0.32s) | Any value `> 0`; used as the *upper bound* of a re-randomized range `[value×0.5, value]` | `echo_delay = rng_frange(&rng, params[2]*0.5f, params[2]);` — doesn't set delay exactly, re-rolls within half the given value. Also gated by `do_echo` (60% RNG chance). |
| `drive` | `atof(val)` → `float` | Distortion `drive` amount (normally randomized 1.5–5.0) | Any value `> 0`, no clamp | `if (params[3] > 0) drive = params[3];`. Only audible if `do_dist` was already true (35% RNG chance) — this key cannot force distortion on. |

Parser format constraints (independent of key values):

- Each line must match `key: value` (colon + single space) — `sscanf(line, "%[^:]: %s", key, val)`.
- `key`/`val` buffers are 64/63 usable chars; `%s` has no width limit in the
  format string, so an oversized `val` token is a stack buffer overflow risk,
  not just a truncation.
- `val` is read with `%s`, so it stops at the first whitespace — no
  quoted/spaced values.
- Unrecognised keys are silently ignored.
- `fgets` reads in 127-byte chunks (`char line[128]`); a line longer than that
  can split across two reads and misparse.