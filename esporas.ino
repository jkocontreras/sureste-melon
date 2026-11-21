/*
ESPORAS — sixteen sounds from the Esporas sound bank for Melon / MOD2 (XIAO RP2350)

 1 handpan (+ gu)      2 gamelan (+ Bali bells)   3 balafon      4 likembe
 5 sanza               6 mbira                     7 ronroco (+ charango)
 8 kora                9 koto                     10 guitarron (+ diablitos)
11 pizzicato          12 santur
13 metal (brass bar)  14 madera (wood bar)    15 Oaxaca marimba          16 singing bowls
13 to 16 (2026-11-21): the Rings-type modal bank (Mutable Instruments Rings, Emilie Gillet, MIT) and the bowls, see
Esporas/docs/Esporas_rings_investigacion.md. Scales of 13 to 15 are provisional.
In the four pairs an accent on IN2 plays the second instrument.
Up to four notes ring at once: a new trigger never cuts the tails.

Hardware:
POT3+CV  A2       Pitch, read at each trigger: CV 1V/oct, POT3 transposes
                  (C1 with POT3 fully left and no CV, about C1..B5). Three pitch modes: the
                  scale of the sound (as in Esporas, root C), semitones
                  (chromatic) or free (not quantised).
POT1     A0       Strike strength, read at each trigger. Centre = the bank's
                  reference strike; mostly timbre, the level moves ~3 dB.
POT2     A1       Decay, x0.02 (muted, ~40 ms) to x1 (the bank's decay, ~1.5 s);
                  centre ~0.2 s. It also acts on ringing notes
IN1      GPIO7    Trigger
IN2      GPIO0    Second trigger. Pairs: second instrument, same strike and level.
                  Single sounds: accented, +0.6 strike strength, about 3 dB louder
                  than IN1 notes.
                  IN1 and IN2 together (IN2 up to 5 ms early) play two notes; in
                  gamelan and guitarron the IN2 note follows 18 ms later, like a
                  strum, in the other sounds both start together.
BUTTON   GPIO6    Release before 2 s: next sound. Release between 2 and 5 s:
                  previous sound (LED dim white from 2 s). Hold 5 s: next pitch
                  mode, scale > chromatic > free > scale (LED blinks and short
                  notes are heard: 2 = scale, 1 = chromatic, 3 = free)
OUT      GPIO1    Audio PWM
LED      GPIO5    WS2812B: colour of the sound, flashes with each note

Core 1 runs the audio interrupt (36,621 Hz). Core 0 reads the controls and
prepares each new note before handing it over. Send 'b' over USB serial for
a timing report of every sound.

Engines: ports of the Esporas bank by Joaquín Contreras Soto.
Audio output and control layout follow String Mouth by s0ca (CC0).
CC0 1.0.
*/

#include <Arduino.h>
#include <EEPROM.h>
#include <Adafruit_NeoPixel.h>
#include "hardware/pwm.h"
#include "hardware/irq.h"
#include "hardware/sync.h"

#define ESP_FAST __attribute__((section(".time_critical.esporas")))
#include "esporas_engine.h"
#include "esporas_gains.h"

static const uint MEL_AUDIO = 1;
static const uint MEL_IRQ = 2;
static const uint MEL_LED = 5;
static const uint MEL_BUTTON = 6;
static const uint MEL_IN2 = 0;
static const uint MEL_IN1 = 7;

// Audio rate 36,621 Hz at any clock. Build with 200 MHz and -O2 (see README):
// at the default 150 MHz / -Os the heaviest pairs leave little headroom.
static const int IRQ_WRAP = (int)((double)F_CPU / 36621.09 + 0.5) - 1;
static const float FS = (float)F_CPU / (IRQ_WRAP + 1);
static const int PWM_WRAP = 1023;

static const int MAX_PLAYING = 4;
static const int POOL = 8;  // playing + fading + two being prepared
static const int FADE_SAMPLES = 128;

enum : uint8_t { V_FREE = 0, V_PREP, V_READY, V_PLAY, V_FADE };

