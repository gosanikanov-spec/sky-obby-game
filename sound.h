// Sound: every effect and the ambience are synthesized at startup, so the game ships no audio files.
#pragma once
#include "raylib.h"
#include <cmath>
#include <cstdlib>
#include <vector>

namespace sfx {

enum Id { STEP, JUMP, LAND, BOUNCE, DEATH, SPLASH, CHECKPOINT, GOAL, COUNT };

static const int RATE = 44100;
static const int VOICES = 4;   // copies of each sound, so they can overlap
static bool ready = false;
static Sound bank[COUNT][VOICES];
static int nextVoice[COUNT];
static AudioStream ambient;
static std::vector<float> lavaLoop, windLoop;
static size_t loopPos = 0;
static float lavaGain = 0, windGain = 0;

static unsigned rngState = 12345;
static float Noise() { rngState = rngState * 1664525u + 1013904223u; return (rngState >> 8) / 8388608.0f - 1.0f; }
static float Env(float t, float attack, float decay) { return (t < attack ? t / attack : 1.0f) * expf(-t * decay); }

static Sound MakeSound(const std::vector<float>& s) {
    Wave w = {};
    w.frameCount = (unsigned)s.size();
    w.sampleRate = RATE;
    w.sampleSize = 16;
    w.channels = 1;
    short* d = (short*)MemAlloc((unsigned)(s.size() * sizeof(short)));
    for (size_t i = 0; i < s.size(); i++) d[i] = (short)(fmaxf(-1.0f, fminf(1.0f, s[i])) * 32000);
    w.data = d;
    Sound snd = LoadSoundFromWave(w);
    UnloadWave(w);
    return snd;
}

// A struck bell: a fundamental and two quieter, slightly out-of-tune partials.
static void Bell(std::vector<float>& s, float start, float freq, float amp, float decay) {
    for (size_t i = (size_t)(start * RATE); i < s.size(); i++) {
        float t = i / (float)RATE - start, e = Env(t, 0.004f, decay);
        s[i] += amp * e * (sinf(2 * PI * freq * t) + 0.35f * sinf(2 * PI * freq * 2.01f * t) * expf(-t * 3) + 0.18f * sinf(2 * PI * freq * 3.98f * t) * expf(-t * 6));
    }
}

static std::vector<float> Synth(Id id) {
    float len[COUNT] = {0.09f, 0.22f, 0.3f, 0.5f, 0.7f, 1.3f, 1.1f, 2.4f};
    std::vector<float> s((size_t)(len[id] * RATE), 0.0f);
    float lp = 0, lp2 = 0, ph = 0;
    for (size_t i = 0; i < s.size(); i++) {
        float t = i / (float)RATE, n = Noise(), v = 0;
        switch (id) {
            case STEP:   // a soft scuff and a low tap
                lp += (n - lp) * 0.18f;
                v = lp * Env(t, 0.002f, 45) * 0.9f + sinf(2 * PI * 110 * t) * Env(t, 0.001f, 60) * 0.35f;
                break;
            case JUMP:   // a quick upward whoosh
                ph += 2 * PI * (200 + 900 * t) / RATE;
                lp += (n - lp) * 0.08f;
                v = sinf(ph) * Env(t, 0.006f, 18) * 0.18f + (n - lp) * Env(t, 0.01f, 14) * 0.22f;
                break;
            case LAND:   // a heavy thud
                ph += 2 * PI * (75 - 30 * t) / RATE;
                lp += (n - lp) * 0.05f;
                v = sinf(ph) * Env(t, 0.002f, 14) * 0.75f + lp * Env(t, 0.001f, 22) * 1.4f;
                break;
            case BOUNCE: {   // a springy boing
                float f = 160 + 650 * (1 - expf(-t * 9)) + sinf(t * 2 * PI * 17) * 40 * expf(-t * 4);
                ph += 2 * PI * f / RATE;
                v = (sinf(ph) + 0.3f * sinf(ph * 2)) * Env(t, 0.003f, 6) * 0.4f;
                break;
            }
            case DEATH: {   // a crunchy pop falling away
                ph += 2 * PI * (420 * expf(-t * 4) + 60) / RATE;
                lp += (n - lp) * 0.3f;
                float sq = sinf(ph) > 0 ? 1.0f : -1.0f;
                v = sq * Env(t, 0.002f, 7) * 0.16f + lp * Env(t, 0.001f, 16) * 0.8f;
                break;
            }
            case SPLASH: {   // a deep whoomp, then hissing and crackling
                lp += (n - lp) * 0.04f;
                lp2 += (n - lp2) * 0.5f;
                float crackle = (Noise() > 0.985f ? Noise() * 2.5f : 0.0f) * expf(-t * 2.5f);
                ph += 2 * PI * (90 - 40 * t) / RATE;
                v = lp * Env(t, 0.004f, 5) * 2.2f + (n - lp2) * Env(t, 0.05f, 2.2f) * 0.25f + crackle * 0.5f + sinf(ph) * Env(t, 0.003f, 9) * 0.5f;
                break;
            }
            default: break;
        }
        s[i] = v;
    }
    if (id == CHECKPOINT) { Bell(s, 0, 784, 0.22f, 4.5f); Bell(s, 0.09f, 988, 0.2f, 4.5f); Bell(s, 0.18f, 1175, 0.22f, 3.5f); }
    if (id == GOAL) {
        float notes[6] = {523, 659, 784, 1047, 1319, 1568};
        for (int k = 0; k < 6; k++) Bell(s, k * 0.1f, notes[k], 0.16f, 3.0f);
        for (float f : {523.0f, 659.0f, 784.0f, 1047.0f}) Bell(s, 0.65f, f, 0.12f, 1.6f);
    }
    for (size_t i = 0; i < 64 && i < s.size(); i++) s[s.size() - 1 - i] *= i / 64.0f;   // no click at the end
    float peak = 0;
    for (float v : s) peak = fmaxf(peak, fabsf(v));
    if (peak > 0.9f) for (float& v : s) v *= 0.9f / peak;
    return s;
}

// Seamless loops: rumbling, bubbling lava and gusting wind, 8 seconds each.
static void MakeLoops() {
    size_t n = 8 * RATE, fade = RATE / 2;
    std::vector<float> lava(n + fade), wind(n + fade);
    float brown = 0, lp = 0, wl = 0, wb = 0;
    std::vector<float> bub(n + fade, 0.0f);
    for (int b = 0; b < 30; b++) {   // bubbles popping
        size_t at = (size_t)((rand() / (float)RAND_MAX) * (n - RATE / 4));
        float f = 70 + 160 * (rand() / (float)RAND_MAX), amp = 0.15f + 0.25f * (rand() / (float)RAND_MAX);
        for (size_t i = 0; i < (size_t)(RATE / 5) && at + i < bub.size(); i++) {
            float t = i / (float)RATE;
            bub[at + i] += sinf(2 * PI * (f + 300 * t) * t) * Env(t, 0.003f, 25) * amp;
        }
    }
    for (size_t i = 0; i < n + fade; i++) {
        float t = i / (float)RATE;
        brown = brown * 0.995f + Noise() * 0.05f;
        lp += (brown - lp) * 0.02f;
        lava[i] = lp * 3.0f * (0.75f + 0.25f * sinf(2 * PI * t / 4.0f)) + bub[i];
        wl += (Noise() - wl) * 0.03f;
        wb += (wl - wb) * 0.2f;
        float gust = 0.55f + 0.45f * sinf(2 * PI * t / 8.0f) * sinf(2 * PI * t / 2.67f + 1.0f);
        wind[i] = (wl - wb) * 2.2f * gust;
    }
    for (size_t i = 0; i < fade; i++) {   // blend the tail into the start
        float k = i / (float)fade;
        lava[i] = lava[i] * k + lava[n + i] * (1 - k);
        wind[i] = wind[i] * k + wind[n + i] * (1 - k);
    }
    lava.resize(n); wind.resize(n);
    auto Level = [](std::vector<float>& x, float target) {   // remove any offset, then set the loudness
        double mean = 0, sq = 0;
        for (float v : x) mean += v;
        mean /= x.size();
        for (float& v : x) { v -= (float)mean; sq += v * v; }
        float g = target / (float)sqrt(sq / x.size());
        for (float& v : x) v *= g;
    };
    Level(lava, 0.22f);
    Level(wind, 0.14f);
    lavaLoop.swap(lava); windLoop.swap(wind);
}

static void Init() {
    InitAudioDevice();
    if (!IsAudioDeviceReady()) return;
    for (int id = 0; id < COUNT; id++) {
        std::vector<float> s = Synth((Id)id);
        bank[id][0] = MakeSound(s);
        for (int v = 1; v < VOICES; v++) bank[id][v] = LoadSoundAlias(bank[id][0]);
    }
    MakeLoops();
    SetAudioStreamBufferSizeDefault(4096);
    ambient = LoadAudioStream(RATE, 16, 1);
    PlayAudioStream(ambient);
    ready = true;
}

static void Play(Id id, float volume = 1.0f, float pitch = 1.0f) {
    if (!ready) return;
    Sound& s = bank[id][nextVoice[id]];
    nextVoice[id] = (nextVoice[id] + 1) % VOICES;
    SetSoundVolume(s, fmaxf(0.0f, fminf(1.0f, volume)));
    SetSoundPitch(s, pitch);
    PlaySound(s);
}

// lava and wind: 0..1, eased toward each frame
static void UpdateAmbience(float lava, float wind) {
    if (!ready) return;
    while (IsAudioStreamProcessed(ambient)) {
        static short buf[4096];
        for (int i = 0; i < 4096; i++) {
            lavaGain += (lava - lavaGain) * 0.0002f;
            windGain += (wind - windGain) * 0.0002f;
            float v = lavaLoop[loopPos] * lavaGain + windLoop[loopPos] * windGain;
            buf[i] = (short)(fmaxf(-1.0f, fminf(1.0f, v)) * 32000);
            loopPos = (loopPos + 1) % lavaLoop.size();
        }
        UpdateAudioStream(ambient, buf, 4096);
    }
}

}   // namespace sfx
