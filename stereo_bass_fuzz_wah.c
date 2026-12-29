// Copyright (C) 2026 Robert Amstadt
// SPDX-License-Identifier: GPL-3.0-only

// Looperlative Stereo Bass Fuzz Wah - a fuzz into a wah, for bass, swept by a
// pedal, by the playing, or by both at once. The wah is the one in Looperlative Bass Wah.
//
//     in --+-- fuzz -- gate -- wah --+-- Mix -- Level -- out
//          +-- note detector         |
//          +-------------------------+
//
// THE FUZZ comes first, so that the wah has harmonics to sweep through. It is one
// curve, u / sqrt(1 + u^2), a little off centre for even harmonics. Nothing filters the
// bass ahead of it: a curve that only rises keeps the fundamental, in phase with
// the clean bass, so the bottom survives both the fuzz and Mix.
//
// A curve this steep makes harmonics far above what the sample rate can hold, and
// they would come back as tones that are not in the music. So each sample is the
// average of the curve over the line from the last input to this one, which takes
// out most of what would land in the range of the bass. For this curve that average is simply
//
//     (a + b) / (sqrt(1 + a^2) + sqrt(1 + b^2))
//
// ITS LOUDNESS is that of the bass. A curve levels off at one fixed height, so a quiet
// bass would come out far louder than it went in, and more so with more Fuzz. Here
// that height follows the loudest recent notes. This also gives a quiet bass as
// much fuzz as a loud one. What Fuzz still adds to the loudness is taken off again.
//
// THE GATE AND THE SWEEP listen to the clean bass. After the fuzz a dying note, and
// the hiss after it, are as loud as a new one. The gate closes only the fuzz.
//
// THE FILTER is one two-pole state variable filter per channel. The wah is a
// sum of its bandpass and lowpass outputs:
//
//     H(s) = (lows w0^2 + band w0 s) / (s^2 + w0/Q s + w0^2)
//
// An ordinary wah is the bandpass alone and takes the bottom out of a bass. The
// usual cure, mixing in dry or separately filtered lows, puts a notch where the
// two are out of phase. Both terms here come out of the same filter, and with
// neither of them negative the sum has no notch at any setting. At Lows 100% the
// gain at the bottom is 1 wherever the pedal is. Adding dry signal (Mix) keeps
// that property.
//
// Both weights are tied together so that the height of the peak depends on Peak
// alone, not on Lows.
//
// THE AUTO SWEEP starts anew with every note and then closes over Decay, also while
// the note rings on. Bass notes ring for so long that a filter following their
// level hardly moves. How far a note opens the filter depends on how loud it is
// compared to the loudest recent ones, so the level of the instrument does not
// matter.
//
// Two levels are watched for new notes. The plain one catches a note after a gap. In
// a fast line there is none, and what gives a note away is the pluck: the highs of
// the string die away much sooner than the rest and come back with every note.
//
// A level is a peak over a window longer than one cycle of a low B. Anything
// shorter would follow the waveform itself, and take every cycle for a note.
//
//     position = Position + Auto * sweep * (what is left in that direction)

#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>

#include <lv2/core/lv2.h>

#define BASS_FUZZ_WAH_URI "http://looperlative.com/plugins/stereo_bass_fuzz_wah"

#define HEEL_HZ 150.0f
#define TOE_HZ 1600.0f
// Where the curve levels off, compared to the loudest recent notes, and how much
// the bass is amplified before that.
#define FUZZ_CEILING 0.56f
#define FUZZ_MAX_DB 40.0f
#define FUZZ_BIAS 0.3f
#define DB_TO_LOG2 0.16609640f
#define DC_HZ 5.0f

#define GATE_OFF_DB -80.0f
#define GATE_HYSTERESIS_DB 6.0f
#define GATE_OPEN_SECONDS 0.002f
#define GATE_CLOSE_SECONDS 0.012f     // to 1/e; 60 dB takes 7 times as long

#define MAX_Q 10.0f
#define PEAK_OVER_Q 1.1f

// The window is between 4 and 5 of these: 34 - 42 ms. A 31 Hz cycle is 32 ms.
#define BUCKETS 5
#define BUCKET_SECONDS 0.0085

