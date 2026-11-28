#ifndef ENGINE_SYNTH_H
#define ENGINE_SYNTH_H

#include <stddef.h>
#include <stdint.h>

typedef struct {
    double sample_rate;
    double volume;          /* Master gain [0.0, 1.0] */
    double target_cpu_pct;  /* Target CPU load [0.0, 100.0] */
    double smoothed_load;   /* Smoothed normalized load [0.0, 1.0] */
    double current_rpm;     /* Current simulated CVT RPM */

    double phase;           /* Main firing phase [0, 2*PI) */
    double sub_phase;       /* Half-order crankshaft phase [0, 2*PI) */
    double lfo_phase;       /* Subtle idle/load micro-variation phase */
    double lp_state1;       /* 2-stage low-pass filter state 1 */
    double lp_state2;       /* 2-stage low-pass filter state 2 */
    double noise_lp;        /* Filtered intake/exhaust noise state */
    double dc_prev_in;      /* DC-blocker previous input */
    double dc_prev_out;     /* DC-blocker previous output */
    uint32_t rng_state;     /* Fast deterministic PRNG state */
} EngineSynth;

/* Initializes the CVT engine synthesizer at the given sample rate and volume [0.0, 1.0]. */
void engine_synth_init(EngineSynth *synth, double sample_rate, double volume);

/* Updates the target averaged CPU usage percentage [0.0, 100.0]. */
void engine_synth_set_cpu(EngineSynth *synth, double cpu_pct);

/* Updates master volume [0.0, 1.0]. */
void engine_synth_set_volume(EngineSynth *synth, double volume);

/* Maps normalized load [0.0, 1.0] to continuous CVT RPM [800, 6500]. */
double engine_synth_load_to_rpm(double load);

/* Renders num_frames mono float samples in [-1.0, 1.0] into out_mono. */
void engine_synth_render_f32(EngineSynth *synth, float *out_mono, size_t num_frames);

/* Renders num_frames signed 16-bit PCM mono samples into out_pcm. */
void engine_synth_render_i16(EngineSynth *synth, int16_t *out_pcm, size_t num_frames);

#endif /* ENGINE_SYNTH_H */
