// Esporas engines for Melon: real-time ports of the percussive voices of the
// Esporas sound bank (Esporas/banco-sonidos.html, by Joaquín Contreras Soto).
//
// The bank renders every note offline into a 3.5 s buffer and normalises it to
// a 0.8 peak. Here every voice runs sample by sample. The normalisation gains
// come from a table measured offline with this same code (dev/calib.cpp writes
// esporas_gains.h), indexed by engine, pitch and strike strength.
//
// With vel = 1 and decay = 1 an engine follows the bank's reference sound.
// vel goes up to 2 (accent) and changes timbre as well as level: brighter excitation,
// more upper partials, overtones that ring longer, more nail on the strings.
//
// Signal chain of one engine:
//   source (modes and/or strings) -> pitch warp (glide/bend) -> + attack
//   transient -> x n1 -> body filters -> onset ramp -> + late transient ->
//   nonlinear stage (buzz, saturation, rattles) -> x n2
// n1 is the bank's first normalisation for engines whose nonlinear stage
// depends on level; n2 is the final one.
//
// Portable C++: compiles for the RP2350 and for the desktop harness in dev/.

#pragma once
#include <math.h>
#include <stdint.h>
#include <string.h>

#ifndef ESP_FAST
#define ESP_FAST
#endif

namespace esp {

static const float PI_F = 3.14159265358979f;
static const float NOTE_SEC = 3.5f;  // bank note length; modal T60s are relative to it
static const int ARENA = 8192;       // string delay memory per voice (floats)
static const int KS_MAX = 2048;      // longest string (~18 Hz at 36.6 kHz)
static const int EXC_MAX = 512;
static const int MAX_MODES = 20;
static const int MAX_STR = 12;
static const int WARP_LEN = 512, WARP_MASK = 511, WARP_LOOK = 384;  // room for the koto's accented bend

enum Engine : uint8_t {
  HANDPAN = 0, HANDPAN_GU, GAMELAN, GAMBALI, BALAFON, LIKEMBE, SANZA, MBIRA,
  RONROCO, CHARANGO, KORA, KOTO, GUITARRON, DIABLITOS, PIZZ, SANTUR,
  METAL, MADERA, MARIMBA_OAX, CUENCOS,  // modales tipo Rings y cuencos (2026-11-21)
  NUM_ENGINES, NO_ENGINE = 0xFF
};

static const char* const ENGINE_NAMES[NUM_ENGINES] = {
  "handpan", "handpan_gu", "gamelan", "gambali", "balafon", "likembe", "sanza", "mbira",
  "ronroco", "charango", "kora", "koto", "guitarron", "diablitos", "pizz", "santur",
  "metal", "madera", "marimba_oaxaca", "cuencos"};

// What the button steps through. In a pair, accented notes play b.
struct Sound { uint8_t a, b; };
static const Sound SOUNDS[] = {
  {HANDPAN, HANDPAN_GU}, {GAMELAN, GAMBALI}, {BALAFON, NO_ENGINE}, {LIKEMBE, NO_ENGINE},
  {SANZA, NO_ENGINE},    {MBIRA, NO_ENGINE}, {RONROCO, CHARANGO}, {KORA, NO_ENGINE},
  {KOTO, NO_ENGINE},     {GUITARRON, DIABLITOS}, {PIZZ, NO_ENGINE}, {SANTUR, NO_ENGINE},
  {METAL, NO_ENGINE},    {MADERA, NO_ENGINE},    {MARIMBA_OAX, NO_ENGINE}, {CUENCOS, NO_ENGINE}};
static const int NUM_SOUNDS = sizeof(SOUNDS) / sizeof(SOUNDS[0]);

static inline float clampf(float x, float lo, float hi) { return x < lo ? lo : (x > hi ? hi : x); }
static inline float hpmCurve(float t, float c, float mx) { return t <= 0.5f ? c * t * 2.0f : c + (mx - c) * (t - 0.5f) * 2.0f; }
static inline float hpmBrillo(float t) { return hpmCurve(t, 0.70f, 2.40f); }
static inline float hpmParc(float t) { return hpmCurve(t, 0.90f, 3.60f); }
static inline float hash01(double s) { double v = sin(s) * 43758.5453; return (float)(v - floor(v)); }


// Engines whose bank render normalises before a level-dependent stage.
static inline bool usesN1(uint8_t e) { return e == BALAFON || e == LIKEMBE || e == SANZA || e == MBIRA; }
// Engines whose final gain only pulls the level down (bank applyBuzz).
static inline bool finalIfOver(uint8_t e) { return e == BALAFON || e == LIKEMBE || e == SANZA; }

struct Rng {
  uint32_t s;
  inline float uni() { s = s * 1664525u + 1013904223u; return (float)(s >> 8) * (1.0f / 16777216.0f); }
  inline float bip() { return uni() * 2.0f - 1.0f; }
};

enum ModeKind : uint8_t { FUND = 0, OVER, BODY };
struct Mode { float cw, a1, a2, g, y1, y2, t60; uint8_t kind; };

struct Peak {
  float b0, b1, b2, a1, a2, x1, x2, y1, y2;
  void set(float sr, float f0, float Q, float gainDB) {
    float A = powf(10.0f, gainDB / 40.0f), w0 = 2.0f * PI_F * f0 / sr;
    float al = sinf(w0) / (2.0f * Q), c = cosf(w0), a0 = 1.0f + al / A;
    b0 = (1.0f + al * A) / a0; b1 = -2.0f * c / a0; b2 = (1.0f - al * A) / a0;
    a1 = -2.0f * c / a0; a2 = (1.0f - al / A) / a0;
    x1 = x2 = y1 = y2 = 0.0f;
  }
  void setHP(float sr, float f0, float Q) {  // 2nd-order high-pass, same structure
    float w0 = 2.0f * PI_F * f0 / sr, al = sinf(w0) / (2.0f * Q), c = cosf(w0), a0 = 1.0f + al;
    b0 = (1.0f + c) * 0.5f / a0; b1 = -(1.0f + c) / a0; b2 = b0;
    a1 = -2.0f * c / a0; a2 = (1.0f - al) / a0;
    x1 = x2 = y1 = y2 = 0.0f;
  }
  ESP_FAST inline float run(float x) {
    float y = b0 * x + b1 * x1 + b2 * x2 - a1 * y1 - a2 * y2;
    x2 = x1; x1 = x; y2 = y1; y1 = y;
    return y;
  }
};

// Karplus-Strong string from the bank's ks2Render. The bank tunes the string by
// resampling the finished buffer; here a first-order allpass in the loop gives
// the fractional delay (Jaffe & Smith).
struct KsString {
  float* buf;
  int N, idx, wait;
  int fadeN, fadeI;  // fade-in for a string that starts late (its loop starts mid-wave)
  float f, rho, t60, gain, apC, apX1, apY1;
  bool bypass;  // added after the body filters (santur's sympathetic halo)