static esp::Voice voices[POOL];
static volatile uint8_t vstate[POOL];
static volatile uint32_t vorder[POOL];
static int vfade[POOL];
static uint32_t g_order = 0;

static uint sliceAudio, sliceIRQ;
static Adafruit_NeoPixel g_rgb(1, MEL_LED, NEO_GRB + NEO_KHZ800);

static volatile uint8_t g_instr = 0;
static volatile float g_level = 0.0f;
enum : uint8_t { PM_CHROMATIC = 0, PM_SCALE = 1, PM_FREE = 2 };  // stored values
static uint8_t g_pitchMode = PM_SCALE;
static float g_decayMul = 1.0f, g_decayApplied = 1.0f;
static uint8_t g_blips = 0;  // confirmation notes still to play
static uint32_t g_blipAt = 0;
static uint32_t g_seed = 0x5EED1234u;

// EEPROM: sound + mode, written a while after the last change
static const int EE_SIZE = 16;
static const uint8_t EE_MAGIC = 0xE9;
static bool g_dirty = false;
static uint32_t g_changedMs = 0;

static const uint32_t COLORS[esp::NUM_SOUNDS] = {
  0x20C8FF,  // handpan: cyan
  0xFF2AA0,  // gamelan: magenta
  0x30FF40,  // balafon: green
  0xFFD000,  // likembe: yellow
  0xA05020,  // sanza: brown
  0xC0C0C0,  // mbira: silver
  0xFF7A00,  // ronroco: amber
  0xFF3010,  // kora: red
  0x8040FF,  // koto: violet
  0x0040FF,  // guitarron: blue
  0x60FFC0,  // pizzicato: mint
  0xFFFFFF,  // santur: white
  0xFFB000,  // metal: brass
  0x9A5A28,  // madera: wood
  0xFF6A30,  // marimba de Oaxaca: terracotta
  0xC8A040,  // cuencos: bronze
};

static inline float clamp01(float x) { return x < 0.0f ? 0.0f : (x > 1.0f ? 1.0f : x); }

static float readNorm(uint8_t pin) {
  uint32_t sum = 0;
  for (int i = 0; i < 8; i++) sum += analogRead(pin);
  return (float)(sum >> 3) * (1.0f / 4095.0f);
}

// ── audio, core 1 ────────────────────────────────────────────────────────────
void __not_in_flash_func(audio_isr)() {
  pwm_clear_irq(sliceIRQ);

  // take notes that core 0 finished preparing; steal the oldest if full
  for (int i = 0; i < POOL; i++) {
    if (vstate[i] != V_READY) continue;
    int playing = 0, oldest = -1;
    for (int j = 0; j < POOL; j++) {
      if (vstate[j] != V_PLAY) continue;
      playing++;
      if (oldest < 0 || (int32_t)(vorder[j] - vorder[oldest]) < 0) oldest = j;
    }
    if (playing >= MAX_PLAYING && oldest >= 0) { vstate[oldest] = V_FADE; vfade[oldest] = FADE_SAMPLES; }
    vstate[i] = V_PLAY;
  }

  float mix = 0.0f;
  for (int i = 0; i < POOL; i++) {
    uint8_t st = vstate[i];
    if (st == V_PLAY) {
      mix += voices[i].process();
      if (voices[i].finished()) vstate[i] = V_FREE;
    } else if (st == V_FADE) {
      mix += voices[i].process() * ((float)vfade[i] / FADE_SAMPLES);
      if (--vfade[i] <= 0) vstate[i] = V_FREE;
    }
  }

  // Output level: back to the original 430 scale (JKO 2026-11-18: the +2.4 dB
  // version, 508 and x1.12, ran too hot into his Eurorack mixer and it
  // saturated a little). Gentle limiter above 0.8 (three loud notes can stack).
  float a = fabsf(mix);
  if (a > 0.8f) {
    float over = a - 0.8f;
    float lim = 0.8f + over / (1.0f + over * 4.0f);
    mix = mix < 0.0f ? -lim : lim;
  }
  float lev = g_level;
  lev += (a - lev) * (a > lev ? 0.02f : 0.0004f);
  g_level = lev;

  if (mix > 1.0f) mix = 1.0f;
  if (mix < -1.0f) mix = -1.0f;
  pwm_set_chan_level(sliceAudio, PWM_CHAN_B, (uint16_t)(mix * 430.0f + 512.0f));
}

