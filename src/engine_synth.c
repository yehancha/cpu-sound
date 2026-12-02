#include "engine_synth.h"

#include <ctype.h>
#include <math.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

#define NUM_GEARS 5
#define ENGINE_IDLE_RPM 800.0
#define ENGINE_REDLINE_RPM 7000.0
#define GEAR_MAX_OVERSPEED_RPM 7300.0
#define GEAR_REDLINE_BYPASS_RPM 6700.0
#define GEAR_SHIFT_DURATION_SEC 0.20
#define GEAR_SHIFT_COOLDOWN_REV_SEC 1.60

typedef struct {
    const char *key;
    const char *display_name;
    SoundProfile profile;
    double idle_rpm;
    double max_rpm;
    double rpm_exponent;
    double default_cpu_threshold;
} ProfileSpec;

static const ProfileSpec PROFILE_SPECS[] = {
    { "cvt",    "CVT",        SOUND_PROFILE_CVT,     ENGINE_IDLE_RPM, ENGINE_REDLINE_RPM, 0.85,  0.0 },
    { "ev",     "EV",         SOUND_PROFILE_EV,      1200.0,          5600.0,             0.85, 20.0 },
    { "geared", "Geared 5AT", SOUND_PROFILE_GEARED,  ENGINE_IDLE_RPM, ENGINE_REDLINE_RPM, 1.00,  0.0 },
    /* Same airflow sound as EV, driven by CPU temperature; default threshold is 50 C */
    { "fan",    "CPU Fan",    SOUND_PROFILE_FAN,     1200.0,          5600.0,             0.85, 50.0 }
};

/* Overall drive ratios for 5-speed automatic transmission (Gear 1..5). */
static const double GEAR_RATIOS[NUM_GEARS] = { 3.80, 2.40, 1.62, 1.16, 0.88 };
/* Minimum hold time (seconds) after shifting into gear 1..5 to avoid rushed top-gear shifts. */
static const double GEAR_HOLD_SEC[NUM_GEARS] = { 0.55, 0.65, 1.00, 1.45, 1.85 };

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

int sound_profile_is_temp_driven(SoundProfile profile) {
    return profile == SOUND_PROFILE_FAN;
}