  int init(Rng& r, float* mem, int memLeft, float sr, float freq, float pluckPos, float bright,
           float t60s, float g, float detCents, float noise, float delayMs) {
    f = freq * powf(2.0f, detCents / 1200.0f);
    float Nreal = sr / f;
    N = (int)floorf(Nreal + 0.4f);  // loop = N - 0.5 (average) + allpass 0.1..1.1
    if (N < 4) N = 4;
    if (N > KS_MAX) N = KS_MAX;
    bypass = false;
    if (N > memLeft) { N = 0; gain = 0.0f; return 0; }
    buf = mem;
    float frac = Nreal + 0.5f - (float)N;
    apC = (1.0f - frac) / (1.0f + frac);
    apX1 = apY1 = 0.0f;
    float pp = clampf(pluckPos, 0.02f, 0.5f);
    int D = (int)lrintf((float)N * pp);
    if (D < 1) D = 1;
    noise = clampf(noise, 0.0f, 1.0f);
    float cut = fminf(1.0f, 0.08f + bright * 0.9f), lp = 0.0f, triMean = 0.0f;
    static float noiseTmp[KS_MAX];
    for (int i = 0; i < N; i++) { lp += cut * (r.bip() - lp); noiseTmp[i] = lp; }
    for (int i = 0; i < N; i++) triMean += (i < D) ? (float)i / D : (float)(N - i) / (N - D);
    triMean /= N;
    for (int i = 0; i < N; i++) {
      float tri = (i < D) ? (float)i / D : (float)(N - i) / (N - D);
      buf[i] = (1.0f - noise) * (tri - triMean) * 1.6f + noise * (noiseTmp[i] - noiseTmp[(i - D + N) % N]);
    }
    t60 = t60s;
    gain = g;
    idx = 0;
    wait = (int)lrintf(fmaxf(0.0f, delayMs) * sr / 1000.0f);
    fadeN = wait > 0 ? (int)lrintf(sr * 0.002f) : 0;
    fadeI = 0;
    setDecay(1.0f);
    return N;
  }
  // a wide fingertip: round the initial shape with two circular box filters
  // of width frac * N (fewer high harmonics from the first sample)
  void soften(float frac) {
    int w = (int)lrintf(frac * N);
    if (N == 0 || w < 2) return;
    static float tmp[KS_MAX];
    for (int pass = 0; pass < 2; pass++) {
      float acc = 0.0f;
      for (int i = 0; i < w; i++) acc += buf[i];
      for (int i = 0; i < N; i++) {
        tmp[(i + w / 2) % N] = acc / w;
        acc += buf[(i + w) % N] - buf[i];
      }
      for (int i = 0; i < N; i++) buf[i] = tmp[i];
    }
  }
  void setDecay(float mul) { if (N) rho = powf(10.0f, -3.0f / (fmaxf(0.05f, t60 * mul) * f)); }
  ESP_FAST inline float run() {
    if (wait > 0) { wait--; return 0.0f; }
    int nx = idx + 1; if (nx >= N) nx = 0;
    float cur = buf[idx];
    float x = rho * 0.5f * (cur + buf[nx]);
    float y = apC * x + apX1 - apC * apY1;
    apX1 = x; apY1 = y;
    buf[idx] = y;
    idx = nx;
    if (fadeI < fadeN) { float t = (float)fadeI++ / fadeN; return cur * gain * t * t * (3.0f - 2.0f * t); }
    return cur * gain;
  }
};

// Bank applyBuzz: impulses at threshold crossings ring two metal resonators.
struct BuzzCfg { float th, gain, f1, r1, f2, r2; bool sparse; };
static const BuzzCfg BUZZ_NYEN = {0.08f, 8.0f, 4200.0f, 0.97f, 6800.0f, 0.97f, true};
static const BuzzCfg BUZZ_MIR  = {0.10f, 1.1f, 1900.0f, 0.90f, 3100.0f, 0.93f, false};
static const BuzzCfg BUZZ_MACH = {0.14f, 1.4f, 3300.0f, 0.96f, 5200.0f, 0.97f, true};

// Organic variation, the signature of Esporas: no two strikes are the same.
// Per note: strike strength (timbre) +-ORG_VEL, level 0..-ORG_LEVEL (0 to -2 dB),
// overtone balance +-ORG_PARC (where the finger or mallet lands), pluck point
// +-ORG_POS and nail noise +-ORG_NAIL on strings, and a start 0..ORG_TIME_MS late.
#ifndef ORG_VEL
#define ORG_VEL 0.08f
#endif
#ifndef ORG_LEVEL
#define ORG_LEVEL 0.22f
#endif
#ifndef ORG_PARC
#define ORG_PARC 0.20f
#endif
#ifndef ORG_POS
#define ORG_POS 0.06f
#endif
#ifndef ORG_NAIL
#define ORG_NAIL 0.25f
#endif
#ifndef ORG_TIME_MS
#define ORG_TIME_MS 3.0f
#endif
#ifndef PIZZ_EDGE_DB
#define PIZZ_EDGE_DB 5.0f
#endif
#ifndef PIZZ_MIN_DECAY
#define PIZZ_MIN_DECAY 0.12f
#endif
#ifndef PIZZ_NASAL
#define PIZZ_NASAL 0  // nasal zone + two-stage fundamental (on test)
#endif
#ifndef PIZZ_NASAL_HZ
#define PIZZ_NASAL_HZ 1050.0f
#endif
#ifndef PIZZ_NASAL_DB
#define PIZZ_NASAL_DB 12.0f
#endif
#ifndef PIZZ_VIB_CENTS
#define PIZZ_VIB_CENTS 0.0f  // left-hand vibrato, cents (0 = off; on test)
#endif
#ifndef PIZZ_GLIDE
#define PIZZ_GLIDE 6.0f
#endif
#ifndef PIZZ_ONSET_MS
#define PIZZ_ONSET_MS 10.0f
#endif
#ifndef PIZZ_THUMP
#define PIZZ_THUMP 0.0f
#endif
#ifndef BUZZ_BOOST
#define BUZZ_BOOST 4.0f
#endif
#ifndef BUZZ_CEIL
#define BUZZ_CEIL 0.15f
#endif
struct Buzz {
  float th, g, b1, b2, s1, d1, d2, s2, p1, p2, q1, q2, gate;
  bool above, sparse, soft;  // soft: the accent's louder buzz gets a soft ceiling
  void init(float sr, float amt, const BuzzCfg& c, float boost = 1.0f) {
    th = c.th * (1.15f - amt * 0.5f);
    g = amt * c.gain * boost;
    float w1 = 2.0f * PI_F * c.f1 / sr, w2 = 2.0f * PI_F * c.f2 / sr;
    b1 = 2.0f * c.r1 * cosf(w1); b2 = -c.r1 * c.r1; s1 = sinf(w1);
    d1 = 2.0f * c.r2 * cosf(w2); d2 = -c.r2 * c.r2; s2 = sinf(w2);
    p1 = p2 = q1 = q2 = 0.0f; gate = 1.0f; above = false; sparse = c.sparse; soft = boost > 1.0f;
  }
  ESP_FAST inline float run(float s, Rng& r) {
    float a = fabsf(s), x = 0.0f;
    if (a > th) {
      if (!above) {
        if (sparse && r.uni() < 0.25f) gate = r.uni() < 0.6f ? 1.0f : 0.15f;
        x = (a - th) * (0.7f + 0.6f * r.uni()) * gate;
      }
      above = true;
    } else above = false;
    float ya = x + b1 * p1 + b2 * p2; p2 = p1; p1 = ya;
    float yb = x + d1 * q1 + d2 * q2; q2 = q1; q1 = yb;
    float z = (ya * s1 + yb * s2) * g;
    if (soft) z = BUZZ_CEIL * tanhf(z * (1.0f / BUZZ_CEIL));
    return s + z;
  }
};

// Two-pole resonator used for the mbira's tin rattles and the handpan's "tok".
struct Reso {
  float a1, a2, g, y1, y2;
  void set(float sr, float f, float r) { float w = 2.0f * PI_F * f / sr; a1 = 2.0f * r * cosf(w); a2 = -r * r; g = sinf(w); y1 = y2 = 0.0f; }
  ESP_FAST inline float run(float x) { float y = x + a1 * y1 + a2 * y2; y2 = y1; y1 = y; return y; }
};

// One engine of one note.
struct Sub {
  uint8_t eng;
  float sr, freq, vel;
  Rng rng;
  int n, ns;  // output time, source time (ahead when warping)
  float n1, n2, lastA;

  Mode modes[MAX_MODES];
  int nModes;
  float exc[EXC_MAX];
  int burstLen;

  KsString str[MAX_STR];
  int nStr;
  float byp;
  float* mem;
  int memLeft;

  Peak peaks[6];
  int nPeaks;
  bool hasMellow;
  float mz, mFc0, mFc1, mE, mDecay16, mA;
  int onsetN;

  bool hasWarp;
  float wbuf[WARP_LEN];
  int wIdx;
  float lag, glideC, glideE, glideK, bendC, bendT, bendW;
  // left-hand vibrato (pizzicato): the fingertip that stops the string rocks in
  // place; it starts after the pluck and slows down as the note dies
  bool vibOn;
  float vibPh, vibR0, vibR1, vibDepth, vibDelay, vibCents, vibAmp;
  bool accent;

  bool hasBuzz;
  Buzz buzz;

  // ── banco de filtros tipo Rings (Mutable Instruments, Emilie Gillet, MIT; rings/dsp/resonator.cc) ──
  // Metal, Madera y Marimba de Oaxaca. Mismo cálculo que el prototipo en JavaScript (tools/instrumento-overlay.html, fabricaRings).
  static const int RMAX = 24;
  int nRings;
  float rPf[RMAX], rQ[RMAX], rG[RMAX], rR[RMAX], rH[RMAX], rA[RMAX], rS1[RMAX], rS2[RMAX];
  float exG, exR, exH, exS1, exS2, exImp, malLp, malAmp, malA;
  // membrana del resonador (marimba de Oaxaca): ruido por la envolvente de la tecla, dos resonadores a 2,1 y 3,4 kHz
  bool hasMemb; float mB1, mB2, mD1, mD2, mP1, mP2, mQ1, mQ2, mTh, mCant;

