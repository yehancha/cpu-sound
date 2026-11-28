#ifndef ENGINE_SYNTH_H
#define ENGINE_SYNTH_H

#include <stddef.h>
#include <stdint.h>

typedef enum {
    SOUND_PROFILE_CVT = 0,
    SOUND_PROFILE_FAN = 1
} SoundProfile;

typedef struct {
    double sample_rate;
    double volume;          /* Master gain [0.0, 1.0] */
    SoundProfile profile;   /* Active synthesis profile */
    double target_cpu_pct;  /* Target CPU load [0.0, 100.0] */
    double smoothed_load;   /* Smoothed normalized load [0.0, 1.0] */
    double current_rpm;     /* Current simulated RPM */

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
} EngineSynth;

/* Parses a profile name ("cvt", "fan") into out_profile. Returns 0 on success. */
int sound_profile_from_str(const char *name, SoundProfile *out_profile);

/* Returns the human-readable name for a SoundProfile. */
const char *sound_profile_name(SoundProfile profile);

/* Initializes the synthesizer at the given sample rate, volume [0.0, 1.0], and profile. */
void engine_synth_init(EngineSynth *synth, double sample_rate, double volume, SoundProfile profile);

/* Updates the target averaged CPU usage percentage [0.0, 100.0]. */
void engine_synth_set_cpu(EngineSynth *synth, double cpu_pct);

/* Updates master volume [0.0, 1.0]. */
void engine_synth_set_volume(EngineSynth *synth, double volume);

/* Maps normalized load [0.0, 1.0] to continuous RPM for the given profile. */
double engine_synth_load_to_rpm(SoundProfile profile, double load);

/* Renders num_frames mono float samples in [-1.0, 1.0] into out_mono. */
void engine_synth_render_f32(EngineSynth *synth, float *out_mono, size_t num_frames);

/* Renders num_frames signed 16-bit PCM mono samples into out_pcm. */
void engine_synth_render_i16(EngineSynth *synth, int16_t *out_pcm, size_t num_frames);

#endif /* ENGINE_SYNTH_H */
