# SEG (Sound Effect Generator) — User Guide

A tiny command-line tool that turns a **seed number** into a unique short sound effect. Same seed → same sound, every time. No seed → a random sound (and the seed is shown so you can reproduce it later).

---

## 1. What you need

**Optional:**
- `ffmpeg` – only if you want to save your sound as an `.mp3`. 
    -  Install with Homebrew: `brew install ffmpeg`.

---

## 2. Basic usage

```bash
# Play a random sound (the seed is printed in the Terminal)
./seg

# Play the sound for a specific seed
./seg 12345

# Save a specific seed's sound as an MP3
./seg 12345 -o my-sound.mp3

# Save a random sound as an MP3
./seg -o random-sound.mp3
```

When you run it, the program prints a number (the seed) like:

```
12345
```

That number *is* the sound. Give it to a friend – they'll hear the *exact*
same effect!

---

## 3. Command-line options

| Option            | Meaning                                                                     |
|-------------------|-----------------------------------------------------------------------------|
| `seed` (a number) | Use this exact seed. Omit it to get a random one.                           |
| `-o FILE.mp3`     | Save the sound to `FILE.mp3` instead of playing it.                         |
| `-c config.txt`   | Load a text config to override parameters (a basic key-value pair syntax).  |

You can combine them:

```bash
./seg 777 -o blip.mp3
./seg -c my-config.txt -o custom.mp3
```

---

## 4. What the sound is made of

Each sound is built from ingredients chosen by the seed:

- **Waveform** (sine, pulse, FM, noise)
- **Pitch movement** (glide, vibrato)
- **Tremolo** (rhythmic volume pulses)
- **Noise** (breathy texture)
- **Echo** (delay effect)
- **Reverb** (space effect)
- **Distortion** (gritty edge)
- **Envelope** (fade in/out)

The seed controls *all* choices. Same seed = same sound.

---

## 5. Examples

### Example 1: Save and Reproduce a Sound
```bash
./seg
# Terminal shows: 48213
# (write down 48213)

# Later, replay it:
./seg 48213
```

### Example 2: Build a Sound Library
```bash
./seg 1  -o sfx/coin.mp3
./seg 2  -o sfx/jump.mp3
./seg 3  -o sfx/laser.mp3
```

### Example 3: Use a Text Config (`INI` Format)
Create `calm.txt`:
```
reverb: 1.2
echo: 0.0
drive: 0.5
```
Then:
```bash
./seg -c calm.txt -o ambient.mp3
```
This biases the sound toward a spacious, clean feel.

---

## 6. Tips

- **No sound?** Check volume/mute settings. Uses `afplay`.
- **MP3 errors?** Install `ffmpeg` (`brew install ffmpeg`).
- **Clipping?** Lower distortion via config (`drive: 1.0`).
- **Want longer sounds?** Edit `#define DURATION 0.5f` to `1.0f` in `seg.c`.

---

Enjoy making noises!