  // engine-specific
  float tA, tB, bod, reg, lp;
  int trN;  // transient length
  Reso tok;
  float tokNivel, tokE, tokK;
  float satDrv, satNrm;
  bool latOn;
  float latAmt, latEa, latKa, latEd, latKd;
  Reso lat[3];
  bool latAbove;
  float latGate;

  // ── set-up helpers ────────────────────────────────────────────────────────
  float overtoneT() const { return 0.6f + 0.4f * vel; }  // accent: overtones ring longer
  float ksBright() const { return (vel - 1.0f) * 0.2f; }  // accent: brighter string
  float ksNoise() const { return 0.5f + 0.5f * vel; }     // accent: more nail
  float ksT60() const { return 0.85f + 0.15f * vel; }     // accent: rings a little longer

  void addMode(float f, float g, float tRel, uint8_t kind) {
    if (nModes >= MAX_MODES || f > sr * 0.45f || f <= 0.0f || g <= 0.0f) return;
    if (kind == OVER) g *= 1.0f + ORG_PARC * rng.bip();  // organic: overtone balance
    Mode& m = modes[nModes++];
    float w = 2.0f * PI_F * f / sr;
    m.cw = cosf(w);
    m.g = g * sinf(w);
    m.t60 = tRel * NOTE_SEC * (kind == OVER ? overtoneT() : 1.0f);
    m.kind = kind;
    m.y1 = m.y2 = 0.0f;
    // coefficients right away: a warp lookahead may run source() before
    // setDecay (the pizzicato is the first modal engine with a warp)
    float r = expf(-6.91f / (m.t60 * sr));
    m.a1 = 2.0f * r * m.cw;
    m.a2 = -r * r;
  }
  void makeBurst(float sec, float cut) {
    cut = fminf(1.9f, cut);
    burstLen = (int)lrintf(sr * sec);
    if (burstLen < 8) burstLen = 8;
    if (burstLen > EXC_MAX) burstLen = EXC_MAX;
    float l = 0.0f;
    for (int i = 0; i < burstLen; i++) {
      l += cut * (rng.bip() - l);
      exc[i] = l * (0.5f + 0.5f * cosf(PI_F * i / burstLen));
    }
  }
  KsString* addString(float f, float pos, float bright, float t60, float g, float det, float noise, float delayMs) {
    if (nStr >= MAX_STR) return nullptr;
    KsString& s = str[nStr];
    pos *= 1.0f + ORG_POS * rng.bip();      // organic: pluck point
    noise *= 1.0f + ORG_NAIL * rng.bip();   // organic: fingertip or nail
    int used = s.init(rng, mem, memLeft, sr, f, pos, clampf(bright, 0.0f, 1.0f), t60, g, det, noise, delayMs);
    if (!used) return nullptr;
    mem += used; memLeft -= used; nStr++;
    return &s;
  }
  void setMellow(float fc0, float fc1, float tau) {
    hasMellow = true;
    mFc0 = fc0; mFc1 = fc1; mE = 1.0f; mz = 0.0f;
    mDecay16 = expf(-16.0f / (tau * sr));
    mA = expf(-2.0f * PI_F * fc0 / sr);
  }
  // bend: rises to bendCents at bendTime (s) and falls back, width bendWidth (s)
  void setWarp(float glideCents, float tau, float bendCents, float bendTime = 0.18f, float bendWidth = 0.12f) {
    hasWarp = true;
    glideC = glideCents; glideE = 1.0f; glideK = expf(-1.0f / (tau * sr));
    bendC = bendCents; bendT = bendTime; bendW = bendWidth;
  }