static void setup_audio() {
  gpio_set_function(MEL_AUDIO, GPIO_FUNC_PWM);
  sliceAudio = pwm_gpio_to_slice_num(MEL_AUDIO);
  pwm_set_clkdiv(sliceAudio, 1.0f);
  pwm_set_wrap(sliceAudio, PWM_WRAP);
  pwm_set_chan_level(sliceAudio, PWM_CHAN_B, PWM_WRAP / 2);
  pwm_set_enabled(sliceAudio, true);

  gpio_set_function(MEL_IRQ, GPIO_FUNC_PWM);
  sliceIRQ = pwm_gpio_to_slice_num(MEL_IRQ);
  pwm_clear_irq(sliceIRQ);
  pwm_set_irq_enabled(sliceIRQ, true);
  irq_set_exclusive_handler(PWM_IRQ_WRAP, audio_isr);
  irq_set_priority(PWM_IRQ_WRAP, 0x00);
  irq_set_enabled(PWM_IRQ_WRAP, true);
  pwm_set_clkdiv(sliceIRQ, 1.0f);
  pwm_set_wrap(sliceIRQ, IRQ_WRAP);
  pwm_set_chan_level(sliceIRQ, PWM_CHAN_A, IRQ_WRAP / 2);
  pwm_set_enabled(sliceIRQ, true);
}

void setup1() {
  // the interrupt is registered on the core that enables it
  while (!rp2040.fifo.available()) tight_loop_contents();
  rp2040.fifo.pop();
  setup_audio();
}

void loop1() { tight_loop_contents(); }

// ── notes, core 0 ────────────────────────────────────────────────────────────
// A2 = POT3 + CV through an inverting stage. As in the Braids firmware of this
// repository, the full ADC range spans ~5 V, i.e. ~5 octaves at 1V/oct.
static const float CV_OCTAVES = 8.3f * (33.0f / 55.0f) * 0.992f;
static const int NOTE_BOTTOM = 24;  // C1 with POT3 fully left and no CV

static float readA2Counts() {
  uint32_t sum = 0;
  for (int i = 0; i < 16; i++) sum += analogRead(A2);
  return 4095.0f - (float)sum / 16.0f;
}

// 0..1 knob to strike strength 0..1.5, centre = 1 (the bank's strike)
static inline float strength(float x) { return (x < 0.5f) ? x * 2.0f : 1.0f + (x - 0.5f); }

// Prepare a note in a free voice; it stays silent until released.
static int prepare_note(float freq, float vel, bool accent) {
  int slot = -1;
  for (int i = 0; i < POOL; i++) if (vstate[i] == V_FREE) { slot = i; break; }
  if (slot < 0) return -1;  // triggers faster than the pool can recycle
  vstate[slot] = V_PREP;
  g_seed = g_seed * 1664525u + 1013904223u + micros();
  voices[slot].noteOn(FS, g_instr, freq, vel, accent, g_seed, g_decayMul, ESP_GAINS);
  return slot;
}

static void release_notes(int a, int b) {
  if (a >= 0) vorder[a] = ++g_order;
  if (b >= 0) vorder[b] = ++g_order;
  __dmb();
  if (a >= 0) vstate[a] = V_READY;  // the audio core takes both on the same sample
  if (b >= 0) vstate[b] = V_READY;
}

static void start_note(float freq, float vel, bool accent) { release_notes(prepare_note(freq, vel, accent), -1); }

