#ifndef ENGINE_SYNTH_H
#define ENGINE_SYNTH_H

#include "adaptive_trans.h"

#include <stddef.h>
#include <stdint.h>

#define MAX_MIXER_TRACKS 8

typedef enum {
    SOUND_PROFILE_CVT = 0,
    SOUND_PROFILE_EV = 1,
    SOUND_PROFILE_GEARED = 2,
    SOUND_PROFILE_FAN = 3     /* Same sound as EV, driven by CPU temperature (C) */
} SoundProfile;

typedef struct {
    SoundProfile profile;
    double volume;
    double cpu_threshold;     /* Lower threshold [0.0, 100.0] to output sound: CPU % (or C for fan) */
    int has_cpu_threshold;    /* Non-zero if cpu_threshold is set; 0 uses profile default */
    double temp_threshold_c;  /* Optional secondary lower temp trigger (C), e.g. 50C for hybrid CVT */
    double temp_max_c;        /* Temp (C) mapped to temp_max_rpm for secondary trigger (e.g. 80C) */
    int has_temp_trigger;     /* Non-zero to enable secondary temp-driven load */
    double idle_rpm_override; /* Optional starting RPM override (<= 0 uses profile default) */
    double temp_max_rpm;      /* Optional RPM cap for secondary temp trigger (<= 0 uses profile max) */
} SoundTrackConfig;

typedef struct {
    double sample_rate;
    double volume;          /* Master gain [0.0, 1.0] */
    SoundProfile profile;   /* Active synthesis profile */
    double cpu_threshold_pct; /* Lower threshold [0.0, 100.0] to start output (CPU %, or C for fan) */
    double gate_gain;       /* Smooth output gate gain [0.0, 1.0] for threshold fade-in/out */
    int output_active;      /* Non-zero when the driver input meets cpu_threshold_pct */
    double target_cpu_pct;  /* Averaged driver input [0.0, 100.0]: CPU % (or CPU temp C for fan) */
    double inst_cpu_pct;    /* Instantaneous driver input [0.0, 100.0] */
    double smoothed_load;   /* Smoothed normalized load [0.0, 1.0] */
    double smoothed_trigger;/* Smoothed trigger progress [0.0, 1.0] for threshold fade-in */
    double current_rpm;     /* Current simulated RPM */

    /* Optional idle RPM floor and secondary temperature-driven load trigger (used by hybrid CVT) */
    double idle_rpm_override;
    int has_temp_trigger;
    double temp_trigger_min_c;
    double temp_trigger_max_c;
    double temp_trigger_max_rpm;
    double temp_driver_c;

    /* Automatic 5-gear transmission state (used by SOUND_PROFILE_GEARED) */
    int current_gear;       /* Active gear [1..5] */
    double vehicle_speed;   /* Virtual vehicle road speed [0.0, 1.0] */
    double fast_load;       /* Fast load tracker for spike/throttle detection */
    double slow_load;       /* Slow baseline load tracker */
    double throttle;        /* Driver throttle demand [0.0, 1.0] */
    double shift_timer;     /* Remaining shift blend time in seconds */
    double shift_cooldown;  /* Minimum hold time before next gear shift (seconds) */
    int last_shift_dir;     /* +1 upshift, -1 downshift, 0 none */
    double shift_start_rpm; /* RPM at start of gear shift */

    /* Pluggable adaptive transmission state (used by SOUND_PROFILE_GEARED) */
    double cpu_temp_c;
    int has_cpu_temp;
    double pressure_floor_c;
    double sport_factor;
    double effective_temp_c;
    AdaptiveTransSource adaptive_source;
    AdaptiveTrans default_adaptive;
    AdaptiveTransHookFn adaptive_hook;
    void *adaptive_ctx;

    double phase;           /* Primary oscillator phase [0, 2*PI) */
    double sub_phase;       /* Sub-harmonic / shaft phase [0, 2*PI) */
    double lfo_phase;       /* Subtle micro-variation phase */
    double lp_state1;       /* 2-stage / SVF filter state 1 */
    double lp_state2;       /* 2-stage / SVF filter state 2 */
    double noise_lp;        /* Filtered low-band airflow/exhaust noise state */
    double noise_bp_lp;     /* Band-pass SVF low-pass state for fan rush */
    double noise_bp_bp;     /* Band-pass SVF band-pass state for fan rush */
    double dc_prev_in;      /* DC-blocker previous input */
    double dc_prev_out;     /* DC-blocker previous output */
    uint32_t rng_state;     /* Fast deterministic PRNG state */

    /* Thermal alarm beep overlay state */
    double beep_remaining_sec;
    double beep_total_sec;
    double beep_phase;
} EngineSynth;

/* Parses a profile name ("cvt", "ev", "geared", "fan") into out_profile. Returns 0 on success. */
int sound_profile_from_str(const char *name, SoundProfile *out_profile);

/* Returns the human-readable name for a SoundProfile. */
const char *sound_profile_name(SoundProfile profile);

/* Returns non-zero if the profile is driven by CPU temperature (C) instead of CPU usage (%). */
int sound_profile_is_temp_driven(SoundProfile profile);