  // ── engines ───────────────────────────────────────────────────────────────
  void setupHandpan() {
    float a = hpmBrillo(0.5f); a += (2.40f - a) * vel * 0.7f;
    float parc = hpmParc(0.5f); parc += (3.60f - parc) * vel * 0.7f;
    const float tC = 0.30f;
    makeBurst(0.010f, 0.06f + a * 0.74f);
    addMode(freq, 1.0f, 0.60f, FUND);
    addMode(freq * 2.0f, 0.30f + parc * 0.45f, 0.90f, OVER);
    addMode(freq * 3.0f, 0.12f + parc * 0.40f, 0.60f, OVER);
    addMode(freq * 4.0f, parc * 0.18f, 0.35f, OVER);
    addMode(freq * 5.9f, parc * 0.10f, 0.20f, OVER);
    float dHz = 2.5f + tC * 4.0f;
    addMode(freq + dHz, tC * 0.70f, 0.75f, FUND);
    addMode(freq * 3.0f + dHz, (0.12f + parc * 0.4f) * tC * 0.8f, 0.75f, OVER);
  }
  void setupHandpanGu() {
    float a = hpmBrillo(0.5f); a += (2.40f - a) * vel * 0.7f;
    float parc = hpmParc(0.5f); parc += (3.60f - parc) * vel * 0.7f;
    const float tC = 0.30f;
    makeBurst(0.010f, 0.06f + a * 0.74f);
    float jit = rng.bip() * 2.0f;  // whole-note jitter, cents
    auto det = [&](float c) { return powf(2.0f, (jit + c) / 1200.0f); };
    addMode(freq * 1.0f * det(0),   1.0f,                 0.46f, FUND);
    addMode(freq * 2.0f * det(-5),  0.30f + parc * 0.45f, 0.70f, OVER);
    addMode(freq * 3.0f * det(0),   0.12f + parc * 0.40f, 0.90f, OVER);
    addMode(freq * 4.0f * det(-15), parc * 0.18f,         0.80f, OVER);
    addMode(freq * 5.9f * det(-15), parc * 0.10f,         0.24f, OVER);
    addMode(60.0f * det(0), 0.35f * vel * vel, 0.20f, BODY);  // gu cavity
    addMode((freq + 6.0f) * det(0), tC * 0.70f, 0.75f, FUND);
    addMode((freq * 3.0f + 11.6f) * det(0), (0.12f + parc * 0.4f) * tC * 0.8f, 0.75f, OVER);
    // sympathetic pads of a D3 Kurd handpan, fixed pitches
    static const float kurd[9] = {146.83f, 220.00f, 233.08f, 261.63f, 293.66f, 329.63f, 349.23f, 392.00f, 440.00f};
    float symG = 0.06f * (0.5f + 0.5f * vel);
    for (int i = 0; i < 9; i++) addMode(kurd[i], symG, 0.65f, FUND);
    // "tok" of the dome: noise burst through a 280 Hz resonator
    tok.set(sr, 280.0f, expf(-PI_F * 280.0f / (5.0f * sr)));
    tokNivel = 0.20f * (0.6f + 0.4f * vel);
    tokE = 1.0f; tokK = expf(-1.0f / (sr * 0.012f));
    trN = (int)lrintf(sr * 0.04f);
  }
  void setupGamelan() {
    float a = hpmBrillo(0.5f); a += (2.40f - a) * vel * 0.7f;
    float parc = hpmParc(0.5f); parc += (3.60f - parc) * vel * 0.7f;
    addMode(freq,          1.0f,                 0.90f, FUND);
    addMode(freq * 2.756f, 0.10f + parc * 0.35f, 0.18f, OVER);
    addMode(freq * 3.01f,  0.05f + parc * 0.15f, 0.30f, OVER);
    addMode(freq * 5.404f, 0.04f + parc * 0.18f, 0.10f, OVER);
    addMode(freq * 5.0f,   0.03f + parc * 0.08f, 0.12f, OVER);
    float dHz = hpmCurve(0.5f, 0.50f, 1.00f) * 8.0f;  // ombak 4 Hz
    addMode(freq + dHz,          0.5f,                          0.85f, FUND);
    addMode(freq * 2.756f + dHz, (0.10f + parc * 0.35f) * 0.5f, 0.18f, OVER);
    makeBurst(0.006f, 0.06f + a * 0.74f);
  }
  void setupGambali() {
    float bri = hpmBrillo(0.5f); bri += (2.40f - bri) * vel * 0.7f;
    float parc = hpmParc(0.5f); parc += (3.60f - parc) * vel * 0.7f;
    float j = (float)(sin((double)freq * 91.7) * 0.5 + 0.5);
    float pj = 4.75f + j * 0.45f;
    addMode(freq,                       1.0f,                 0.90f, FUND);
    addMode(freq * (2.6f + j * 0.2f),   0.25f + parc * 0.30f, 0.55f, OVER);
    addMode(freq * pj,                  0.10f + parc * 0.20f, 0.40f, OVER);
    addMode(freq * (pj + 0.14f),        0.10f + parc * 0.20f, 0.40f, OVER);
    addMode(freq * (8.7f + j * 0.8f),   parc * 0.06f,         0.25f, OVER);
    addMode(freq * (15.8f + j * 1.6f),  parc * 0.04f,         0.25f, OVER);
    addMode(freq + hpmCurve(0.5f, 0.65f, 1.00f) * 10.0f, 0.5f, 0.85f, FUND);  // ombak 6.5 Hz
    makeBurst(0.002f, 0.10f + bri * 0.80f);
  }
  void setupBalafon() {
    float bri = hpmBrillo(0.5f); bri += (2.40f - bri) * vel * 0.7f;
    float parc = hpmParc(0.5f); parc += (3.60f - parc) * vel * 0.7f;
    addMode(freq,          1.0f,                 0.90f, FUND);
    addMode(freq * 2.756f, 0.10f + parc * 0.30f, 0.25f, OVER);
    addMode(freq * 5.404f, 0.05f + parc * 0.14f, 0.12f, OVER);
    addMode(freq * 8.933f, 0.03f + parc * 0.07f, 0.07f, OVER);
    makeBurst(0.008f, 0.05f + bri * 0.50f);
    hasBuzz = true; buzz.init(sr, 0.5f, BUZZ_MIR);
  }
  void likembeModes() {
    float bri = hpmBrillo(0.5f); bri += (2.40f - bri) * vel * 0.7f;
    float parc = hpmParc(0.5f); parc += (3.60f - parc) * vel * 0.7f;
    float j = (float)(sin((double)freq * 127.1) * 0.5 + 0.5);
    addMode(freq,                       1.0f,                 0.95f, FUND);
    addMode(freq * (4.6f + j * 0.9f),   0.08f + parc * 0.16f, 0.10f, OVER);
    addMode(freq * (13.2f + j * 1.6f),  0.03f + parc * 0.08f, 0.05f, OVER);
    addMode(150.0f + freq * 0.22f,      0.10f,                0.06f, BODY);
    makeBurst(0.003f, 0.10f + bri * 0.60f);
  }
  void setupLikembe() {
    likembeModes();
    hasBuzz = true; buzz.init(sr, 0.5f, BUZZ_MACH);
  }
  void setupMbira() {
    const float tC = 0.55f;
    likembeModes();
    satDrv = 1.35f + 0.5f * 0.5f; satNrm = tanhf(satDrv);
    float rPres = hash01(freq * 0.7), rLen = hash01(freq * 1.31), rAmt = hash01(freq * 2.17);
    latOn = accent || rPres > 0.32f;  // about two notes in three carry the tins; accents always
    latAmt = (1.5f + tC * 2.6f) * (0.55f + rAmt * 0.9f) * (accent ? 1.5f : 1.0f);
    latEa = 1.0f; latKa = expf(-1.0f / (0.008f * sr));
    latEd = 1.0f; latKd = expf(-1.0f / (((0.16f + tC * 0.4f) * (0.5f + rLen * 1.5f)) * (accent ? 1.6f : 1.0f) * sr));
    lat[0].set(sr, 3300.0f, 0.975f); lat[1].set(sr, 5600.0f, 0.975f); lat[2].set(sr, 7800.0f, 0.975f);
    latAbove = false; latGate = 1.0f;
  }
  void setupSanza() {
    const float tC = 0.3f;
    tA = 0.5f; tB = 0.5f;
    float tf = fminf(0.95f, 1.0f / NOTE_SEC);
    float bri = 0.20f + tA * 0.30f + vel * 0.08f;
    bod = 0.5f + tB * 0.7f;
    float beatHz = 0.3f + tC * 0.9f;
    float jd = (float)sin((double)freq * 53.3);
    float f0 = freq * powf(2.0f, jd * 12.0f / 1200.0f);
    float j = (float)(sin((double)freq * 127.1) * 0.5 + 0.5);
    addMode(f0,                      1.0f,                tf,         FUND);
    addMode(f0 + beatHz,             0.35f,               tf * 0.9f,  FUND);
    addMode(f0 * (3.6f + j * 0.5f),  0.11f + bod * 0.06f, tf * 0.22f, OVER);
    addMode(f0 * (5.0f + j * 0.4f),  0.07f + bod * 0.04f, tf * 0.16f, OVER);
    addMode(300.0f, 0.20f * bod, 0.040f, BODY);
    addMode(500.0f, 0.12f * bod, 0.030f, BODY);
    makeBurst(0.004f, 0.10f + bri * 0.35f);
    setMellow(clampf(f0 * 8.0f, 2200.0f, 4500.0f), clampf(f0 * 5.0f, 1400.0f, 2600.0f), 0.05f);
    peaks[nPeaks++].set(sr, 300.0f, 1.0f, 3.0f * bod);
    trN = (int)lrintf(sr * 0.030f);
    lp = 0.0f;
    hasBuzz = true; buzz.init(sr, accent ? 0.6f : 0.15f, BUZZ_MIR, accent ? BUZZ_BOOST : 1.0f);  // accent: the membrane wakes up
  }
  void setupRonroco(float f, float a, float b, float c) {
    float bright = 0.36f + a * 0.48f + 0.10f + (vel - 1.0f) * 0.30f;
    float pos = 0.34f - a * 0.06f;
    float oct = (0.50f + b * 0.58f) * (0.7f + 0.3f * vel);
    float nz = ksNoise();
    float t60 = fmaxf(0.4f, fminf(NOTE_SEC * 0.95f, 4.2f * powf(300.0f / f, 0.35f))) * ksT60();
    float beatHz = 0.5f + c * 1.0f;
    float bc = 1200.0f * log2f((f + beatHz) / f);
    addString(f, pos, bright, t60 * 0.92f, 0.42f, -bc / 2, 0.13f * nz, 0.0f);
    addString(f, pos + 0.09f, bright * 0.9f, t60 * 1.22f, 0.34f, bc / 2, 0.16f * nz, 1.5f);
    addString(f * 2.0f, pos, fminf(1.0f, bright * 0.95f), t60 * 0.85f, 0.55f * oct, bc * 0.5f, 0.12f * nz, 0.0f);
    addString(f, pos * 0.5f, fminf(1.0f, bright * 1.4f), t60 * 0.9f, 0.010f + a * 0.008f, 0.0f, 0.10f * nz, 0.0f);
    peaks[nPeaks++].set(sr, 250.0f, 1.2f, 3.0f);
    peaks[nPeaks++].set(sr, 430.0f, 1.5f, 2.1f);
    peaks[nPeaks++].set(sr, 1100.0f, 1.0f, -0.6f);
    peaks[nPeaks++].set(sr, 3400.0f, 0.7f, 3.8f);
    float nylFc = clampf(f * 12.0f, 4200.0f, 7500.0f);
    setMellow(nylFc * 1.2f, nylFc, 0.06f);
    onsetN = (int)lrintf(sr * 0.015f);
  }
  void setupKora() {
    const float a = 0.55f, b = 0.5f, c = 0.35f;
    float bright = fminf(1.0f, 0.30f + a * 0.32f + vel * 0.10f) + ksBright();
    float t60 = fmaxf(0.5f, fminf(NOTE_SEC * 0.95f, 3.2f * powf(280.0f / freq, 0.3f))) * ksT60();
    float bc = 1200.0f * log2f((freq + 0.5f) / freq), nz = ksNoise();
    addString(freq, 0.11f, bright,         t60 * 0.92f, 0.50f, -bc / 2, 0.22f * nz, 0.0f);
    addString(freq, 0.11f, bright * 0.97f, t60 * 1.22f, 0.34f, bc / 2,  0.22f * nz, 0.0f);
    setWarp(14.0f + vel * 16.0f, 0.07f, 0.0f);
    float body = 0.5f + b * 0.5f;
    peaks[nPeaks++].set(sr, 170.0f, 1.0f, 4.5f * body);
    peaks[nPeaks++].set(sr, 330.0f, 0.9f, 2.5f * body);
    peaks[nPeaks++].set(sr, 1800.0f, 1.3f, -14.0f);
    peaks[nPeaks++].set(sr, 2800.0f, 1.1f, 7.0f);
    float nylFc = clampf(freq * 11.0f, 3200.0f, 7000.0f);
    setMellow(nylFc * 1.25f, nylFc, 0.06f);
    // The bank adds the nyenyemo (bridge rings) here with buzz.init(sr, c,
    // BUZZ_NYEN). Left out on Melon at JKO's request: too loud in the mix.
    (void)c;
  }
  void setupKoto() {
    const float a = 0.55f, b = 0.5f, c = 0.25f;
    float bright = fminf(1.0f, 0.28f + a * 0.35f + vel * 0.12f) + ksBright();
    float t60 = NOTE_SEC * 0.85f * ksT60();
    float bc = 1200.0f * log2f((freq + 0.6f) / freq), nz = ksNoise();
    addString(freq, 0.185f, bright,         t60 * 0.92f, 0.50f, -bc / 2, 0.35f * nz, 0.0f);
    addString(freq, 0.185f, bright * 0.97f, t60 * 1.18f, 0.34f, bc / 2,  0.35f * nz, 0.0f);
    if (accent)  // oshide: the string pressed behind the bridge, a semitone up and back
      setWarp(10.0f + vel * 10.0f, 0.055f, 100.0f, 0.08f, 0.05f);
    else
      setWarp(10.0f + vel * 10.0f, 0.055f, c * 80.0f);
    trN = (int)lrintf(sr * 0.002f); if (trN < 8) trN = 8;
    lp = 0.0f;
    peaks[nPeaks++].set(sr, 893.0f, 1.4f, -16.0f);
    peaks[nPeaks++].set(sr, 1550.0f, 0.9f, 7.0f + b * 5.0f);
    onsetN = (int)lrintf(sr * 0.005f);
  }
  void setupGuitarron() {
    const float a = 0.5f, b = 0.5f;
    reg = clampf((freq - 90.0f) / 240.0f, 0.0f, 1.0f);
    float bright = fminf(1.0f, 0.62f + reg * 0.22f + a * 0.14f + vel * 0.04f) + ksBright();
    const float pos = 0.15f;
    float t60 = NOTE_SEC * 0.9f * ksT60(), nz = ksNoise();
    float uNoise = (0.32f + reg * 0.23f) * nz;
    static const float uni[4][2] = {{-7, 1.20f}, {-2, 0.86f}, {3, 1.12f}, {8, 0.84f}};
    for (int k = 0; k < 4; k++)
      addString(freq, pos, bright, t60 * uni[k][1], 0.22f, uni[k][0], uNoise, k * 3.5f + rng.uni() * 2.0f);
    static const float oc[3][2] = {{-5, 1.15f}, {4, 0.88f}, {-1, 1.05f}};
    for (int k = 0; k < 3; k++)
      addString(freq * 2.0f, pos, fminf(1.0f, bright * 0.97f), t60 * 0.9f * oc[k][1], 0.20f + b * 0.08f, oc[k][0],
                0.55f * nz, 13.0f + k * 3.5f + rng.uni() * 2.0f);
    addString(freq * 3.0f, pos, bright, t60 * 0.85f, 0.09f, 3.0f, 0.55f * nz, 24.0f + rng.uni() * 2.0f);
    setWarp(7.0f + vel * 8.0f, 0.05f, 0.0f);
    trN = (int)lrintf(sr * 0.002f); if (trN < 6) trN = 6;
    lp = 0.0f;
    peaks[nPeaks++].set(sr, freq, 1.0f, -(6.0f + reg * 7.0f));
    float fcWarm = clampf(freq * 9.0f, 680.0f, 6500.0f);
    setMellow(fcWarm * 1.35f, fcWarm, 0.05f);
  }
  void setupDiablitos() {
    const float a = 0.5f, b = 0.5f;
    float bright = fminf(1.0f, 0.85f + a * 0.13f + vel * 0.02f) + ksBright();
    float t60 = NOTE_SEC * 0.95f * ksT60(), nz = ksNoise();
    static const float semis[4] = {0, 12, 19, 24}, det[4] = {-4, 3, -2, 5};
    for (int k = 0; k < 4; k++) {
      float strum = k * 10.0f + (rng.uni() * 4.0f - 2.0f);
      addString(freq * powf(2.0f, semis[k] / 12.0f), 0.13f, bright, t60 * (1.0f - k * 0.02f),
                0.24f * (0.8f + b * 0.4f), det[k], 0.5f * nz, fmaxf(0.0f, strum));
    }
  }
  // Pizzicato as a harmonic modal engine: one resonator per harmonic, each with
  // its own level and decay. Calibrated on the soft pizzicatos JKO marked in a
  // recording (0.28, 13.26, 13.50, 14.30 s): in a real string box every
  // harmonic dies at its own rate (the body radiates some regions faster), and
  // that uneven decay is what a Karplus-Strong string could not do.
  // Level by harmonic number (fingertip excitation, dB, mean of the references)
  // and decay by absolute frequency (body, dB/s, smoothed from the references).
  static float pizzRate(float f) {
    // dB/s over the first 20 dB of each harmonic. Above 600 Hz from pizzicato3
    // (violin E5): most partials ring 60-170 dB/s, some body regions die fast
    // (~2 kHz, ~3.3 kHz, ~5.9 kHz). Below 600 Hz from the first recording.
    static const float F[] = {60, 150, 270, 530, 659, 1317, 1976, 2634, 3293, 3952, 4610, 5269, 5927, 6586, 9000};
    static const float R[] = {50, 55, 65, 65, 61, 60, 350, 146, 300, 169, 141, 110, 350, 220, 300};
    const int n = sizeof(F) / sizeof(F[0]);
    if (f <= F[0]) return R[0];
    for (int i = 1; i < n; i++)
      if (f < F[i]) {
        float t = logf(f / F[i - 1]) / logf(F[i] / F[i - 1]);
        return R[i - 1] + (R[i] - R[i - 1]) * t;
      }
    return R[n - 1];
  }
  void setupPizz() {
    // levels in the first 30 ms of the attack, from pizzicato3.mp3 (violin E5,
    // strikes at 0.28, 1.32, 2.30, 6.20 s; JKO 2026-11-17): bright, the high
    // partials ring almost as long as the fundamental
    static const float LVL[18] = {0.0f, -3.0f, -20.0f, -9.0f, -13.0f, -22.0f, -28.0f, -27.0f, -38.0f,
                                  -49.0f, -52.0f, -55.0f, -53.0f, -56.0f, -61.0f, -63.0f, -66.0f, -70.0f};
    // Nasal body zone (JKO, strike at 0.28 s): partials that land near ~1.05 kHz
    // stay up (-25..-30 dB for 200-300 ms) and waver, like the resonance heard
    // when these strings are bowed. (A twin partial a few Hz away for roughness
    // was tried and removed: it sounded like a partial outside the note.)
    for (int k = 1; k <= 14; k++) {  // 15-18 sit at -60 dB or lower: not worth their cost
      float fk = freq * k;
      if (fk > 6000.0f) break;  // exact harmonics (a detune per partial made the attack sound airy)
      float lz = log2f(fk / PIZZ_NASAL_HZ) / 0.22f;
      float nas = (PIZZ_NASAL && k > 1) ? expf(-lz * lz) : 0.0f;  // 0..1, how deep in the nasal zone
      float lvl = LVL[k - 1] + (k > 1 ? (vel - 1.0f) * 4.0f * (k - 1) / 7.0f : 0.0f);  // harder strike: brighter
      lvl += PIZZ_NASAL_DB * nas;
      if (k >= 5) lvl += PIZZ_EDGE_DB;  // the pluck's edge: they must sound inside the 12 ms onset
      float rate = pizzRate(fk) * (1.0f - 0.75f * nas) * ((PIZZ_NASAL && k == 1) ? 0.6f : 1.0f) * (1.0f + 0.12f * rng.bip());  // dB/s; the fundamental's tail is slow
      float t60 = 60.0f / rate, g = powf(10.0f, lvl / 20.0f);
      addMode(fk, g, t60 / NOTE_SEC, k == 1 ? FUND : OVER);
      if (PIZZ_NASAL && k == 1)  // two-stage fundamental: a quick first drop of ~8 dB, then the slow tail
        addMode(fk, g * 1.5f, (60.0f / 260.0f) / NOTE_SEC, FUND);
    }
    // clean excitation: a short smooth pulse (a noise burst gave each harmonic a
    // random level and an airy attack); the fingertip is the 12 ms onset below
    burstLen = 6;
    for (int i = 0; i < burstLen; i++) exc[i] = 0.5f - 0.5f * cosf(2.0f * PI_F * (i + 1) / (burstLen + 1));
    trN = (int)lrintf(sr * 0.014f);
    // the box hardly radiates the lowest fundamentals (cello / double bass)
    peaks[nPeaks++].setHP(sr, 150.0f, 0.6f);
    peaks[nPeaks++].setHP(sr, 150.0f, 0.6f);
    onsetN = (int)lrintf(sr * PIZZ_ONSET_MS / 1000.0f);  // fingertip: 10-20 ms rise measured
    // gut string pulled by the finger: starts a few cents sharp and settles
    setWarp(PIZZ_GLIDE * (0.7f + 0.3f * vel), 0.06f, 0.0f);
    vibOn = PIZZ_VIB_CENTS > 0.0f;
    vibPh = 0.0f; vibCents = 0.0f; vibAmp = 1.0f;
    vibR0 = 5.5f + 1.5f * rng.uni();                        // Hz at the start
    vibR1 = 2.5f + 1.0f * rng.uni();                        // Hz it slows down to
    vibDepth = PIZZ_VIB_CENTS * (0.6f + 0.6f * rng.uni());  // cents
    vibDelay = 0.07f + 0.09f * rng.uni();                   // s after the pluck
  }
  void setupSantur() {
    const float a = 0.5f, b = 0.45f, c = 0.5f;
    float bright = fminf(1.0f, 0.80f + a * 0.16f + vel * 0.04f) + ksBright();
    float det = 1.2f + b * 4.0f;
    float t60 = NOTE_SEC * 0.9f * ksT60(), nz = ksNoise();
    static const float spread[4] = {-1.5f, -0.5f, 0.6f, 1.4f};
    for (int k = 0; k < 4; k++)
      addString(freq, 0.18f + k * 0.008f, fminf(1.0f, bright * (1.0f - k * 0.015f)), t60 * (1.0f - k * 0.01f),
                0.28f, spread[k] * det, 0.75f * nz, 0.0f);
    trN = (int)lrintf(sr * 0.0012f); if (trN < 6) trN = 6;
    peaks[nPeaks++].set(sr, freq * 2.0f, 1.2f, 11.0f);
    KsString* h;
    if ((h = addString(freq * 1.5f, 0.2f, bright * 0.7f, t60 * 1.1f, 0.09f * c, 0.0f, 0.5f, 0.0f))) h->bypass = true;
    if ((h = addString(freq * 2.0f, 0.2f, bright * 0.7f, t60 * 1.1f, 0.06f * c, 0.0f, 0.5f, 0.0f))) h->bypass = true;
  }