// A note is a rise in level by this much...
#define NOTE_DB 3.0f
#define PLUCK_DB 4.0f
#define PLUCK_HZ 700.0f
// A pluck this far below the note is hiss.
#define PLUCK_RANGE_DB 40.0f
// The two notice the same note at different times; it is still one note.
#define SAME_NOTE_SECONDS 0.070f
// ...above the lowest recent level, which is forgotten at this speed, in dB/s.
#define FORGET_LOW_DB 40.0f
// Anything quieter than this is noise: in dBFS, and compared to the loudest.
#define NOISE_DB -60.0f
#define NOISE_BELOW_LOUDEST_DB 35.0f
// The loudest recent level is forgotten at these speeds, playing and not.
#define FORGET_LOUDEST_DB 2.0f
#define FORGET_LOUDEST_IDLE_DB 0.5f
#define LOUDEST_AT_START_DB NOISE_DB
#define SILENCE_DB -200.0f

// This much quieter than the loudest does not open the filter at all, at Sense 50%.
#define STRENGTH_RANGE_DB 30.0f
#define HOLD_SECONDS 0.020f
#define BYPASS_SECONDS 0.010f

typedef enum {
    PORT_ENABLED  = 0,
    PORT_FUZZ     = 1,
    PORT_GATE     = 2,
    PORT_POSITION = 3,
    PORT_AUTO     = 4,
    PORT_SENSE    = 5,
    PORT_DECAY    = 6,
    PORT_PEAK     = 7,
    PORT_LOWS     = 8,
    PORT_MIX      = 9,
    PORT_LEVEL    = 10,
    PORT_IN_L     = 11,
    PORT_IN_R     = 12,
    PORT_OUT_L    = 13,
    PORT_OUT_R    = 14,
    NUM_PORTS     = 15
} PortIndex;

typedef struct { float ic1, ic2; } Filter;

// A control on its way to a new setting: two one-poles in a row. One alone would
// start with a corner, which can be heard as a tick when a control jumps.
typedef struct { float first, value; } Smooth;

typedef struct {
    float bucket[BUCKETS];
    float peak;             // the largest of bucket[]
    float db;               // the same in dB
    float low_db;           // the lowest recent db
} Level;

typedef struct {
    void* port[NUM_PORTS];
    float rate;

    // envelope
    uint32_t bucket_index, bucket_pos, bucket_len;
    Level    whole, highs;
    float    pluck_hp[2][2];    // highpass states, per channel
    float    pluck_coefficient;
    float    loudest_db;    // the highest recent level
    uint32_t since_note;    // samples
    float    strength;      // 0..1, how far this note opens the filter
    float    contour;       // 1 at the start of a note, 0 once Decay is over
    uint32_t hold;          // samples until contour starts to fall
    float    env1, env2;    // 0..1, smoothed

    // fuzz, per channel
    float last[2];          // the last input to the curve
    float dc[2];
    float dc_coefficient;
    bool  gate_open;
    float gate;             // 0 closed .. 1
    float gate_up, gate_down;

    // smoothed controls
    Smooth fuzz_log2, trim_log2, loudest_log2, position, depth, q_log2, lows, mix, level;
    float swept;            // the position the filter is at, for the tests

    Filter filter[2];
    float  on;              // 0 bypassed .. 1
    bool   settled;         // false until the first run() after activate()

    float fast, slow;       // one-pole coefficients
} BassFuzzWah;

// Anything that is not a number ends up at lo.
static float
clamp(float x, float lo, float hi)
{
    return x > lo ? (x < hi ? x : hi) : lo;
}

static float
control(const BassFuzzWah* self, PortIndex port, float lo, float hi)
{
    return clamp(*(const float*)self->port[port], lo, hi);
}

static void
approach(float* value, float target, float coefficient)
{
    const float left = target - *value;
    *value = fabsf(left) < 1e-6f ? target : *value + left * coefficient;
}

static float
smooth(Smooth* s, float target, float coefficient)
{
    approach(&s->first, target, coefficient);
    approach(&s->value, s->first, coefficient);
    return s->value;
}

static LV2_Handle
instantiate(const LV2_Descriptor* descriptor, double rate,
            const char* bundle_path, const LV2_Feature* const* features)
{
    (void)descriptor;
    (void)bundle_path;
    (void)features;

    BassFuzzWah* self = calloc(1, sizeof(*self));
    if (!self) return NULL;

    self->rate       = (float)rate;
    self->bucket_len = (uint32_t)(rate * BUCKET_SECONDS) + 1;
    self->fast       = 1.0f - expf(-1.0f / (0.005f * self->rate));
    self->slow       = 1.0f - expf(-1.0f / (0.008f * self->rate));
    self->pluck_coefficient = 1.0f - expf(-2.0f * (float)M_PI * PLUCK_HZ / self->rate);
    self->dc_coefficient    = 1.0f - expf(-2.0f * (float)M_PI * DC_HZ / self->rate);
    self->gate_up           = 1.0f - expf(-1.0f / (GATE_OPEN_SECONDS * self->rate));
    self->gate_down         = 1.0f - expf(-1.0f / (GATE_CLOSE_SECONDS * self->rate));
    return self;
}

