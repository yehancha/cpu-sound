#ifndef AUDIO_OUTPUT_H
#define AUDIO_OUTPUT_H

#include "engine_synth.h"

#include <stddef.h>

typedef struct AudioOutput AudioOutput;

/* Creates and starts a continuous CoreAudio AudioQueue stream playing 1..MAX_MIXER_TRACKS
 * profiles simultaneously with independent volumes. Returns NULL on failure. */
AudioOutput *audio_output_start_tracks(double sample_rate,
                                       const SoundTrackConfig *tracks,
                                       size_t num_tracks);

/* Single-profile convenience wrapper around audio_output_start_tracks. */
AudioOutput *audio_output_start(double sample_rate, double volume, SoundProfile profile);

/* Updates both averaged and instantaneous CPU usage [0.0, 100.0] for the running stream. */
void audio_output_set_cpu_state(AudioOutput *out, double avg_cpu_pct, double inst_cpu_pct);

/* Updates target CPU usage [0.0, 100.0] for the running audio stream. */
void audio_output_set_cpu(AudioOutput *out, double cpu_pct);

/* Updates CPU temperature and thermal pressure floor for adaptive transmission. */
void audio_output_set_thermal_state(AudioOutput *out, double temp_c, int has_temp, double pressure_floor_c);

/* Updates the CPU temperature (C) driving temperature-based (fan) tracks. */
void audio_output_set_fan_temp(AudioOutput *out, double temp_c);

/* Enables or disables adaptive transmission on the running audio stream. */
void audio_output_set_adaptive_enabled(AudioOutput *out, int enabled);

/* Returns the smoothed RPM for track_idx (0-based). */
double audio_output_get_track_rpm(AudioOutput *out, size_t track_idx);

/* Returns the active gear [1..5] for track_idx (0-based). */
int audio_output_get_track_gear(AudioOutput *out, size_t track_idx);

/* Returns the adaptive sport_factor [0.0, 1.0] for track_idx (0-based). */
double audio_output_get_track_sport_factor(AudioOutput *out, size_t track_idx);

/* Returns non-zero if track_idx (0-based) meets its lower threshold and is outputting sound. */
int audio_output_is_track_active(AudioOutput *out, size_t track_idx);

/* Returns track 0's latest smoothed RPM. */
double audio_output_get_rpm(AudioOutput *out);

/* Returns track 0's active gear [1..5]. */
int audio_output_get_gear(AudioOutput *out);

/* Triggers a short thermal alarm beep on the running audio stream. */
void audio_output_trigger_beep(AudioOutput *out);

/* Smoothly stops and frees the AudioOutput instance. */
void audio_output_stop(AudioOutput *out);

#endif /* AUDIO_OUTPUT_H */