  // rigidez de los parciales según Structure (lut_stiffness de Rings)
  static float ringsRigidez(float st) {
    if (st < 0.25f) return -(0.25f - st) * 0.25f;
    if (st < 0.3f) return 0.0f;
    if (st < 0.9f) { float g = (st - 0.3f) / 0.6f; return 0.01f * powf(10.0f, g * 2.005f) - 0.01f; }
    float g = (st - 0.9f) / 0.1f; return 1.5f - cosf(g * g * PI_F) / 2.0f;
  }
  static inline float svfStep(float g, float r, float h, float x, float& s1, float& s2, float& lp) {
    float hp = (x - (r + g) * s1 - s2) * h, bp = g * hp + s1;
    s1 = g * hp + bp; lp = g * bp + s2; s2 = g * bp + lp;
    return bp;
  }
  void ringsCoef(int i, float qMul) {
    float q = 1.0f + rPf[i] * rQ[i] * qMul;
    float g = tanf(PI_F * fminf(rPf[i], 0.499f)), r = 1.0f / q;
    rG[i] = g; rR[i] = r; rH[i] = 1.0f / (1.0f + r * g + g * g);
  }
  // estructura, brillo (brightness del parche), pos (toma), rel (T60 de la fundamental en 220 Hz; la ley de registro lo escala),
  // res/resT (resonador de la tecla: peso y veces el T60), mazo (golpe de mazo), memb (cantidad de zumbido de la membrana)
  void setupRings(float estructura, float brillo, float pos, float rel, float res, float resT, float mazo, float memb) {
    float f0 = freq / sr;
    float relSec = rel * clampf(powf(220.0f / freq, 0.4f), 0.35f, 2.2f);
    float q = fmaxf(60.0f, relSec * sr * PI_F / 6.91f);
    float q0 = q;
    float rig = ringsRigidez(estructura), est = 1.0f, arm = f0;
    float att = powf(1.0f - estructura, 8.0f);
    float b = brillo * brillo * (1.0f - 0.2f * att);
    float qLoss = b * (2.0f - b) * 0.85f + 0.15f;
    float qRate = estructura * (2.0f - estructura) * 0.1f;
    nRings = 0;
    for (int i = 0; i < 64; i++) {
      float pf = arm * est;
      if (pf >= 0.49f) break;
      float t60 = 6.91f * (1.0f / (PI_F * pf) + q / PI_F) / sr;
      if ((i < 3 || t60 > 0.012f) && nRings < RMAX) {
        int k = nRings++;
        rPf[k] = pf; rQ[k] = q; rA[k] = 0.5f + 0.5f * cosf(2.0f * PI_F * pos * i);
        rS1[k] = rS2[k] = 0.0f; ringsCoef(k, 1.0f);
      }
      est += rig; rig *= rig < 0 ? 0.93f : 0.98f;
      qLoss += qRate * (1.0f - qLoss); arm += f0; q *= qLoss;
    }
    if (res > 0.0f && nRings < RMAX) {            // resonador de la tecla: un modo más en f0, de mayor Q
      int k = nRings++; float qr = q0 * resT;
      rPf[k] = f0; rQ[k] = qr; rA[k] = res * (1.0f + f0 * q0) / (1.0f + f0 * qr);
      rS1[k] = rS2[k] = 0.0f; ringsCoef(k, 1.0f);
    }
    // excitación: impulso por un pasabajos (Q 1,5) a f0·2^((c−0,5)·8), c = b(2−b)
    float c = brillo * (2.0f - brillo), fcEx = fminf(f0 * powf(2.0f, (c - 0.5f) * 8.0f), 0.499f);
    exImp = 0.25f * powf(2.0f, fcEx * fcEx * 2.0f) / fcEx;
    exG = tanf(PI_F * fcEx); exR = 1.0f / 1.5f; exH = 1.0f / (1.0f + exR * exG + exG * exG); exS1 = exS2 = 0.0f;
    burstLen = (int)fminf(4096.0f, ceilf(14.0f * 1.5f / (PI_F * fcEx)) + 16.0f);
    // golpe de mazo: ruido de 12 ms con pasabajos a ~5·f0
    trN = mazo > 0.0f ? (int)(sr * 0.012f) : 0; malAmp = mazo; malLp = 0.0f;
    malA = fminf(0.9f, 2.0f * PI_F * fminf(freq * 5.0f, 4000.0f) / sr);
    hasMemb = memb > 0.0f;
    if (hasMemb) {
      float w1 = 2.0f * PI_F * 2100.0f / sr, w2 = 2.0f * PI_F * 3400.0f / sr, r1 = 0.92f, r2 = 0.93f;
      mB1 = 2.0f * r1 * cosf(w1); mB2 = -r1 * r1; mD1 = 2.0f * r2 * cosf(w2); mD2 = -r2 * r2;
      mP1 = mP2 = mQ1 = mQ2 = 0.0f; mCant = memb; mTh = 0.06f / n2;
    }
  }
  void ringsDecay(float mul) { for (int i = 0; i < nRings; i++) ringsCoef(i, mul); }
  // cuencos tibetanos: modos de un cascarón (1, 2,71, 5,25, 8,7, 12,6), cada uno un par casi igual (el batido)
  void setupCuencos() {
    static const float R[5] = {1.0f, 2.71f, 5.25f, 8.7f, 12.6f}, A[5] = {1.0f, 0.55f, 0.3f, 0.16f, 0.08f}, CAIDA[5] = {1.0f, 0.5f, 0.28f, 0.16f, 0.1f};
    const float dureza = 0.35f + 0.5f * 1.3f, split = 0.35f + 0.5f * 1.9f, rel = 2.5f;
    float t60 = fmaxf(0.3f, fminf(8.0f, rel * powf(220.0f / freq, 0.35f)));
    for (int k = 0; k < 5; k++) {
      float fk = freq * R[k], ak = A[k] * fminf(2.2f, powf(dureza, k * 0.9f)), dk = split * powf(R[k], 0.6f);
      for (int j = 0; j < 2; j++) {
        float f = fk + (j ? 0.5f : -0.5f) * dk, T = t60 * CAIDA[k] * (j ? 1.02f : 0.98f);
        addMode(f, ak * (j ? 0.5f : 1.0f), T / NOTE_SEC, k == 0 ? FUND : OVER);
      }
    }
    makeBurst(0.003f, 0.08f + 0.5f * 0.6f);
  }

