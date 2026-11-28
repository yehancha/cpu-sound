#include "engine_synth.h"

#include <ctype.h>
#include <math.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

typedef struct {
    const char *key;
    const char *display_name;
    SoundProfile profile;
    double idle_rpm;
    double max_rpm;
    double rpm_exponent;
} ProfileSpec;

static const ProfileSpec PROFILE_SPECS[] = {
    { "cvt", "CVT",     SOUND_PROFILE_CVT,  800.0, 6500.0, 0.85 },
    { "fan", "CPU Fan", SOUND_PROFILE_FAN, 1200.0, 5600.0, 0.85 }
};

static const ProfileSpec *get_profile_spec(SoundProfile profile) {
    for (size_t i = 0; i < sizeof(PROFILE_SPECS) / sizeof(PROFILE_SPECS[0]); i++) {
        if (PROFILE_SPECS[i].profile == profile) {
            return &PROFILE_SPECS[i];
        }
    }
    return &PROFILE_SPECS[0];
}

static int str_eq_ci(const char *a, const char *b) {
    if (!a || !b) return 0;
    while (*a && *b) {
        if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) return 0;
        a++;
        b++;
    }
    return *a == '\0' && *b == '\0';
}

int sound_profile_from_str(const char *name, SoundProfile *out_profile) {
    if (!name || !out_profile) return -1;
    for (size_t i = 0; i < sizeof(PROFILE_SPECS) / sizeof(PROFILE_SPECS[0]); i++) {
        if (str_eq_ci(name, PROFILE_SPECS[i].key)) {
            *out_profile = PROFILE_SPECS[i].profile;
            return 0;
        }
    }
    return -1;
}

const char *sound_profile_name(SoundProfile profile) {
    return get_profile_spec(profile)->display_name;
}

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

double engine_synth_load_to_rpm(SoundProfile profile, double load) {
    const ProfileSpec *spec = get_profile_spec(profile);
    double u = clamp_d(load, 0.0, 1.0);
    double shaped = pow(u, spec->rpm_exponent);
    return spec->idle_rpm + (spec->max_rpm - spec->idle_rpm) * shaped;
}

