#ifndef AUDIO_OUTPUT_H
#define AUDIO_OUTPUT_H

#include "engine_synth.h"

typedef struct AudioOutput AudioOutput;

/* Creates and starts a continuous CoreAudio AudioQueue output stream
 * using the provided sample rate (e.g., 44100.0), volume [0.0, 1.0], and profile.
 * Returns NULL on failure. */
AudioOutput *audio_output_start(double sample_rate, double volume, SoundProfile profile);

/* Updates both averaged and instantaneous CPU usage [0.0, 100.0] for the running stream. */
void audio_output_set_cpu_state(AudioOutput *out, double avg_cpu_pct, double inst_cpu_pct);

/* Updates target CPU usage [0.0, 100.0] for the running audio stream. */
void audio_output_set_cpu(AudioOutput *out, double cpu_pct);

/* Returns the synthesizer's latest smoothed RPM. */
double audio_output_get_rpm(AudioOutput *out);

/* Returns the active gear [1..5] (used by the geared profile). */
int audio_output_get_gear(AudioOutput *out);

/* Triggers a short thermal alarm beep on the running audio stream. */
void audio_output_trigger_beep(AudioOutput *out);

/* Smoothly stops and frees the AudioOutput instance. */
void audio_output_stop(AudioOutput *out);

#endif /* AUDIO_OUTPUT_H */