  void start(float sampleRate, uint8_t engine, float f, float v, uint32_t seed, float* arena, int arenaLeft,
             float gain1, float gain2, bool acc = false) {
    sr = sampleRate; eng = engine; freq = f; vel = v; rng.s = seed; accent = acc;
    n = ns = 0; nModes = nStr = nPeaks = 0; burstLen = 0; onsetN = 0; trN = 0;
    hasMellow = hasWarp = hasBuzz = latOn = vibOn = false; nRings = 0; hasMemb = false;
    satDrv = 0.0f; byp = 0.0f; lastA = 0.0f; lp = 0.0f;
    mem = arena; memLeft = arenaLeft;
    n1 = gain1; n2 = gain2;
    switch (eng) {
      case HANDPAN:    setupHandpan(); break;
      case HANDPAN_GU: setupHandpanGu(); break;
      case GAMELAN:    setupGamelan(); break;
      case GAMBALI:    setupGambali(); break;
      case BALAFON:    setupBalafon(); break;
      case LIKEMBE:    setupLikembe(); break;
      case SANZA:      setupSanza(); break;
      case MBIRA:      setupMbira(); break;
      case RONROCO:    setupRonroco(freq, 0.35f, 0.6f, 0.4f); break;
      case CHARANGO:   setupRonroco(freq * 2.0f, 0.95f, 0.65f, 0.4f); break;
      case KORA:       setupKora(); break;
      case KOTO:       setupKoto(); break;
      case GUITARRON:  setupGuitarron(); break;
      case DIABLITOS:  setupDiablitos(); break;
      case PIZZ:       setupPizz(); break;
      case METAL:      setupRings(0.78f, 0.45f, 0.12f, 2.5f, 0.0f, 1.0f, 0.0f, 0.0f); break;
      case MADERA:     setupRings(0.91f, 0.40f, 0.22f, 0.75f, 0.0f, 1.0f, 0.5f, 0.0f); break;
      case MARIMBA_OAX: setupRings(0.91f, 0.42f, 0.20f, 1.0f, 0.6f, 1.6f, 0.35f, 0.8f); break;
      case CUENCOS:    setupCuencos(); break;
      default:         setupSantur(); break;
    }
    if (hasWarp) {
      for (wIdx = 0; wIdx < WARP_LOOK; wIdx++) wbuf[wIdx & WARP_MASK] = source();
      lag = (float)WARP_LOOK;
    }
  }