// IN2 rising edges are timestamped by an interrupt, so short clock pulses are
// not missed and an IN2 edge that comes with IN1 is played together with it.
static volatile uint32_t g_in2RiseUs = 0;
static volatile bool g_in2Pending = false;  // an IN2 edge not yet played
static void in2_rise() { g_in2RiseUs = micros(); g_in2Pending = true; }
static const uint32_t TOGETHER_US = 5000;   // IN2 up to 5 ms before IN1 counts as together
static const uint32_t IN2_WAIT_US = 300;    // IN2 alone waits this long for IN1
// IN1 + IN2 together: in these sounds the IN2 note follows like a strum;
// in the others both notes start on the same sample.
static float strumMs(uint8_t sound) {
  switch (esp::SOUNDS[sound].a) {
    case esp::GAMELAN:   return 18.0f;  // two players interlocking (kotekan)
    case esp::GUITARRON: return 18.0f;  // strummed
    default:             return 0.0f;
  }
}

// IN1 plays the sound (first instrument of a pair); IN2 plays an accented note
// (second instrument of a pair). Both together: two notes on the same sample.
// Scales of the Esporas instrument menu (index.html), in cents from the root.
struct Scale { uint8_t n; float c[7]; };
static const Scale SC_KURD = {7, {0, 200, 300, 500, 700, 800, 1000}};
static const Scale SC_SLEN = {5, {0, 240, 480, 720, 960}};
static const Scale SC_BALA = {7, {0, 171.4f, 342.9f, 514.3f, 685.7f, 857.1f, 1028.6f}};
static const Scale SC_MAY  = {7, {0, 200, 400, 500, 700, 900, 1100}};
static const Scale SC_MEN  = {7, {0, 200, 300, 500, 700, 800, 1000}};
static const Scale SC_PEM  = {5, {0, 300, 500, 700, 1000}};
static const Scale SC_PENT = {5, {0, 200, 400, 700, 900}};
static const Scale SC_HIRA = {5, {0, 200, 300, 700, 800}};
static const Scale SC_SHUR = {7, {0, 150, 300, 500, 700, 800, 1000}};
static const Scale* const SOUND_SCALE[esp::NUM_SOUNDS] = {
  &SC_KURD,  // handpan
  &SC_SLEN,  // gamelan
  &SC_BALA,  // balafon
  &SC_MAY,   // likembe (diatonic)
  &SC_BALA,  // sanza
  &SC_MAY,   // mbira
  &SC_PEM,   // ronroco
  &SC_MAY,   // kora
  &SC_HIRA,  // koto
  &SC_MAY,   // guitarron
  &SC_MEN,   // pizzicato
  &SC_SHUR,  // santur
  &SC_PEM,   // metal (provisional)
  &SC_PENT,  // madera (provisional)
  &SC_MAY,   // marimba de Oaxaca (provisional)
  &SC_PENT,  // cuencos
};

// Nearest note of the sound's scale (root C) to a pitch in MIDI semitones; returns Hz.
// Octaves are counted from C2 (MIDI 36, 65.406 Hz); lower notes give negative octaves.
// (Takes the sound index: the Arduino prototype generator does not know Scale.)
static float quantise(float midi, uint8_t sound) {
  const Scale& sc = *SOUND_SCALE[sound];
  float rel = midi - 36.0f;  // from C2
  float oct = floorf(rel / 12.0f);
  float cents = (rel - oct * 12.0f) * 100.0f;
  float best = 0.0f, bestD = 1e9f;
  for (int i = 0; i <= sc.n; i++) {
    float c = (i < sc.n) ? sc.c[i] : 1200.0f;  // the next root closes the octave
    float d = fabsf(c - cents);
    if (d < bestD) { bestD = d; best = c; }
  }
  return 65.406f * powf(2.0f, oct + best / 1200.0f);
}

static void play_note(bool in1, bool in2) {
  uint32_t trigUs = micros();
  delayMicroseconds(800);  // let a CV that changes with the trigger settle
  if (in1 && g_in2Pending && (int32_t)(g_in2RiseUs - (trigUs - TOGETHER_US)) >= 0) in2 = true;
  if (in2) g_in2Pending = false;
  float vel = strength(readNorm(A0));
  float midi = NOTE_BOTTOM + readA2Counts() * CV_OCTAVES * 12.0f / 4095.0f;
  float freq;
  if (g_pitchMode == PM_SCALE) freq = quantise(midi, g_instr);
  else if (g_pitchMode == PM_CHROMATIC) freq = 440.0f * powf(2.0f, (roundf(midi) - 69.0f) / 12.0f);
  else freq = 440.0f * powf(2.0f, (midi - 69.0f) / 12.0f);  // free
  int a = in1 ? prepare_note(freq, vel, false) : -1;
  // pairs: IN2 changes instrument, no extra strength; single sounds: +0.6
  bool pair = esp::SOUNDS[g_instr].b != esp::NO_ENGINE;
  int b = in2 ? prepare_note(freq, pair ? vel : fminf(2.0f, vel + 0.6f), true) : -1;
  if (a >= 0 && b >= 0) voices[b].wait += (int)(FS * strumMs(g_instr) / 1000.0f);
  release_notes(a, b);
}