static void
connect_port(LV2_Handle instance, uint32_t port, void* data)
{
    BassFuzzWah* self = instance;
    if (port < NUM_PORTS) self->port[port] = data;
}

static void
activate(LV2_Handle instance)
{
    BassFuzzWah* self = instance;
    self->bucket_index = self->bucket_pos = 0;
    self->whole = self->highs = (Level){ .db = SILENCE_DB, .low_db = SILENCE_DB };
    for (int c = 0; c < 2; c++) self->pluck_hp[c][0] = self->pluck_hp[c][1] = 0.0f;
    self->since_note  = UINT32_MAX;
    self->loudest_db  = LOUDEST_AT_START_DB;
    self->strength = self->contour = 0.0f;
    self->hold = 0;
    self->env1 = self->env2 = 0.0f;
    self->filter[0] = self->filter[1] = (Filter){ 0.0f, 0.0f };
    self->last[0] = self->last[1] = FUZZ_BIAS;
    self->dc[0] = self->dc[1] = 0.0f;
    self->gate_open = false;
    self->gate = 0.0f;
    self->settled = false;
}

static void
set_peak(Level* l, float peak)
{
    if (peak == l->peak) return;
    l->peak = peak;
    l->db   = 20.0f * log10f(peak + 1e-10f);
}

static void
hear(Level* l, float x, uint32_t index)
{
    if (x > l->bucket[index]) l->bucket[index] = x;
    if (x > l->peak) set_peak(l, x);
}

static void
next_bucket(Level* l, uint32_t index)
{
    l->bucket[index] = 0.0f;    // the oldest one
    float peak = 0.0f;
    for (int i = 0; i < BUCKETS; i++)
        if (l->bucket[i] > peak) peak = l->bucket[i];
    set_peak(l, peak);
}

static bool
rose(Level* l, float by_db, float forget)
{
    l->low_db += forget;
    if (l->db < l->low_db) l->low_db = l->db;
    if (l->db <= l->low_db + by_db) return false;
    l->low_db = l->db;
    return true;
}

static void
detect(BassFuzzWah* self, const float x[2])
{
    float highs = 0.0f;
    for (int c = 0; c < 2; c++) {
        float* hp = self->pluck_hp[c];
        hp[0] += (x[c] - hp[0]) * self->pluck_coefficient;
        const float once = x[c] - hp[0];
        hp[1] += (once - hp[1]) * self->pluck_coefficient;
        highs = fmaxf(highs, fabsf(once - hp[1]));
    }
    hear(&self->whole, fmaxf(fabsf(x[0]), fabsf(x[1])), self->bucket_index);
    hear(&self->highs, highs, self->bucket_index);

    if (++self->bucket_pos >= self->bucket_len) {
        self->bucket_pos   = 0;
        self->bucket_index = (self->bucket_index + 1) % BUCKETS;
        next_bucket(&self->whole, self->bucket_index);
        next_bucket(&self->highs, self->bucket_index);
    }
}

// The sweep, 0..1. `fall` is what Decay takes off per sample.
static float
sweep(BassFuzzWah* self, float sense_db, float fall)
{
    const float db     = self->whole.db;
    const float second = 1.0f / self->rate;

    const bool playing = db > NOISE_DB && db > self->loudest_db - NOISE_BELOW_LOUDEST_DB;
    self->loudest_db -= (playing ? FORGET_LOUDEST_DB : FORGET_LOUDEST_IDLE_DB) * second;
    if (self->loudest_db < NOISE_DB) self->loudest_db = NOISE_DB;
    if (db > self->loudest_db) self->loudest_db = db;

    const float forget  = FORGET_LOW_DB * second;
    const bool  louder  = rose(&self->whole, NOTE_DB, forget);
    const bool  plucked = rose(&self->highs, PLUCK_DB, forget) &&
                          self->highs.db > fmaxf(NOISE_DB, db - PLUCK_RANGE_DB);
    if (self->since_note < UINT32_MAX) self->since_note++;
    if (playing && (louder || plucked) &&
        self->since_note > (uint32_t)(SAME_NOTE_SECONDS * self->rate)) {
        self->since_note = 0;
        self->strength = 0.0f;
        self->contour  = 1.0f;
        self->hold     = (uint32_t)(HOLD_SECONDS * self->rate);
    }

    // The level still rises for a while after the note has been noticed.
    const float strength =
        clamp(1.0f + (db - self->loudest_db + sense_db) / STRENGTH_RANGE_DB, 0.0f, 1.0f);
    if (strength > self->strength) self->strength = strength;

    if (self->hold) self->hold--;
    else self->contour = fmaxf(self->contour - fall, 0.0f);
    return self->strength * self->contour;
}