  void setDecay(float mul) {
    // pizzicato: P2 starts at x0.12 (~120 ms) instead of x0.02 (JKO 2026-11-18:
    // the far left was far too short); the rest of the travel is spread up to x1
    if (eng == PIZZ) mul = PIZZ_MIN_DECAY + (1.0f - PIZZ_MIN_DECAY) * (mul - 0.02f) / 0.98f;
    for (int i = 0; i < nStr; i++) str[i].setDecay(mul);
    if (nRings) ringsDecay(mul);
    for (int i = 0; i < nModes; i++) {
      Mode& m = modes[i];
      float t = m.kind == BODY ? m.t60 : m.t60 * mul;
      float r = expf(-6.91f / (t * sr));
      m.a1 = 2.0f * r * m.cw;
      m.a2 = -r * r;
    }
  }

  // ── audio ─────────────────────────────────────────────────────────────────
  ESP_FAST float source() {
    float s = 0.0f;
    // drop trailing modes once they are silent (the pizzicato's high partials
    // die within ~150 ms; this keeps its cost high only in the attack)
    if (nModes > 1 && (ns & 255) == 255 && ns > burstLen) {
      Mode& last = modes[nModes - 1];
      if (fabsf(last.y1) + fabsf(last.y2) < 1e-6f) nModes--;
    }
    if (nModes) {
      float x = (ns < burstLen) ? exc[ns] : 0.0f;
      for (int i = 0; i < nModes; i++) {
        Mode& m = modes[i];
        float y = x + m.a1 * m.y1 + m.a2 * m.y2;
        m.y2 = m.y1; m.y1 = y;
        s += y * m.g;
      }
    }
    if (nRings > 1 && (ns & 255) == 255 && ns > burstLen) {   // quita el último modo cuando ya no suena (evita números subnormales)
      if (fabsf(rS1[nRings - 1]) + fabsf(rS2[nRings - 1]) < 1e-7f) nRings--;
    }
    if (nRings) {
      float lp, x = 0.0f;
      if (ns < burstLen) { x = svfStep(exG, exR, exH, ns == 0 ? exImp : 0.0f, exS1, exS2, lp); x = lp * 0.125f; }
      for (int i = 0; i < nRings; i++) { float l2; s += rA[i] * svfStep(rG[i], rR[i], rH[i], x, rS1[i], rS2[i], l2); }
    }
    byp = 0.0f;
    for (int i = 0; i < nStr; i++) {
      float v = str[i].run();
      if (str[i].bypass) byp += v; else s += v;
    }
    ns++;
    return s;
  }

  // transients added before n1 and the body filters
  ESP_FAST float attack() {
    if (n >= trN) return 0.0f;
    if (nRings && malAmp > 0.0f) {                       // golpe de mazo de la madera y la marimba
      malLp += malA * (rng.bip() - malLp);
      return malAmp * (0.8f / n2) * malLp * expf(-(float)n / (0.0018f * sr));
    }
    switch (eng) {
      case HANDPAN_GU: {
        float src = n < burstLen ? rng.bip() : 0.0f;
        float e = tokE;
        tokE *= tokK;
        return tok.run(src) * tok.g * tokNivel * e;
      }
      case KOTO:
        lp += 0.9f * (rng.bip() - lp);
        return lp * 0.05f * (0.3f + vel * 0.7f) * (1.0f - (float)n / trN);
      case GUITARRON:
        lp += 0.5f * (rng.bip() - lp);
        return lp * 0.10f * (1.2f - reg * 0.5f) * (0.5f + vel * 0.5f) * (1.0f - (float)n / trN);
      case SANTUR:
        return rng.bip() * 0.10f * (0.5f + vel * 0.5f) * (1.0f - (float)n / trN);
      case PIZZ:
        // the fingertip's soft contact, fused with the string (no separate knock)
        return sinf(2.0f * PI_F * 300.0f * n / sr) * expf(-n / (sr * 0.003f)) * PIZZ_THUMP * (0.6f + vel * 0.4f);
      default:
        return 0.0f;
    }
  }

  // sanza: the finger's wooden "tuc" and the thump of the tongue base
  ESP_FAST float late() {
    if (eng != SANZA || n >= trN) return 0.0f;
    float s = 0.0f;
    int tucN = (int)(sr * 0.014f);
    if (n < tucN) {
      lp += 0.25f * (rng.bip() - lp);
      float e = 1.0f - (float)n / tucN;
      s += lp * 1.3f * e * e * (0.7f + tA * 0.5f);
    }
    float e2 = 1.0f - (float)n / trN;
    s += sinf(2.0f * PI_F * 165.0f * n / sr) * 0.22f * e2 * e2 * (0.6f + bod * 0.3f);
    return s;
  }

