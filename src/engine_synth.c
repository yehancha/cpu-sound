#include "engine_synth.h"

#include <math.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

#define ENGINE_IDLE_RPM 800.0
#define ENGINE_MAX_RPM  6500.0

static double clamp_d(double v, double lo, double hi) {
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

static double wrap_phase(double phase) {
    const double two_pi = 2.0 * M_PI;
    while (phase >= two_pi) phase -= two_pi;
    while (phase < 0.0) phase += two_pi;
    return phase;
}

static double next_noise(uint32_t *state) {
    /* Xorshift32 mapped to [-1.0, 1.0] */
    uint32_t x = *state;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    *state = x;
    return ((double)(int32_t)x) / 2147483648.0;
}

double engine_synth_load_to_rpm(double load) {
    double u = clamp_d(load, 0.0, 1.0);
    /* Slightly concave curve makes light/medium CPU changes clearly audible
     * while preserving a smooth, continuous CVT sweep with zero gear shifts. */
    double shaped = pow(u, 0.85);
    return ENGINE_IDLE_RPM + (ENGINE_MAX_RPM - ENGINE_IDLE_RPM) * shaped;
}

void engine_synth_init(EngineSynth *synth, double sample_rate, double volume) {
    if (!synth) return;
    synth->sample_rate = (sample_rate > 0.0) ? sample_rate : 44100.0;
    synth->volume = clamp_d(volume, 0.0, 1.0);
    synth->target_cpu_pct = 0.0;
    synth->smoothed_load = 0.0;
    synth->current_rpm = ENGINE_IDLE_RPM;
    synth->phase = 0.0;
    synth->sub_phase = 0.0;
    synth->lfo_phase = 0.0;
    synth->lp_state1 = 0.0;
    synth->lp_state2 = 0.0;
    synth->noise_lp = 0.0;
    synth->dc_prev_in = 0.0;
    synth->dc_prev_out = 0.0;
    synth->rng_state = 0x12345678u;
}

void engine_synth_set_cpu(EngineSynth *synth, double cpu_pct) {
    if (!synth) return;
    synth->target_cpu_pct = clamp_d(cpu_pct, 0.0, 100.0);
}

void engine_synth_set_volume(EngineSynth *synth, double volume) {
    if (!synth) return;
    synth->volume = clamp_d(volume, 0.0, 1.0);
}

void engine_synth_render_f32(EngineSynth *synth, float *out_mono, size_t num_frames) {
    if (!synth || !out_mono) return;

    const double sr = synth->sample_rate;
    const double two_pi = 2.0 * M_PI;
    /* Smooth load transitions (~180 ms time constant) so CVT RPM glides cleanly. */
    const double load_alpha = 1.0 - exp(-1.0 / (0.18 * sr));
    const double target_load = synth->target_cpu_pct / 100.0;
    /* Brown/pink-like intake noise smoothing (~400 Hz) */
    const double noise_alpha = 1.0 - exp(-two_pi * 420.0 / sr);

    for (size_t i = 0; i < num_frames; i++) {
        synth->smoothed_load += load_alpha * (target_load - synth->smoothed_load);
        double load = clamp_d(synth->smoothed_load, 0.0, 1.0);
        double rpm = engine_synth_load_to_rpm(load);
        synth->current_rpm = rpm;

        /* Subtle organic combustion flutter (~6-10 Hz) */
        double lfo_hz = 5.5 + 4.0 * load;
        synth->lfo_phase = wrap_phase(synth->lfo_phase + two_pi * lfo_hz / sr);
        double flutter = 1.0 + 0.012 * sin(synth->lfo_phase);

        /* 4-cylinder 4-stroke firing frequency: (RPM / 60) * 2 = RPM / 30 Hz */
        double fire_hz = (rpm / 30.0) * flutter;
        double sub_hz = fire_hz * 0.5;

        synth->phase = wrap_phase(synth->phase + two_pi * fire_hz / sr);
        synth->sub_phase = wrap_phase(synth->sub_phase + two_pi * sub_hz / sr);

        double p = synth->phase;
        double sp = synth->sub_phase;

        /* Harmonic stack mimicking cylinder firing pulse + exhaust resonance */
        double harm_balance = 0.35 + 0.65 * load;
        double pulse =
            0.32 * sin(sp) +                     /* 0.5x crankshaft rumble */
            0.55 * sin(p) +                      /* 1x fundamental firing */
            0.34 * sin(2.0 * p + 0.4) +          /* 2x body harmonic */
            0.18 * harm_balance * sin(3.0 * p) + /* 3x midrange growl */
            0.10 * harm_balance * sin(4.0 * p) + /* 4x intake bite */
            0.05 * harm_balance * sin(6.0 * p);  /* 6x subtle CVT/mechanical sheen */

        /* Soft waveshaping gives warm engine compression rather than sterile sines */
        double drive = 1.15 + 1.25 * load;
        double shaped = tanh(pulse * drive);

        /* Filtered combustion/intake turbulence pulsed slightly by the firing stroke */
        double raw_noise = next_noise(&synth->rng_state);
        synth->noise_lp += noise_alpha * (raw_noise - synth->noise_lp);
        double pulse_env = 0.65 + 0.35 * (0.5 + 0.5 * sin(p));
        double air_noise = synth->noise_lp * (0.06 + 0.14 * load) * pulse_env;

        double raw = shaped + air_noise;

        /* Dynamic warm 2-pole low-pass filter: gentle purr at idle, fuller at load */
        double cutoff_hz = 240.0 + 1150.0 * pow(load, 0.9);
        double lp_alpha = 1.0 - exp(-two_pi * cutoff_hz / sr);
        synth->lp_state1 += lp_alpha * (raw - synth->lp_state1);
        synth->lp_state2 += lp_alpha * (synth->lp_state1 - synth->lp_state2);

        /* Simple 1st-order DC blocker (~5 Hz) */
        double dc_out = synth->lp_state2 - synth->dc_prev_in + 0.9992 * synth->dc_prev_out;
        synth->dc_prev_in = synth->lp_state2;
        synth->dc_prev_out = dc_out;

        /* Moderate gain + safety soft limit */
        double level = 0.55 + 0.35 * load;
        double sample = tanh(dc_out * level) * synth->volume;
        out_mono[i] = (float)clamp_d(sample, -1.0, 1.0);
    }
}

void engine_synth_render_i16(EngineSynth *synth, int16_t *out_pcm, size_t num_frames) {
    if (!synth || !out_pcm) return;

    float stack_buf[512];
    size_t offset = 0;
    while (offset < num_frames) {
        size_t chunk = num_frames - offset;
        if (chunk > 512) chunk = 512;

        engine_synth_render_f32(synth, stack_buf, chunk);
        for (size_t i = 0; i < chunk; i++) {
            double scaled = (double)stack_buf[i] * 32767.0;
            if (scaled > 32767.0) scaled = 32767.0;
            if (scaled < -32767.0) scaled = -32767.0;
            out_pcm[offset + i] = (int16_t)llround(scaled);
        }
        offset += chunk;
    }
}