// The average of the curve between two inputs.
static float
curve(float a, float b)
{
    return (a + b) / (sqrtf(1.0f + a * a) + sqrtf(1.0f + b * b));
}

// Makes up for how much louder Fuzz sounds as it is turned up. Fitted to a bass line at
// the default settings, halfway between the A and B weightings of the ear.
static float
fuzz_trim_db(float amount)
{
    return 1.0f - 6.7f * (1.0f - expf(-3.0f * amount));
}

static float
fuzz(BassFuzzWah* self, int c, float x, float gain, float ceiling)
{
    const float u = FUZZ_BIAS + x * gain / ceiling;
    const float y = ceiling * (curve(self->last[c], u) - curve(FUZZ_BIAS, FUZZ_BIAS));
    self->last[c] = u;
    self->dc[c] += (y - self->dc[c]) * self->dc_coefficient;
    return y - self->dc[c];
}

static void
move_gate(BassFuzzWah* self, float threshold_db)
{
    const float db = self->whole.db;
    if (threshold_db <= GATE_OFF_DB || db > threshold_db) self->gate_open = true;
    else if (db < threshold_db - GATE_HYSTERESIS_DB) self->gate_open = false;
    approach(&self->gate, self->gate_open ? 1.0f : 0.0f,
             self->gate_open ? self->gate_up : self->gate_down);
}

static float
wah(Filter* f, float x, float g, float k, float band, float lows)
{
    const float a1 = 1.0f / (1.0f + g * (g + k));
    const float a2 = g * a1;
    const float a3 = g * a2;
    const float v3 = x - f->ic2;
    const float bp = a1 * f->ic1 + a2 * v3;
    const float lp = f->ic2 + a2 * f->ic1 + a3 * v3;
    f->ic1 = 2.0f * bp - f->ic1;
    f->ic2 = 2.0f * lp - f->ic2;
    return band * bp + lows * lp;
}

// What the filter and the detector get to hear: never anything that would stay
// in them for good.
static float
sane(float x)
{
    return fabsf(x) < 1e6f ? x : 0.0f;
}