double engine_synth_default_threshold(SoundProfile profile) {
    return get_profile_spec(profile)->default_cpu_threshold;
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

static double effective_idle_rpm(const EngineSynth *synth, const ProfileSpec *spec) {
    if (synth && synth->idle_rpm_override > 0.0 && synth->idle_rpm_override < spec->max_rpm) {
        return synth->idle_rpm_override;
    }
    return spec->idle_rpm;
}

static double synth_load_to_rpm(const EngineSynth *synth, double load) {
    const ProfileSpec *spec = get_profile_spec(synth->profile);
    double idle = effective_idle_rpm(synth, spec);
    double u = clamp_d(load, 0.0, 1.0);
    double shaped = pow(u, spec->rpm_exponent);
    return idle + (spec->max_rpm - idle) * shaped;
}

double engine_synth_load_to_rpm(SoundProfile profile, double load) {
    const ProfileSpec *spec = get_profile_spec(profile);
    double u = clamp_d(load, 0.0, 1.0);
    double shaped = pow(u, spec->rpm_exponent);
    return spec->idle_rpm + (spec->max_rpm - spec->idle_rpm) * shaped;
}

static void update_output_active(EngineSynth *synth) {
    int cpu_active = (synth->cpu_threshold_pct <= 0.0) ||
                     (synth->target_cpu_pct > synth->cpu_threshold_pct);
    int temp_active = synth->has_temp_trigger &&
                      (synth->temp_driver_c > synth->temp_trigger_min_c);
    synth->output_active = (cpu_active || temp_active) ? 1 : 0;
}

static double scale_range_to_load(double val, double min_val, double max_val) {
    if (val <= min_val || max_val <= min_val) {
        return 0.0;
    }
    return clamp_d((val - min_val) / (max_val - min_val), 0.0, 1.0);
}

static double scale_cpu_to_load(double cpu_pct, double threshold_pct) {
    double t = clamp_d(threshold_pct, 0.0, 100.0);
    double c = clamp_d(cpu_pct, 0.0, 100.0);
    if (t <= 0.0) {
        return c / 100.0;
    }
    if (t >= 100.0) {
        return 0.0;
    }
    return scale_range_to_load(c, t, 100.0);
}

void engine_synth_init(EngineSynth *synth, double sample_rate, double volume, SoundProfile profile) {
    if (!synth) return;
    synth->sample_rate = (sample_rate > 0.0) ? sample_rate : 44100.0;
    synth->volume = clamp_d(volume, 0.0, 1.0);
    if (profile == SOUND_PROFILE_EV || profile == SOUND_PROFILE_GEARED || profile == SOUND_PROFILE_FAN) {
        synth->profile = profile;
    } else {
        synth->profile = SOUND_PROFILE_CVT;
    }
    synth->cpu_threshold_pct = engine_synth_default_threshold(synth->profile);
    synth->target_cpu_pct = 0.0;
    synth->inst_cpu_pct = 0.0;
    synth->idle_rpm_override = 0.0;
    synth->has_temp_trigger = 0;
    synth->temp_trigger_min_c = 50.0;
    synth->temp_trigger_max_c = 80.0;
    synth->temp_trigger_max_rpm = 0.0;
    synth->temp_driver_c = 38.0;
    update_output_active(synth);
    synth->gate_gain = synth->output_active ? 1.0 : 0.0;
    synth->smoothed_load = 0.0;
    synth->smoothed_trigger = 0.0;
    synth->current_rpm = engine_synth_load_to_rpm(synth->profile, 0.0);

    synth->current_gear = 1;
    synth->vehicle_speed = 0.0;
    synth->fast_load = 0.0;
    synth->slow_load = 0.0;
    synth->throttle = 0.0;
    synth->shift_timer = 0.0;
    synth->shift_cooldown = 0.0;
    synth->last_shift_dir = 0;
    synth->shift_start_rpm = synth->current_rpm;

    synth->cpu_temp_c = 38.0;
    synth->has_cpu_temp = 0;
    synth->pressure_floor_c = 0.0;
    synth->sport_factor = 0.0;
    synth->effective_temp_c = 38.0;
    synth->adaptive_source = ADAPTIVE_SRC_OFF;
    adaptive_trans_init(&synth->default_adaptive, NULL);
    synth->adaptive_hook = adaptive_trans_evaluate;
    synth->adaptive_ctx = &synth->default_adaptive;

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
    synth->beep_remaining_sec = 0.0;
    synth->beep_total_sec = 0.0;
    synth->beep_phase = 0.0;
}

void engine_synth_trigger_beep(EngineSynth *synth) {
    if (!synth) return;
    synth->beep_total_sec = 0.20;
    synth->beep_remaining_sec = 0.20;
    synth->beep_phase = 0.0;
}

static double render_beep_sample(
    double sr,
    double master_volume,
    double *remaining_sec,
    double total_sec,
    double *beep_phase
) {
    if (*remaining_sec <= 0.0) return 0.0;
    if (master_volume <= 0.0) {
        *remaining_sec = 0.0;
        return 0.0;
    }

    const double two_pi = 2.0 * M_PI;
    const double dt = 1.0 / sr;
    const double beep_hz = 988.0; /* B5 warning tone */
    const double fade_sec = 0.012;
    double elapsed = total_sec - *remaining_sec;
    double env = 1.0;
    if (elapsed < fade_sec) {
        env = 0.5 - 0.5 * cos(M_PI * (elapsed / fade_sec));
    } else if (*remaining_sec < fade_sec) {
        env = 0.5 - 0.5 * cos(M_PI * (*remaining_sec / fade_sec));
    }
    *beep_phase = wrap_phase(*beep_phase + two_pi * beep_hz / sr);
    double beep_gain = clamp_d(master_volume * 2.0, 0.25, 0.85);
    double out = sin(*beep_phase) * env * beep_gain;
    *remaining_sec -= dt;
    if (*remaining_sec < 0.0) *remaining_sec = 0.0;
    return out;
}

void engine_synth_set_cpu_threshold(EngineSynth *synth, double threshold_pct) {
    if (!synth) return;
    synth->cpu_threshold_pct = clamp_d(threshold_pct, 0.0, 100.0);
    update_output_active(synth);
    if (synth->cpu_threshold_pct <= 0.0) {
        synth->gate_gain = 1.0;
    }
}

void engine_synth_set_cpu_state(EngineSynth *synth, double avg_cpu_pct, double inst_cpu_pct) {
    if (!synth) return;
    synth->target_cpu_pct = clamp_d(avg_cpu_pct, 0.0, 100.0);
    synth->inst_cpu_pct = clamp_d(inst_cpu_pct, 0.0, 100.0);
    update_output_active(synth);
}

void engine_synth_set_cpu(EngineSynth *synth, double cpu_pct) {
    engine_synth_set_cpu_state(synth, cpu_pct, cpu_pct);
}

void engine_synth_set_temp(EngineSynth *synth, double temp_c) {
    /* Temperature in C shares the [0, 100] driver scale: [threshold, 100 C] -> [0, 1] load. */
    engine_synth_set_cpu_state(synth, temp_c, temp_c);
}

void engine_synth_set_idle_rpm(EngineSynth *synth, double idle_rpm) {
    if (!synth) return;
    synth->idle_rpm_override = (idle_rpm > 0.0) ? idle_rpm : 0.0;
    if (synth->profile != SOUND_PROFILE_GEARED) {
        synth->current_rpm = synth_load_to_rpm(synth, synth->smoothed_load);
    }
}

void engine_synth_set_temp_trigger(EngineSynth *synth, double min_c, double max_c, double max_rpm) {
    if (!synth) return;
    if (max_c > min_c) {
        synth->has_temp_trigger = 1;
        synth->temp_trigger_min_c = min_c;
        synth->temp_trigger_max_c = max_c;
        synth->temp_trigger_max_rpm = (max_rpm > 0.0) ? max_rpm : 0.0;
    } else {
        synth->has_temp_trigger = 0;
        synth->temp_trigger_max_rpm = 0.0;
    }
    update_output_active(synth);
}

void engine_synth_set_temp_driver(EngineSynth *synth, double temp_c) {
    if (!synth) return;
    synth->temp_driver_c = temp_c;
    update_output_active(synth);
}

void engine_synth_set_thermal_state(EngineSynth *synth, double temp_c, int has_temp, double pressure_floor_c) {
    if (!synth) return;
    synth->cpu_temp_c = temp_c;
    synth->has_cpu_temp = has_temp ? 1 : 0;
    synth->pressure_floor_c = (pressure_floor_c > 0.0) ? pressure_floor_c : 0.0;
}

void engine_synth_plug_adaptive(EngineSynth *synth, AdaptiveTransHookFn hook, void *ctx) {
    if (!synth) return;
    synth->adaptive_hook = hook;
    synth->adaptive_ctx = hook ? ctx : NULL;
    if (!hook) {
        synth->sport_factor = 0.0;
        synth->adaptive_source = ADAPTIVE_SRC_OFF;
    }
}

void engine_synth_unplug_adaptive(EngineSynth *synth) {
    engine_synth_plug_adaptive(synth, NULL, NULL);
}

void engine_synth_set_adaptive_enabled(EngineSynth *synth, int enabled) {
    if (!synth) return;
    adaptive_trans_set_enabled(&synth->default_adaptive, enabled);
    if (enabled) {
        if (!synth->adaptive_hook) {
            synth->adaptive_hook = adaptive_trans_evaluate;
            synth->adaptive_ctx = &synth->default_adaptive;
        }
    } else if (synth->adaptive_ctx == &synth->default_adaptive) {
        synth->sport_factor = 0.0;
        synth->adaptive_source = ADAPTIVE_SRC_OFF;
    }
}

void engine_synth_set_volume(EngineSynth *synth, double volume) {
    if (!synth) return;
    synth->volume = clamp_d(volume, 0.0, 1.0);
}

static double synth_engine_combustion(
    EngineSynth *synth,
    double load,
    double rpm,
    double *out_cutoff_hz,
    double *out_level
) {
    const double sr = synth->sample_rate;
    const double two_pi = 2.0 * M_PI;

    /* Combine nonlinear RPM presence with load so 2000-3500 RPM sounds distinct from idle */
    double rpm_norm = clamp_d((rpm - ENGINE_IDLE_RPM) / (ENGINE_REDLINE_RPM - ENGINE_IDLE_RPM), 0.0, 1.0);
    double presence = clamp_d(0.62 * pow(rpm_norm, 0.55) + 0.38 * load, 0.0, 1.0);

    double noise_hz = 320.0 + 700.0 * presence;
    const double noise_alpha = 1.0 - exp(-two_pi * noise_hz / sr);

    /* Idle lope at low RPM that smooths out as engine spins up */
    double lfo_hz = 5.5 + 3.5 * presence;
    synth->lfo_phase = wrap_phase(synth->lfo_phase + two_pi * lfo_hz / sr);
    double flutter_depth = 0.016 * (1.0 - 0.75 * presence);
    double flutter = 1.0 + flutter_depth * sin(synth->lfo_phase);

    /* 4-cylinder 4-stroke firing frequency: (RPM / 60) * 2 = RPM / 30 Hz */
    double fire_hz = (rpm / 30.0) * flutter;
    double sub_hz = fire_hz * 0.5;

    synth->phase = wrap_phase(synth->phase + two_pi * fire_hz / sr);
    synth->sub_phase = wrap_phase(synth->sub_phase + two_pi * sub_hz / sr);

    double p = synth->phase;
    double sp = synth->sub_phase;

    double sub_gain = 0.30 - 0.16 * presence;
    double harm_balance = 0.25 + 0.75 * presence;
    double pulse =
        sub_gain * sin(sp) +                        /* 0.5x crankshaft rumble (stronger at idle) */
        0.52 * sin(p) +                             /* 1x fundamental firing */
        (0.32 + 0.12 * presence) * sin(2.0 * p + 0.4) + /* 2x body harmonic */
        0.24 * harm_balance * sin(3.0 * p) +        /* 3x midrange growl */
        0.15 * harm_balance * sin(4.0 * p + 0.2) +  /* 4x intake bite */
        0.09 * harm_balance * sin(5.0 * p) +        /* 5x exhaust rasp */
        0.06 * harm_balance * sin(6.0 * p);         /* 6x mechanical sheen */

    /* Asymmetric combustion saturation generates natural even/odd upper harmonics */
    double drive = 1.10 + 1.50 * presence;
    double bias = 0.12 * presence;
    double shaped = tanh((pulse + bias) * drive) - tanh(bias * drive);

    double raw_noise = next_noise(&synth->rng_state);
    synth->noise_lp += noise_alpha * (raw_noise - synth->noise_lp);
    double pulse_env = 0.65 + 0.35 * (0.5 + 0.5 * sin(p));
    double air_noise = synth->noise_lp * (0.04 + 0.15 * presence) * pulse_env;

    *out_cutoff_hz = 220.0 + 1800.0 * pow(presence, 0.90) + 400.0 * load;
    *out_level = 0.50 + 0.42 * presence;
    return shaped + air_noise;
}

static double geared_gear_rpm(int gear, double speed) {
    int idx = gear - 1;
    if (idx < 0) idx = 0;
    if (idx >= NUM_GEARS) idx = NUM_GEARS - 1;
    double shaped_speed = pow(clamp_d(speed, 0.0, 1.0), 1.20);
    double effective_ratio = GEAR_RATIOS[idx] / GEAR_RATIOS[NUM_GEARS - 1];
    double rpm = ENGINE_IDLE_RPM + shaped_speed * effective_ratio * (ENGINE_REDLINE_RPM - ENGINE_IDLE_RPM);
    return clamp_d(rpm, ENGINE_IDLE_RPM, GEAR_MAX_OVERSPEED_RPM);
}

static double synth_geared_sample(EngineSynth *synth, double avg_load, double inst_load, double *out_cutoff_hz, double *out_level) {
    const double sr = synth->sample_rate;
    const double dt = 1.0 / sr;

    /* Detect real sudden spikes while ignoring minor background CPU jitter:
     * fast_load (~250 ms) filters brief 100 ms blips; slow_load (~1.4 s) tracks baseline. */
    double spike_input = fmax(avg_load, inst_load);
    double fast_alpha = 1.0 - exp(-dt / 0.25);
    double slow_alpha = 1.0 - exp(-dt / 1.40);
    synth->fast_load += fast_alpha * (spike_input - synth->fast_load);
    synth->slow_load += slow_alpha * (avg_load - synth->slow_load);

    /* 8% CPU deadzone prevents normal desktop micro-fluctuations from triggering kickdowns. */
    double delta_spike = fmax(0.0, synth->fast_load - synth->slow_load - 0.08);

    AdaptiveTransOutput adapt;
    if (synth->adaptive_hook) {
        AdaptiveTransInput adapt_in;
        adapt_in.dt_sec = dt;
        adapt_in.avg_load = avg_load;
        adapt_in.inst_load = inst_load;
        adapt_in.delta_spike = delta_spike;
        adapt_in.temp_c = synth->cpu_temp_c;
        adapt_in.has_temp = synth->has_cpu_temp;
        adapt_in.pressure_floor_c = synth->pressure_floor_c;
        synth->adaptive_hook(synth->adaptive_ctx, &adapt_in, &adapt);
    } else {
        adaptive_trans_static_output(&adapt);
    }
    synth->sport_factor = clamp_d(adapt.sport_factor, 0.0, 1.0);
    synth->effective_temp_c = adapt.effective_temp_c;
    synth->adaptive_source = adapt.source;

    double raw_throttle = clamp_d(delta_spike * 2.5 + adapt.sustained_load_weight * avg_load, 0.0, 1.0);

    /* Deliberate throttle attack (~180 ms) and adaptive release hold
     * so lifting off CPU load does not dump shift points and rush top gears. */
    double thr_tau = (raw_throttle > synth->throttle) ? 0.18 : adapt.throttle_release_tau;
    double thr_alpha = 1.0 - exp(-dt / thr_tau);
    synth->throttle += thr_alpha * (raw_throttle - synth->throttle);

    /* Vehicle road speed tracks averaged CPU load with realistic inertia */
    double spd_tau = (avg_load > synth->vehicle_speed) ? 0.50 : 1.40;
    double spd_alpha = 1.0 - exp(-dt / spd_tau);
    synth->vehicle_speed += spd_alpha * (avg_load - synth->vehicle_speed);

    double throttle = synth->throttle;
    double speed = synth->vehicle_speed;

    /* Progressive shift points in upper gears spread shifts cleanly,
     * biased upward by the pluggable adaptive module under high demand/temperature. */
    double gear_bias = (double)(synth->current_gear - 1) * (92.0 - 12.0 * synth->sport_factor);
    double base_up = 2000.0 + gear_bias + adapt.upshift_rpm_boost;
    double max_up = fmax(base_up, adapt.upshift_max_rpm);
    double thr_exp = (adapt.upshift_throttle_exp > 0.0) ? adapt.upshift_throttle_exp : 1.0;
    double thr_shaped = (throttle > 0.0) ? pow(throttle, thr_exp) : 0.0;
    double upshift_rpm = base_up + (max_up - base_up) * thr_shaped;
    double downshift_rpm = fmin(1350.0 + 2200.0 * throttle + adapt.downshift_rpm_boost, 3900.0);

    double target_rpm = geared_gear_rpm(synth->current_gear, speed);

    if (synth->shift_timer > 0.0) {
        synth->shift_timer -= dt;
        if (synth->shift_timer < 0.0) synth->shift_timer = 0.0;
    }
    if (synth->shift_cooldown > 0.0) {
        synth->shift_cooldown -= dt;
        if (synth->shift_cooldown < 0.0) synth->shift_cooldown = 0.0;
    }

    if (synth->shift_timer <= 0.0) {
        int want_up = (synth->current_gear < NUM_GEARS && target_rpm >= upshift_rpm);
        int want_down = (synth->current_gear > 1 && target_rpm <= downshift_rpm);

        /* Enforce per-gear dwell cooldowns (longer in upper gears & on reversals)
         * unless near redline or stall. */
        int allow_up = want_up && (
            synth->shift_cooldown <= 0.0 ||
            (synth->last_shift_dir == 1 && target_rpm >= GEAR_REDLINE_BYPASS_RPM)
        );
        int allow_down = want_down && (
            synth->shift_cooldown <= 0.0 ||
            (synth->last_shift_dir == -1 && target_rpm <= 950.0)
        );

        if (allow_up) {
            int rev = (synth->last_shift_dir == -1);
            synth->shift_start_rpm = synth->current_rpm;
            synth->current_gear++;
            synth->shift_timer = GEAR_SHIFT_DURATION_SEC;
            double hold = GEAR_HOLD_SEC[synth->current_gear - 1];
            synth->shift_cooldown = (rev && GEAR_SHIFT_COOLDOWN_REV_SEC > hold)
                ? GEAR_SHIFT_COOLDOWN_REV_SEC
                : hold;
            synth->last_shift_dir = 1;
            target_rpm = geared_gear_rpm(synth->current_gear, speed);
        } else if (allow_down) {
            int rev = (synth->last_shift_dir == 1);
            synth->shift_start_rpm = synth->current_rpm;
            synth->current_gear--;
            synth->shift_timer = GEAR_SHIFT_DURATION_SEC;
            double hold = GEAR_HOLD_SEC[synth->current_gear - 1];
            synth->shift_cooldown = (rev && GEAR_SHIFT_COOLDOWN_REV_SEC > hold)
                ? GEAR_SHIFT_COOLDOWN_REV_SEC
                : hold;
            synth->last_shift_dir = -1;
            target_rpm = geared_gear_rpm(synth->current_gear, speed);
        }
    }

    /* Smooth RPM transition during clutch/torque-converter engagement */
    double effective_rpm = target_rpm;
    double shift_dip = 1.0;
    if (synth->shift_timer > 0.0) {
        double progress = 1.0 - (synth->shift_timer / GEAR_SHIFT_DURATION_SEC);
        double ease = progress * progress * (3.0 - 2.0 * progress);
        effective_rpm = synth->shift_start_rpm + ease * (target_rpm - synth->shift_start_rpm);
        /* Brief torque cut during shift */
        shift_dip = 1.0 - 0.22 * sin(M_PI * progress);
    }
    synth->current_rpm = effective_rpm;

    double rpm_load = clamp_d((effective_rpm - ENGINE_IDLE_RPM) / (ENGINE_REDLINE_RPM - ENGINE_IDLE_RPM), 0.0, 1.0);
    double acoustic_load = clamp_d(0.70 * rpm_load + 0.30 * throttle, 0.0, 1.0);
    double raw = synth_engine_combustion(synth, acoustic_load, effective_rpm, out_cutoff_hz, out_level);
    *out_level *= shift_dip;
    return raw;
}

static double synth_ev_sample(EngineSynth *synth, double load, double rpm) {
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
    /* Smooth load transitions (~180 ms time constant) so pitch and threshold fade glide cleanly. */
    const double load_alpha = 1.0 - exp(-1.0 / (0.18 * sr));
    double target_load = scale_cpu_to_load(synth->target_cpu_pct, synth->cpu_threshold_pct);
    double inst_load = scale_cpu_to_load(synth->inst_cpu_pct, synth->cpu_threshold_pct);
    double target_trigger = target_load;
    if (synth->has_temp_trigger) {
        double temp_norm = scale_range_to_load(synth->temp_driver_c,
                                               synth->temp_trigger_min_c,
                                               synth->temp_trigger_max_c);
        if (temp_norm > target_trigger) {
            target_trigger = temp_norm;
        }
        double temp_load = temp_norm;
        if (temp_norm > 0.0 && synth->temp_trigger_max_rpm > 0.0) {
            const ProfileSpec *spec = get_profile_spec(synth->profile);
            double idle = effective_idle_rpm(synth, spec);
            if (synth->temp_trigger_max_rpm > idle && synth->temp_trigger_max_rpm < spec->max_rpm) {
                double ratio = (synth->temp_trigger_max_rpm - idle) / (spec->max_rpm - idle);
                temp_load = temp_norm * pow(ratio, 1.0 / spec->rpm_exponent);
            }
        }
        if (temp_load > target_load) target_load = temp_load;
        if (temp_load > inst_load) inst_load = temp_load;
    }

    for (size_t i = 0; i < num_frames; i++) {
        synth->smoothed_load += load_alpha * (target_load - synth->smoothed_load);
        if (target_load <= 0.0 && synth->smoothed_load < 1e-6) {
            synth->smoothed_load = 0.0;
        }
        synth->smoothed_trigger += load_alpha * (target_trigger - synth->smoothed_trigger);
        if (target_trigger <= 0.0 && synth->smoothed_trigger < 1e-6) {
            synth->smoothed_trigger = 0.0;
        }
        double load = clamp_d(synth->smoothed_load, 0.0, 1.0);
        double trigger = clamp_d(synth->smoothed_trigger, 0.0, 1.0);

        if (synth->cpu_threshold_pct <= 0.0) {
            synth->gate_gain = 1.0;
        } else if (trigger <= 0.0) {
            synth->gate_gain = 0.0;
        } else {
            /* Equal-power ramp from silence at threshold across first 10% of active range */
            const double knee = 0.10;
            if (trigger >= knee) {
                synth->gate_gain = 1.0;
            } else {
                double k = trigger / knee;
                synth->gate_gain = sin(0.5 * M_PI * k);
            }
        }

        double filtered = 0.0;
        if (synth->profile == SOUND_PROFILE_EV || synth->profile == SOUND_PROFILE_FAN) {
            double rpm = synth_load_to_rpm(synth, load);
            synth->current_rpm = rpm;
            filtered = synth_ev_sample(synth, load, rpm);
        } else {
            double cutoff_hz = 500.0;
            double level = 0.5;
            double raw = 0.0;
            if (synth->profile == SOUND_PROFILE_GEARED) {
                raw = synth_geared_sample(synth, target_load, inst_load, &cutoff_hz, &level);
            } else {
                double rpm = synth_load_to_rpm(synth, load);
                synth->current_rpm = rpm;
                raw = synth_engine_combustion(synth, load, rpm, &cutoff_hz, &level);
            }
            double lp_alpha = 1.0 - exp(-two_pi * cutoff_hz / sr);
            synth->lp_state1 += lp_alpha * (raw - synth->lp_state1);
            synth->lp_state2 += lp_alpha * (synth->lp_state1 - synth->lp_state2);
            filtered = synth->lp_state2 * level;
        }

        /* 1st-order DC blocker (~5 Hz) */
        double dc_out = filtered - synth->dc_prev_in + 0.9992 * synth->dc_prev_out;
        synth->dc_prev_in = filtered;
        synth->dc_prev_out = dc_out;

        double sample = tanh(dc_out) * synth->volume * synth->gate_gain;
        sample += render_beep_sample(
            sr,
            synth->volume,
            &synth->beep_remaining_sec,
            synth->beep_total_sec,
            &synth->beep_phase
        );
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

int engine_mixer_init(EngineMixer *mixer, double sample_rate,
                      const SoundTrackConfig *tracks, size_t num_tracks) {
    if (!mixer || !tracks || num_tracks == 0 || num_tracks > MAX_MIXER_TRACKS) {
        return -1;
    }

    double sr = (sample_rate > 0.0) ? sample_rate : 44100.0;
    mixer->sample_rate = sr;
    mixer->num_tracks = num_tracks;
    mixer->max_volume = 0.0;
    mixer->beep_remaining_sec = 0.0;
    mixer->beep_total_sec = 0.0;
    mixer->beep_phase = 0.0;

    for (size_t i = 0; i < num_tracks; i++) {
        double vol = clamp_d(tracks[i].volume, 0.0, 1.0);
        engine_synth_init(&mixer->tracks[i], sr, vol, tracks[i].profile);
        if (tracks[i].has_cpu_threshold) {
            engine_synth_set_cpu_threshold(&mixer->tracks[i], tracks[i].cpu_threshold);
        }
        if (tracks[i].idle_rpm_override > 0.0) {
            engine_synth_set_idle_rpm(&mixer->tracks[i], tracks[i].idle_rpm_override);
        }
        if (tracks[i].has_temp_trigger) {
            engine_synth_set_temp_trigger(&mixer->tracks[i],
                                          tracks[i].temp_threshold_c,
                                          tracks[i].temp_max_c,
                                          tracks[i].temp_max_rpm);
        }
        if (vol > mixer->max_volume) {
            mixer->max_volume = vol;
        }
    }
    return 0;
}

void engine_mixer_set_cpu_state(EngineMixer *mixer, double avg_cpu_pct, double inst_cpu_pct) {
    if (!mixer) return;
    for (size_t i = 0; i < mixer->num_tracks; i++) {
        if (sound_profile_is_temp_driven(mixer->tracks[i].profile)) continue;
        engine_synth_set_cpu_state(&mixer->tracks[i], avg_cpu_pct, inst_cpu_pct);
    }
}

void engine_mixer_set_fan_temp(EngineMixer *mixer, double temp_c) {
    if (!mixer) return;
    for (size_t i = 0; i < mixer->num_tracks; i++) {
        if (sound_profile_is_temp_driven(mixer->tracks[i].profile)) {
            engine_synth_set_temp(&mixer->tracks[i], temp_c);
        } else if (mixer->tracks[i].has_temp_trigger) {
            engine_synth_set_temp_driver(&mixer->tracks[i], temp_c);
        }
    }
}

void engine_mixer_set_thermal_state(EngineMixer *mixer, double temp_c, int has_temp, double pressure_floor_c) {
    if (!mixer) return;
    for (size_t i = 0; i < mixer->num_tracks; i++) {
        engine_synth_set_thermal_state(&mixer->tracks[i], temp_c, has_temp, pressure_floor_c);
    }
}

void engine_mixer_set_adaptive_enabled(EngineMixer *mixer, int enabled) {
    if (!mixer) return;
    for (size_t i = 0; i < mixer->num_tracks; i++) {
        engine_synth_set_adaptive_enabled(&mixer->tracks[i], enabled);
    }
}

void engine_mixer_trigger_beep(EngineMixer *mixer) {
    if (!mixer) return;
    mixer->beep_total_sec = 0.20;
    mixer->beep_remaining_sec = 0.20;
    mixer->beep_phase = 0.0;
}

void engine_mixer_render_f32(EngineMixer *mixer, float *out_mono, size_t num_frames) {
    if (!mixer || !out_mono) return;

    float track_buf[512];
    double mix_buf[512];
    size_t offset = 0;

    while (offset < num_frames) {
        size_t chunk = num_frames - offset;
        if (chunk > 512) chunk = 512;

        for (size_t i = 0; i < chunk; i++) {
            mix_buf[i] = 0.0;
        }

        for (size_t t = 0; t < mixer->num_tracks; t++) {
            engine_synth_render_f32(&mixer->tracks[t], track_buf, chunk);
            for (size_t i = 0; i < chunk; i++) {
                mix_buf[i] += (double)track_buf[i];
            }
        }

        for (size_t i = 0; i < chunk; i++) {
            double s = tanh(mix_buf[i]);
            s += render_beep_sample(
                mixer->sample_rate,
                mixer->max_volume,
                &mixer->beep_remaining_sec,
                mixer->beep_total_sec,
                &mixer->beep_phase
            );
            out_mono[offset + i] = (float)clamp_d(s, -1.0, 1.0);
        }

        offset += chunk;
    }
}

void engine_mixer_render_i16(EngineMixer *mixer, int16_t *out_pcm, size_t num_frames) {
    if (!mixer || !out_pcm) return;

    float stack_buf[512];
    size_t offset = 0;
    while (offset < num_frames) {
        size_t chunk = num_frames - offset;
        if (chunk > 512) chunk = 512;

        engine_mixer_render_f32(mixer, stack_buf, chunk);
        for (size_t i = 0; i < chunk; i++) {
            double scaled = (double)stack_buf[i] * 32767.0;
            if (scaled > 32767.0) scaled = 32767.0;
            if (scaled < -32767.0) scaled = -32767.0;
            out_pcm[offset + i] = (int16_t)llround(scaled);
        }
        offset += chunk;
    }
}