void engine_synth_init(EngineSynth *synth, double sample_rate, double volume, SoundProfile profile) {
    if (!synth) return;
    synth->sample_rate = (sample_rate > 0.0) ? sample_rate : 44100.0;
    synth->volume = clamp_d(volume, 0.0, 1.0);
    synth->profile = (profile == SOUND_PROFILE_FAN) ? SOUND_PROFILE_FAN : SOUND_PROFILE_CVT;
    synth->target_cpu_pct = 0.0;
    synth->smoothed_load = 0.0;
    synth->current_rpm = engine_synth_load_to_rpm(synth->profile, 0.0);
    synth->phase = 0.0;
    synth->sub_phase = 0.0;
    synth->lfo_phase = 0.0;
    synth->lp_state1 = 0.0;
    synth->lp_state2 = 0.0;
    synth->noise_lp = 0.0;
    synth->noise_bp_lp = 0.0;
    synth->noise_bp_bp = 0.0;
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

static double synth_cvt_sample(EngineSynth *synth, double load, double rpm, double *out_cutoff_hz, double *out_level) {
    const double sr = synth->sample_rate;
    const double two_pi = 2.0 * M_PI;
    const double noise_alpha = 1.0 - exp(-two_pi * 420.0 / sr);

    /* Subtle organic combustion flutter (~5.5-9.5 Hz) */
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

    double harm_balance = 0.35 + 0.65 * load;
    double pulse =
        0.32 * sin(sp) +                     /* 0.5x crankshaft rumble */
        0.55 * sin(p) +                      /* 1x fundamental firing */
        0.34 * sin(2.0 * p + 0.4) +          /* 2x body harmonic */
        0.18 * harm_balance * sin(3.0 * p) + /* 3x midrange growl */
        0.10 * harm_balance * sin(4.0 * p) + /* 4x intake bite */
        0.05 * harm_balance * sin(6.0 * p);  /* 6x subtle CVT/mechanical sheen */

    double drive = 1.15 + 1.25 * load;
    double shaped = tanh(pulse * drive);

    double raw_noise = next_noise(&synth->rng_state);
    synth->noise_lp += noise_alpha * (raw_noise - synth->noise_lp);
    double pulse_env = 0.65 + 0.35 * (0.5 + 0.5 * sin(p));
    double air_noise = synth->noise_lp * (0.06 + 0.14 * load) * pulse_env;

    *out_cutoff_hz = 240.0 + 1150.0 * pow(load, 0.9);
    *out_level = 0.55 + 0.35 * load;
    return shaped + air_noise;
}

static double synth_fan_sample(EngineSynth *synth, double load, double rpm) {
    const double sr = synth->sample_rate;
    const double two_pi = 2.0 * M_PI;

    /* Subtle organic airflow drift (~0.8-1.6 Hz) */
    double lfo_hz = 0.8 + 0.8 * load;
    synth->lfo_phase = wrap_phase(synth->lfo_phase + two_pi * lfo_hz / sr);
    double drift = 1.0 + 0.035 * sin(synth->lfo_phase);

    /* 7-blade cooling fan: shaft frequency (RPM / 60) and Blade Passing Frequency (7x) */
    double shaft_hz = rpm / 60.0;
    double bpf_hz = shaft_hz * 7.0;

    synth->sub_phase = wrap_phase(synth->sub_phase + two_pi * shaft_hz / sr);
    synth->phase = wrap_phase(synth->phase + two_pi * bpf_hz / sr);

    double sp = synth->sub_phase;
    double bp = synth->phase;

    /* Subtle bearing hum + gentle blade-passing tonal presence */
    double blade_tone =
        0.14 * sin(sp) +                    /* Rotor bearing / motor hum */
        0.22 * sin(bp) +                    /* Primary blade-passing tone */
        0.07 * sin(2.0 * bp + 0.3);         /* Soft 2nd harmonic */

    /* Broadband aerodynamic whoosh: low-pass body + band-pass air rush */
    double white = next_noise(&synth->rng_state);

    /* Low-frequency chassis/duct air body (200 Hz at idle -> 950 Hz at peak) */
    double body_hz = 200.0 + 750.0 * pow(load, 0.9);
    double body_alpha = 1.0 - exp(-two_pi * body_hz / sr);
    synth->noise_lp += body_alpha * (white - synth->noise_lp);

    /* Midband air rush via State-Variable Filter (450 Hz -> 1900 Hz, gentle Q) */
    double rush_hz = 450.0 + 1450.0 * pow(load, 0.95);
    double f = 2.0 * sin(M_PI * clamp_d(rush_hz, 100.0, 0.15 * sr) / sr);
    double q = 1.15; /* Broad, smooth aerodynamic band-pass */
    double hp = white - synth->noise_bp_lp - q * synth->noise_bp_bp;
    synth->noise_bp_bp += f * hp;
    synth->noise_bp_lp += f * synth->noise_bp_bp;

    /* Slight blade-wake amplitude modulation on the rushing air */
    double wake_mod = 1.0 + 0.08 * sin(bp);
    double air_whoosh = (0.95 * synth->noise_lp + 0.65 * synth->noise_bp_bp) * wake_mod;

    /* Combine aerodynamic whoosh with subtle blade/motor tone;
     * gentle 2-pole low-pass tames harsh hiss above ~2.6 kHz. */
    double tone_mix = (0.14 + 0.24 * load) * blade_tone;
    double air_mix = (0.45 + 0.85 * pow(load, 1.1)) * air_whoosh * drift;
    double raw = tone_mix + air_mix;

    double smooth_hz = 900.0 + 1700.0 * load;
    double lp_alpha = 1.0 - exp(-two_pi * smooth_hz / sr);
    synth->lp_state1 += lp_alpha * (raw - synth->lp_state1);
    synth->lp_state2 += lp_alpha * (synth->lp_state1 - synth->lp_state2);

    double level = 0.65 + 0.55 * load;
    return synth->lp_state2 * level;
}

void engine_synth_render_f32(EngineSynth *synth, float *out_mono, size_t num_frames) {
    if (!synth || !out_mono) return;

    const double sr = synth->sample_rate;
    const double two_pi = 2.0 * M_PI;
    /* Smooth load transitions (~180 ms time constant) so pitch glides cleanly. */
    const double load_alpha = 1.0 - exp(-1.0 / (0.18 * sr));
    const double target_load = synth->target_cpu_pct / 100.0;

    for (size_t i = 0; i < num_frames; i++) {
        synth->smoothed_load += load_alpha * (target_load - synth->smoothed_load);
        double load = clamp_d(synth->smoothed_load, 0.0, 1.0);
        double rpm = engine_synth_load_to_rpm(synth->profile, load);
        synth->current_rpm = rpm;

        double filtered = 0.0;
        if (synth->profile == SOUND_PROFILE_FAN) {
            filtered = synth_fan_sample(synth, load, rpm);
        } else {
            double cutoff_hz = 500.0;
            double level = 0.5;
            double raw = synth_cvt_sample(synth, load, rpm, &cutoff_hz, &level);
            double lp_alpha = 1.0 - exp(-two_pi * cutoff_hz / sr);
            synth->lp_state1 += lp_alpha * (raw - synth->lp_state1);
            synth->lp_state2 += lp_alpha * (synth->lp_state1 - synth->lp_state2);
            filtered = synth->lp_state2 * level;
        }

        /* 1st-order DC blocker (~5 Hz) */
        double dc_out = filtered - synth->dc_prev_in + 0.9992 * synth->dc_prev_out;
        synth->dc_prev_in = filtered;
        synth->dc_prev_out = dc_out;

        double sample = tanh(dc_out) * synth->volume;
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