static void update_decay() {
  float p2 = readNorm(A1);
  g_decayMul = 0.02f * powf(50.0f, p2);  // x0.02 (muted) .. x1 of the bank's decay
  if (fabsf(g_decayMul / g_decayApplied - 1.0f) < 0.01f) return;
  g_decayApplied = g_decayMul;
  for (int i = 0; i < POOL; i++)
    if (vstate[i] == V_PLAY) voices[i].setDecay(g_decayMul);
}

// ── button, LED, settings ───────────────────────────────────────────────────
static uint32_t g_blinkStart = 0;
static uint8_t g_blinks = 0;
static uint32_t g_flashMs = 0;

static void blink(uint8_t n) { g_blinkStart = millis(); g_blinks = n; }

static void load_settings() {
  EEPROM.begin(EE_SIZE);
  if (EEPROM.read(0) != EE_MAGIC) return;
  uint8_t s = EEPROM.read(1);
  if (s < esp::NUM_SOUNDS) g_instr = s;
  uint8_t pm = EEPROM.read(2);
  if (pm <= PM_FREE) g_pitchMode = pm;
}

static void save_settings_if_idle() {
  if (!g_dirty || millis() - g_changedMs < 4000) return;
  for (int i = 0; i < POOL; i++) if (vstate[i] != V_FREE) return;  // flash writes pause the audio core
  EEPROM.write(0, EE_MAGIC);
  EEPROM.write(1, g_instr);
  EEPROM.write(2, g_pitchMode);
  EEPROM.commit();
  g_dirty = false;
}

// Button: release before 2 s = next sound, release between 2 and 5 s = previous
// sound, hold 5 s = next pitch mode: scale > chromatic > free (happens at 5 s).
static const uint32_t HOLD_PREV_MS = 2000, HOLD_SCALE_MS = 5000;
static bool g_btnDown = false;
static uint32_t g_btnDownMs = 0;
static bool g_scaleDone = false;

static void handle_button() {
  static bool last = true, stable = true;
  static uint32_t changed = 0;
  bool raw = digitalRead(MEL_BUTTON);
  uint32_t now = millis();
  if (raw != last) { last = raw; changed = now; }
  if (now - changed >= 15 && raw != stable) {
    stable = raw;
    if (!stable) { g_btnDown = true; g_btnDownMs = now; g_scaleDone = false; }
    else {
      g_btnDown = false;
      uint32_t held = now - g_btnDownMs;
      if (!g_scaleDone) {
        if (held < HOLD_PREV_MS) g_instr = (g_instr + 1) % esp::NUM_SOUNDS;
        else g_instr = (g_instr + esp::NUM_SOUNDS - 1) % esp::NUM_SOUNDS;
        g_dirty = true; g_changedMs = now;
        blink(1);
      }
    }
  }
  if (g_btnDown && !g_scaleDone && now - g_btnDownMs >= HOLD_SCALE_MS) {
    g_scaleDone = true;
    g_pitchMode = (g_pitchMode == PM_SCALE) ? PM_CHROMATIC : (g_pitchMode == PM_CHROMATIC) ? PM_FREE : PM_SCALE;
    g_dirty = true; g_changedMs = now;
    uint8_t n = (g_pitchMode == PM_SCALE) ? 2 : (g_pitchMode == PM_CHROMATIC) ? 1 : 3;
    blink(n);
    g_blips = n;  // heard on the output: 2 = scale, 1 = chromatic, 3 = free
    g_blipAt = now + 150;
  }
}