/* Returns the default lower threshold to start sound output for a SoundProfile
 * (CPU % for usage-driven profiles, C for temperature-driven profiles). */
double engine_synth_default_threshold(SoundProfile profile);

/* Initializes the synthesizer at the given sample rate, volume [0.0, 1.0], and profile. */
void engine_synth_init(EngineSynth *synth, double sample_rate, double volume, SoundProfile profile);

/* Updates the lower CPU % threshold [0.0, 100.0] to start sound output. */
void engine_synth_set_cpu_threshold(EngineSynth *synth, double threshold_pct);

/* Updates both averaged and instantaneous CPU usage percentages [0.0, 100.0]. */
void engine_synth_set_cpu_state(EngineSynth *synth, double avg_cpu_pct, double inst_cpu_pct);

/* Updates target CPU usage percentage [0.0, 100.0] (sets both avg and inst). */
void engine_synth_set_cpu(EngineSynth *synth, double cpu_pct);

/* Updates the CPU temperature (C) driving a temperature-driven (fan) synth.
 * [threshold, 100 C] maps to [0, 100%] load; values above 100 C clamp to full load. */
void engine_synth_set_temp(EngineSynth *synth, double temp_c);

/* Overrides the starting (idle) RPM for a synth instance (<= 0 restores profile default). */
void engine_synth_set_idle_rpm(EngineSynth *synth, double idle_rpm);

/* Configures an optional secondary temperature trigger [min_c, max_c] -> [idle, max_rpm].
 * Effective RPM becomes max(cpu_rpm, temp_rpm); max_rpm <= 0 uses profile max RPM. */
void engine_synth_set_temp_trigger(EngineSynth *synth, double min_c, double max_c, double max_rpm);

/* Updates the CPU temperature (C) used by the secondary temperature trigger. */
void engine_synth_set_temp_driver(EngineSynth *synth, double temp_c);

/* Updates CPU thermal state used by pluggable adaptive transmission. */
void engine_synth_set_thermal_state(EngineSynth *synth, double temp_c, int has_temp, double pressure_floor_c);

/* Plugs a custom adaptive transmission hook (or NULL to disable). */
void engine_synth_plug_adaptive(EngineSynth *synth, AdaptiveTransHookFn hook, void *ctx);

/* Unplugs adaptive transmission so geared mode uses static Eco shifting. */
void engine_synth_unplug_adaptive(EngineSynth *synth);

/* Enables or disables the built-in default adaptive transmission module. */
void engine_synth_set_adaptive_enabled(EngineSynth *synth, int enabled);

/* Updates master volume [0.0, 1.0]. */
void engine_synth_set_volume(EngineSynth *synth, double volume);

/* Triggers a short thermal alarm beep overlaid onto the audio stream. */
void engine_synth_trigger_beep(EngineSynth *synth);

/* Maps normalized load [0.0, 1.0] to continuous RPM for the given profile. */
double engine_synth_load_to_rpm(SoundProfile profile, double load);

/* Renders num_frames mono float samples in [-1.0, 1.0] into out_mono. */
void engine_synth_render_f32(EngineSynth *synth, float *out_mono, size_t num_frames);

/* Renders num_frames signed 16-bit PCM mono samples into out_pcm. */
void engine_synth_render_i16(EngineSynth *synth, int16_t *out_pcm, size_t num_frames);

typedef struct {
    EngineSynth tracks[MAX_MIXER_TRACKS];
    size_t num_tracks;
    double sample_rate;
    double max_volume;
    double beep_remaining_sec;
    double beep_total_sec;
    double beep_phase;
} EngineMixer;

/* Initializes a multi-track mixer for 1..MAX_MIXER_TRACKS profiles with separate volumes. */
int engine_mixer_init(EngineMixer *mixer, double sample_rate,
                      const SoundTrackConfig *tracks, size_t num_tracks);

/* Updates averaged and instantaneous CPU usage across all CPU-usage-driven mixer tracks. */
void engine_mixer_set_cpu_state(EngineMixer *mixer, double avg_cpu_pct, double inst_cpu_pct);

/* Updates the CPU temperature (C) across all temperature-driven (fan) mixer tracks. */
void engine_mixer_set_fan_temp(EngineMixer *mixer, double temp_c);

/* Updates CPU thermal state across all mixer tracks. */
void engine_mixer_set_thermal_state(EngineMixer *mixer, double temp_c, int has_temp, double pressure_floor_c);

/* Enables or disables adaptive transmission across all mixer tracks. */
void engine_mixer_set_adaptive_enabled(EngineMixer *mixer, int enabled);

/* Triggers a single thermal alarm beep mixed over all active tracks. */
void engine_mixer_trigger_beep(EngineMixer *mixer);

/* Renders num_frames mixed mono float samples in [-1.0, 1.0]. */
void engine_mixer_render_f32(EngineMixer *mixer, float *out_mono, size_t num_frames);

/* Renders num_frames mixed 16-bit PCM mono samples. */
void engine_mixer_render_i16(EngineMixer *mixer, int16_t *out_pcm, size_t num_frames);

#endif /* ENGINE_SYNTH_H */