static void
run(LV2_Handle instance, uint32_t n_samples)
{
    BassFuzzWah* self = instance;

    const float enabled   = *(const float*)self->port[PORT_ENABLED] > 0.5f ? 1.0f : 0.0f;
    const float fuzz_log2 = control(self, PORT_FUZZ, 0.0f, 100.0f) * 0.01f *
                            FUZZ_MAX_DB * DB_TO_LOG2;
    const float trim_log2 = fuzz_trim_db(control(self, PORT_FUZZ, 0.0f, 100.0f) * 0.01f) * DB_TO_LOG2;
    const float gate_db   = control(self, PORT_GATE, GATE_OFF_DB, -20.0f);
    const float position  = control(self, PORT_POSITION, 0.0f, 100.0f) * 0.01f;
    const float depth     = control(self, PORT_AUTO, -100.0f, 100.0f) * 0.01f;
    const float decay     = control(self, PORT_DECAY, 50.0f, 2000.0f) * 0.001f;
    const float q_log2    = control(self, PORT_PEAK, 0.0f, 100.0f) * 0.01f * log2f(MAX_Q);
    const float lows      = control(self, PORT_LOWS, 0.0f, 100.0f) * 0.01f;
    const float mix       = control(self, PORT_MIX, 0.0f, 100.0f) * 0.01f;
    const float level     = powf(10.0f, control(self, PORT_LEVEL, -20.0f, 12.0f) * 0.05f);
    // +15 dB: all but the softest notes open it fully. -15 dB: the loudest do half.
    const float sense_db  = 0.3f * control(self, PORT_SENSE, 0.0f, 100.0f) - 15.0f;

    const float* in_l  = self->port[PORT_IN_L];
    const float* in_r  = self->port[PORT_IN_R];
    float*       out_l = self->port[PORT_OUT_L];
    float*       out_r = self->port[PORT_OUT_R];

    if (!self->settled) {
        self->fuzz_log2 = (Smooth){ fuzz_log2, fuzz_log2 };
        self->trim_log2 = (Smooth){ trim_log2, trim_log2 };
        self->loudest_log2 = (Smooth){ self->loudest_db * DB_TO_LOG2, self->loudest_db * DB_TO_LOG2 };
        self->position = (Smooth){ position, position };
        self->depth    = (Smooth){ depth, depth };
        self->q_log2   = (Smooth){ q_log2, q_log2 };
        self->lows     = (Smooth){ lows, lows };
        self->mix      = (Smooth){ mix, mix };
        self->level    = (Smooth){ level, level };
        self->gate     = gate_db <= GATE_OFF_DB ? 1.0f : 0.0f;
        self->on       = enabled;
        self->settled  = true;
    }

    const float fall     = 1.0f / (decay * self->rate);
    const float on_step  = 1.0f / (BYPASS_SECONDS * self->rate);
    const float octaves  = log2f(TOE_HZ / HEEL_HZ);
    const float w        = (float)M_PI * HEEL_HZ / self->rate;
    const float fast     = self->fast;
    const float slow     = self->slow;

    for (uint32_t i = 0; i < n_samples; i++) {
        // Both inputs are read before anything is written: LV2 lets a host use
        // the same buffer for an input and an output.
        const float l = in_l[i];
        const float r = in_r[i];
        const float x[2] = { sane(l), sane(r) };

        // One envelope for both channels, so that they sweep together.
        detect(self, x);
        approach(&self->env1, sweep(self, sense_db, fall), fast);
        approach(&self->env2, self->env1, fast);

        move_gate(self, gate_db);

        const float gain_now     = exp2f(smooth(&self->fuzz_log2, fuzz_log2, slow));
        const float trim_now     = exp2f(smooth(&self->trim_log2, trim_log2, slow));
        const float ceiling_now  = FUZZ_CEILING *
            exp2f(smooth(&self->loudest_log2, self->loudest_db * DB_TO_LOG2, fast));
        const float position_now = smooth(&self->position, position, slow);
        const float depth_now    = smooth(&self->depth, depth, slow);
        const float q_log2_now   = smooth(&self->q_log2, q_log2, slow);
        const float lows_now     = smooth(&self->lows, lows, slow);
        const float mix_now      = smooth(&self->mix, mix, slow);
        const float level_now    = smooth(&self->level, level, slow);

        // Auto is a share of the way left, so that no setting runs into the end and
        // stays there.
        const float room = depth_now > 0.0f ? 1.0f - position_now : position_now;
        self->swept = clamp(position_now + depth_now * room * self->env2, 0.0f, 1.0f);

        const float g    = tanf(w * exp2f(self->swept * octaves));
        const float k    = exp2f(-q_log2_now);
        const float band = sqrtf(PEAK_OVER_Q * PEAK_OVER_Q - lows_now * lows_now);

        // This goes on while bypassed, so that switching on does not start with
        // a filter and an envelope that have yet to wake up.
        float y[2];
        for (int c = 0; c < 2; c++) {
            const float fuzzed = self->gate * trim_now * fuzz(self, c, x[c], gain_now, ceiling_now);
            const float wet = wah(&self->filter[c], fuzzed, g, k, band, lows_now);
            y[c] = level_now * (x[c] + mix_now * (wet - x[c]));
        }

        if (self->on < enabled) self->on = fminf(self->on + on_step, 1.0f);
        else if (self->on > enabled) self->on = fmaxf(self->on - on_step, 0.0f);

        // Bypassed is a separate case so that it is a bit-exact copy.
        if (self->on == 0.0f) {
            out_l[i] = l;
            out_r[i] = r;
        } else {
            const float on = self->on * self->on * (3.0f - 2.0f * self->on);    // no corners
            out_l[i] = x[0] + on * (y[0] - x[0]);
            out_r[i] = x[1] + on * (y[1] - x[1]);
        }
    }

    // A tail that has died away would go on as denormal numbers, which are slow.
    for (int c = 0; c < 2; c++) {
        if (fabsf(self->filter[c].ic1) < 1e-20f) self->filter[c].ic1 = 0.0f;
        if (fabsf(self->filter[c].ic2) < 1e-20f) self->filter[c].ic2 = 0.0f;
        if (fabsf(self->dc[c]) < 1e-20f) self->dc[c] = 0.0f;
        for (int k = 0; k < 2; k++)
            if (fabsf(self->pluck_hp[c][k]) < 1e-20f) self->pluck_hp[c][k] = 0.0f;
    }
}

static void
cleanup(LV2_Handle instance)
{
    free(instance);
}

static const LV2_Descriptor descriptor = {
    BASS_FUZZ_WAH_URI, instantiate, connect_port, activate, run, NULL, cleanup, NULL
};

LV2_SYMBOL_EXPORT const LV2_Descriptor*
lv2_descriptor(uint32_t index)
{
    return index == 0 ? &descriptor : NULL;
}