static void update_led() {
  static uint32_t lastShow = 0, lastColor = 0xFFFFFFFF;
  uint32_t now = millis();
  if (now - lastShow < 16) return;
  float lvl = 0.08f + clamp01(g_level * 1.6f) * 0.92f;
  if (now - g_flashMs < 40) lvl = 1.0f;
  uint32_t c = COLORS[g_instr];
  if (g_btnDown && !g_scaleDone && now - g_btnDownMs >= HOLD_PREV_MS) {
    c = 0xFFFFFF; lvl = 0.25f;  // releasing now goes to the previous sound
  }
  if (g_blinks) {
    uint32_t e = now - g_blinkStart;
    if (e / 220 >= g_blinks) g_blinks = 0;
    else { lvl = (e % 220) < 110 ? 1.0f : 0.0f; c = 0xFFFFFF; }
  }
  uint8_t r = ((c >> 16) & 0xFF) * lvl * 0.6f, g = ((c >> 8) & 0xFF) * lvl * 0.6f, b = (c & 0xFF) * lvl * 0.6f;
  uint32_t col = g_rgb.Color(r, g, b);
  if (col == lastColor) return;
  g_rgb.setPixelColor(0, col);
  g_rgb.show();
  lastColor = col;
  lastShow = now;
}

// Timing report over USB serial: note-on time and the audio cost of four
// voices, per sound, at C2 with the reference strike (a pair: plain / accented).
static void bench() {
  int slot = POOL - 1;
  if (vstate[slot] != V_FREE) { Serial.println("busy, try again"); return; }
  vstate[slot] = V_PREP;
  Serial.printf("sound  noteOn_us  cycles_per_sample_x4_voices (budget %d)\n", IRQ_WRAP + 1);
  for (int s = 0; s < esp::NUM_SOUNDS * 2; s++) {
    bool acc = s & 1;
    if (acc && esp::SOUNDS[s / 2].b == esp::NO_ENGINE) continue;
    uint32_t t0 = micros();
    voices[slot].noteOn(FS, s / 2, 65.41f, 1.0f, acc, 1234u + s, 1.0f, ESP_GAINS);
    uint32_t t1 = micros();
    volatile float sink = 0.0f;
    for (int i = 0; i < 2000; i++) sink += voices[slot].process();
    uint32_t t2 = micros();
    Serial.printf("%2d%c  %6lu  %6lu\n", s / 2 + 1, acc ? '+' : ' ', (unsigned long)(t1 - t0),
                  (unsigned long)((t2 - t1) * (F_CPU / 1000000UL) * MAX_PLAYING / 2000UL));
  }
  vstate[slot] = V_FREE;
}

void setup() {
  Serial.begin(115200);
  analogReadResolution(12);
  pinMode(MEL_BUTTON, INPUT_PULLUP);
  pinMode(MEL_IN1, INPUT);
  pinMode(MEL_IN2, INPUT);
  attachInterrupt(digitalPinToInterrupt(MEL_IN2), in2_rise, RISING);
  load_settings();
  g_rgb.begin();
  g_rgb.clear();
  g_rgb.show();
  update_decay();
  rp2040.fifo.push(1);  // start audio on core 1
}

void loop() {
  static bool lastTrig = false;
  bool trig = digitalRead(MEL_IN1) == HIGH;
  if (trig && !lastTrig) {
    play_note(true, false);
    g_flashMs = millis();
  }
  lastTrig = trig;
  if (g_in2Pending && (int32_t)(micros() - g_in2RiseUs) > (int32_t)IN2_WAIT_US) {
    play_note(false, true);  // no IN1 came with it: IN2 plays on its own
    g_flashMs = millis();
  }
  update_decay();
  handle_button();
  if (g_blips && (int32_t)(millis() - g_blipAt) >= 0) {
    start_note(261.63f, 0.6f, false);
    g_blips--;
    g_blipAt = millis() + 180;
  }
  update_led();
  save_settings_if_idle();
  if (Serial.available() && Serial.read() == 'b') bench();
}