  ESP_FAST float process() {
    float s;
    if (hasWarp) {
      wbuf[wIdx & WARP_MASK] = source();
      int newest = wIdx++;
      float p = (float)newest - lag;
      int i0 = (int)p;
      float fr = p - (float)i0;
      s = wbuf[i0 & WARP_MASK] * (1.0f - fr) + wbuf[(i0 + 1) & WARP_MASK] * fr;
      float cents = glideC * glideE;
      glideE *= glideK;
      if (bendC != 0.0f && n < (int)(sr * (bendT + 3.0f * bendW))) {
        float t = (float)n / sr - bendT;
        cents += bendC * expf(-(t * t) / (bendW * bendW));
      }
      if (vibOn && (n & 15) == 0) {
        float t = (float)n / sr;
        float rate = vibR1 + (vibR0 - vibR1) * expf(-t / 0.5f);  // slows down
        vibPh += 2.0f * PI_F * rate * 16.0f / sr;
        float on = t < vibDelay ? 0.0f : fminf(1.0f, (t - vibDelay) / 0.2f);  // eases in
        float env = on * expf(-t / 1.2f);                                    // fades with the note
        vibCents = vibDepth * env * sinf(vibPh);
        vibAmp = 1.0f + 0.06f * env * sinf(vibPh + 0.6f);  // timbre/level moves with it (< 1 dB)
      }
      if (vibOn) cents += vibCents;
      lag -= cents * 0.000577623f;  // rate - 1 for small cent values
      if (lag < 1.0f) lag = 1.0f;
    } else {
      s = source();
    }
    s += attack();
    if (vibOn) s *= vibAmp;
    s *= n1;
    lastA = s;
    for (int i = 0; i < nPeaks; i++) s = peaks[i].run(s);
    if (hasMellow) {
      if ((n & 15) == 0) {
        mE *= mDecay16;
        mA = expf(-2.0f * PI_F * (mFc1 + (mFc0 - mFc1) * mE) / sr);
      }
      mz = (1.0f - mA) * s + mA * mz;
      s = mz;
    }
    s += byp;
    if (n < onsetN) s *= 0.5f - 0.5f * cosf(PI_F * n / onsetN);
    s += late();
    if (satDrv > 0.0f) s = tanhf(s * satDrv) / satNrm;
    if (latOn) {
      latEa *= latKa; latEd *= latKd;
      float env = (1.0f - latEa) * latEd;
      float a = fabsf(s), x = 0.0f;
      if (a > 0.045f) {
        if (!latAbove) {
          if (rng.uni() < 0.5f) latGate = rng.uni() < 0.85f ? 1.0f : 0.35f;
          x = (a - 0.045f) * (0.7f + 0.6f * rng.uni()) * latGate;
        }
        latAbove = true;
      } else latAbove = false;
      float r = lat[0].run(x) * lat[0].g + lat[1].run(x) * lat[1].g + lat[2].run(x) * lat[2].g;
      s += r * latAmt * env;
    }
    if (hasBuzz) s = buzz.run(s, rng);
    if (hasMemb) {
      float x = fmaxf(0.0f, fabsf(s) - mTh) * rng.bip() * mCant;
      float ya = x + mB1 * mP1 + mB2 * mP2; mP2 = mP1; mP1 = ya;
      float yb = x + mD1 * mQ1 + mD2 * mQ2; mQ2 = mQ1; mQ1 = yb;
      if (fabsf(mP1) + fabsf(mQ1) < 1e-20f) { mP1 = mP2 = mQ1 = mQ2 = 0.0f; }
      s += (ya + yb) * 0.12f;
    }
    n++;
    return s * n2;
  }
};

// Gains measured offline: n1 and n2 per engine, on a grid of pitch and strike.
static const int G_MIDI0 = 24, G_MIDI_STEP = 4, G_NMIDI = 16;  // 24..84
static const int G_NVEL = 5;                                    // vel 0, 0.5, 1, 1.5, 2
typedef float GainTable[NUM_ENGINES][G_NMIDI][G_NVEL][2];

static inline void gainLookup(const GainTable& tab, uint8_t eng, float freq, float vel, float& g1, float& g2) {
  float midi = 69.0f + 12.0f * log2f(freq / 440.0f);
  float x = clampf((midi - G_MIDI0) / G_MIDI_STEP, 0.0f, G_NMIDI - 1.001f);
  float y = clampf(vel / 0.5f, 0.0f, G_NVEL - 1.001f);
  int xi = (int)x, yi = (int)y;
  float fx = x - xi, fy = y - yi;
  for (int k = 0; k < 2; k++) {
    // interpolate in log2 so steep gain changes stay smooth
    float a = log2f(tab[eng][xi][yi][k]), b = log2f(tab[eng][xi + 1][yi][k]);
    float c = log2f(tab[eng][xi][yi + 1][k]), d = log2f(tab[eng][xi + 1][yi + 1][k]);
    float v = (a * (1 - fx) + b * fx) * (1 - fy) + (c * (1 - fx) + d * fx) * fy;
    (k == 0 ? g1 : g2) = exp2f(v);
  }
}

// One note: one or two engines that share the string memory.
struct Voice {
  Sub sub[2];
  uint8_t nSub;
  float w[2];
  float amp, level, sr;
  int n;
  int wait;  // samples of silence before the note starts (strum)
  float arena[ARENA];

  // accent: in a pair, play the second instrument (same strike and level)
  void noteOn(float sampleRate, uint8_t sound, float f, float v, bool accent, uint32_t seed, float decayMul,
              const GainTable& tab) {
    sr = sampleRate;
    const Sound& s = SOUNDS[sound];
    // organic: this strike's own strength, level and timing
    Rng org; org.s = seed ^ 0xA5A5F00Du;
    v = clampf(v * (1.0f + ORG_VEL * org.bip()), 0.0f, 2.0f);
    float orgLevel = 1.0f - ORG_LEVEL * org.uni();  // only down (0..-2 dB): no new peaks
    int orgWait = (int)(org.uni() * ORG_TIME_MS * sampleRate / 1000.0f);
    bool useB = accent && s.b != NO_ENGINE;
    uint8_t engs[2] = {(uint8_t)(useB ? NO_ENGINE : s.a), (uint8_t)(useB ? s.b : NO_ENGINE)};
    float ws[2] = {1.0f, 1.0f};
    nSub = 0;
    int used = 0;
    for (int k = 0; k < 2; k++) {
      if (engs[k] == NO_ENGINE || ws[k] < 0.01f) continue;
      float g1, g2;
      gainLookup(tab, engs[k], f, v, g1, g2);
      Sub& u = sub[nSub];
      uint32_t sd = seed + 7919u * k;
      u.start(sr, engs[k], f, v, sd, arena + used, ARENA - used, g1, g2, accent);
      if (u.nStr == 0) {
        // Modal engines: their level depends a lot on the random strike, so
        // the resonators of this very note (same seed) run for 25 ms to find
        // the peak; the gain after the level-dependent stage stays from the table.
        u.setDecay(decayMul);
        float pk = 0.0f;
        int len = (int)(sr * fmaxf(0.025f, 1.5f / f));  // at least 1.5 periods
        for (int i = 0; i < len; i++) pk = fmaxf(pk, fabsf(u.source()));
        // with a warp, start() already ran the first WARP_LOOK samples into
        // wbuf: the strike's highest peak is there
        if (u.hasWarp) for (int i = 0; i < WARP_LOOK; i++) pk = fmaxf(pk, fabsf(u.wbuf[i]));
        float g = 0.8f / fmaxf(pk, 1e-6f);
        // pizzicato: the body's high-pass thins the low notes; lift them part way back
        if (engs[k] == PIZZ && f < 200.0f) g *= fminf(2.0f, powf(200.0f / f, 0.8f));
        if (usesN1(engs[k])) g1 = g; else g2 = g;
        if (engs[k] == MBIRA) {
          // the tins are drawn per note, so the final level is measured too
          u.start(sr, engs[k], f, v, sd, arena + used, ARENA - used, g1, 1.0f, accent);
          u.setDecay(decayMul);
          pk = 0.0f;
          for (int i = 0; i < len; i++) pk = fmaxf(pk, fabsf(u.process()));
          g2 = 0.8f / fmaxf(pk, 1e-6f);
        }
        u.start(sr, engs[k], f, v, sd, arena + used, ARENA - used, g1, g2, accent);
      }
      for (int i = 0; i < u.nStr; i++) used += u.str[i].N;
      u.setDecay(decayMul);
      w[nSub++] = ws[k];
    }
    // P1 is mostly timbre (JKO 2026-11-18: it is always a knob, no CV): the level
    // moves only ~3 dB over the whole travel (0.7..1.0 up to strike 1.5). In a
    // single sound unaccented notes sit at x0.8, so an IN2 accent (+0.6 strike,
    // x1.0) is ~3 dB over an IN1 note at the centre. In a pair the accent is only
    // the change of instrument: both notes get the same strike and level.
    amp = (0.7f + 0.3f * fminf(1.0f, v / 1.5f)) * ((accent && !useB) ? 1.0f : 0.8f);
    amp *= orgLevel;
    level = 1.0f;
    n = 0;
    wait = orgWait;
  }
  void setDecay(float mul) { for (int k = 0; k < nSub; k++) sub[k].setDecay(mul); }
  ESP_FAST float process() {
    if (wait > 0) { wait--; return 0.0f; }
    float s = 0.0f;
    for (int k = 0; k < nSub; k++) s += sub[k].process() * w[k];
    s *= amp;
    float a = fabsf(s);
    level += (a - level) * (a > level ? 0.05f : 0.0005f);
    n++;
    return s;
  }
  bool finished() const { return n > (int)(sr * 0.15f) && level < 0.0002f; }
};

}  // namespace esp
