#include "audio_output.h"

#include <AudioToolbox/AudioToolbox.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdlib.h>

#define AUDIO_NUM_BUFFERS 3
#define AUDIO_BUFFER_FRAMES 1024

struct AudioOutput {
    AudioQueueRef queue;
    AudioQueueBufferRef buffers[AUDIO_NUM_BUFFERS];
    EngineMixer mixer;
    _Atomic double target_cpu_pct;
    _Atomic double inst_cpu_pct;
    _Atomic double cpu_temp_c;
    _Atomic int has_cpu_temp;
    _Atomic double pressure_floor_c;
    _Atomic double fan_temp_c;
    _Atomic int adaptive_enabled;
    int last_adaptive_enabled;
    _Atomic double track_rpms[MAX_MIXER_TRACKS];
    _Atomic int track_gears[MAX_MIXER_TRACKS];
    _Atomic double track_sport_factors[MAX_MIXER_TRACKS];
    _Atomic int track_active[MAX_MIXER_TRACKS];
    _Atomic unsigned int beep_seq;
    unsigned int last_beep_seq;
    _Atomic int stopping;
};

static void audio_queue_callback(void *user_data, AudioQueueRef queue, AudioQueueBufferRef buf) {
    AudioOutput *out = (AudioOutput *)user_data;
    if (!out) return;

    if (atomic_load_explicit(&out->stopping, memory_order_relaxed)) {
        return;
    }

    double avg_cpu = atomic_load_explicit(&out->target_cpu_pct, memory_order_relaxed);
    double inst_cpu = atomic_load_explicit(&out->inst_cpu_pct, memory_order_relaxed);
    engine_mixer_set_cpu_state(&out->mixer, avg_cpu, inst_cpu);

    double temp_c = atomic_load_explicit(&out->cpu_temp_c, memory_order_relaxed);
    int has_temp = atomic_load_explicit(&out->has_cpu_temp, memory_order_relaxed);
    double floor_c = atomic_load_explicit(&out->pressure_floor_c, memory_order_relaxed);
    engine_mixer_set_thermal_state(&out->mixer, temp_c, has_temp, floor_c);
    engine_mixer_set_fan_temp(&out->mixer, atomic_load_explicit(&out->fan_temp_c, memory_order_relaxed));

    int adapt_en = atomic_load_explicit(&out->adaptive_enabled, memory_order_relaxed);
    if (adapt_en != out->last_adaptive_enabled) {
        out->last_adaptive_enabled = adapt_en;
        engine_mixer_set_adaptive_enabled(&out->mixer, adapt_en);
    }

    unsigned int seq = atomic_load_explicit(&out->beep_seq, memory_order_relaxed);
    if (seq != out->last_beep_seq) {
        out->last_beep_seq = seq;
        engine_mixer_trigger_beep(&out->mixer);
    }

    int16_t *pcm = (int16_t *)buf->mAudioData;
    engine_mixer_render_i16(&out->mixer, pcm, AUDIO_BUFFER_FRAMES);
    buf->mAudioDataByteSize = AUDIO_BUFFER_FRAMES * sizeof(int16_t);

    for (size_t i = 0; i < out->mixer.num_tracks; i++) {
        atomic_store_explicit(&out->track_rpms[i], out->mixer.tracks[i].current_rpm, memory_order_relaxed);
        atomic_store_explicit(&out->track_gears[i], out->mixer.tracks[i].current_gear, memory_order_relaxed);
        atomic_store_explicit(&out->track_sport_factors[i], out->mixer.tracks[i].sport_factor, memory_order_relaxed);
        atomic_store_explicit(&out->track_active[i], out->mixer.tracks[i].output_active, memory_order_relaxed);
    }

    AudioQueueEnqueueBuffer(queue, buf, 0, NULL);
}

AudioOutput *audio_output_start_tracks(double sample_rate,
                                       const SoundTrackConfig *tracks,
                                       size_t num_tracks) {
    AudioOutput *out = calloc(1, sizeof(AudioOutput));
    if (!out) return NULL;

    double sr = (sample_rate > 0.0) ? sample_rate : 44100.0;
    if (engine_mixer_init(&out->mixer, sr, tracks, num_tracks) != 0) {
        free(out);
        return NULL;
    }

    atomic_init(&out->target_cpu_pct, 0.0);
    atomic_init(&out->inst_cpu_pct, 0.0);
    atomic_init(&out->cpu_temp_c, 38.0);
    atomic_init(&out->has_cpu_temp, 0);
    atomic_init(&out->pressure_floor_c, 0.0);
    atomic_init(&out->fan_temp_c, 0.0);
    atomic_init(&out->adaptive_enabled, 1);
    out->last_adaptive_enabled = 1;
    for (size_t i = 0; i < MAX_MIXER_TRACKS; i++) {
        double rpm = (i < out->mixer.num_tracks) ? out->mixer.tracks[i].current_rpm : 0.0;
        int gear = (i < out->mixer.num_tracks) ? out->mixer.tracks[i].current_gear : 1;
        int active = (i < out->mixer.num_tracks) ? out->mixer.tracks[i].output_active : 0;
        atomic_init(&out->track_rpms[i], rpm);
        atomic_init(&out->track_gears[i], gear);
        atomic_init(&out->track_sport_factors[i], 0.0);
        atomic_init(&out->track_active[i], active);
    }
    atomic_init(&out->beep_seq, 0);
    out->last_beep_seq = 0;
    atomic_init(&out->stopping, 0);

    AudioStreamBasicDescription fmt = {0};
    fmt.mSampleRate = sr;
    fmt.mFormatID = kAudioFormatLinearPCM;
    fmt.mFormatFlags = kLinearPCMFormatFlagIsSignedInteger | kLinearPCMFormatFlagIsPacked;
    fmt.mFramesPerPacket = 1;
    fmt.mChannelsPerFrame = 1;
    fmt.mBitsPerChannel = 16;
    fmt.mBytesPerFrame = sizeof(int16_t);
    fmt.mBytesPerPacket = sizeof(int16_t);

    OSStatus status = AudioQueueNewOutput(
        &fmt,
        audio_queue_callback,
        out,
        NULL,
        NULL,
        0,
        &out->queue
    );
    if (status != noErr || !out->queue) {
        free(out);
        return NULL;
    }

    UInt32 buf_bytes = AUDIO_BUFFER_FRAMES * sizeof(int16_t);
    for (int i = 0; i < AUDIO_NUM_BUFFERS; i++) {
        status = AudioQueueAllocateBuffer(out->queue, buf_bytes, &out->buffers[i]);
        if (status != noErr || !out->buffers[i]) {
            AudioQueueDispose(out->queue, true);
            free(out);
            return NULL;
        }
        audio_queue_callback(out, out->queue, out->buffers[i]);
    }

    status = AudioQueueStart(out->queue, NULL);
    if (status != noErr) {
        AudioQueueDispose(out->queue, true);
        free(out);
        return NULL;
    }

    return out;
}

AudioOutput *audio_output_start(double sample_rate, double volume, SoundProfile profile) {
    SoundTrackConfig track = { .profile = profile, .volume = volume };
    return audio_output_start_tracks(sample_rate, &track, 1);
}

void audio_output_set_cpu_state(AudioOutput *out, double avg_cpu_pct, double inst_cpu_pct) {
    if (!out) return;
    atomic_store_explicit(&out->target_cpu_pct, avg_cpu_pct, memory_order_relaxed);
    atomic_store_explicit(&out->inst_cpu_pct, inst_cpu_pct, memory_order_relaxed);
}

void audio_output_set_cpu(AudioOutput *out, double cpu_pct) {
    audio_output_set_cpu_state(out, cpu_pct, cpu_pct);
}

void audio_output_set_thermal_state(AudioOutput *out, double temp_c, int has_temp, double pressure_floor_c) {
    if (!out) return;
    atomic_store_explicit(&out->cpu_temp_c, temp_c, memory_order_relaxed);
    atomic_store_explicit(&out->has_cpu_temp, has_temp ? 1 : 0, memory_order_relaxed);
    atomic_store_explicit(&out->pressure_floor_c, (pressure_floor_c > 0.0) ? pressure_floor_c : 0.0, memory_order_relaxed);
}

void audio_output_set_fan_temp(AudioOutput *out, double temp_c) {
    if (!out) return;
    atomic_store_explicit(&out->fan_temp_c, temp_c, memory_order_relaxed);
}

void audio_output_set_adaptive_enabled(AudioOutput *out, int enabled) {
    if (!out) return;
    atomic_store_explicit(&out->adaptive_enabled, enabled ? 1 : 0, memory_order_relaxed);
}

double audio_output_get_track_rpm(AudioOutput *out, size_t track_idx) {
    if (!out || track_idx >= out->mixer.num_tracks) return 0.0;
    return atomic_load_explicit(&out->track_rpms[track_idx], memory_order_relaxed);
}

int audio_output_get_track_gear(AudioOutput *out, size_t track_idx) {
    if (!out || track_idx >= out->mixer.num_tracks) return 1;
    return atomic_load_explicit(&out->track_gears[track_idx], memory_order_relaxed);
}

double audio_output_get_track_sport_factor(AudioOutput *out, size_t track_idx) {
    if (!out || track_idx >= out->mixer.num_tracks) return 0.0;
    return atomic_load_explicit(&out->track_sport_factors[track_idx], memory_order_relaxed);
}

int audio_output_is_track_active(AudioOutput *out, size_t track_idx) {
    if (!out || track_idx >= out->mixer.num_tracks) return 0;
    return atomic_load_explicit(&out->track_active[track_idx], memory_order_relaxed);
}

double audio_output_get_rpm(AudioOutput *out) {
    return audio_output_get_track_rpm(out, 0);
}

int audio_output_get_gear(AudioOutput *out) {
    return audio_output_get_track_gear(out, 0);
}

void audio_output_trigger_beep(AudioOutput *out) {
    if (!out) return;
    atomic_fetch_add_explicit(&out->beep_seq, 1, memory_order_relaxed);
}

void audio_output_stop(AudioOutput *out) {
    if (!out) return;
    atomic_store_explicit(&out->stopping, 1, memory_order_relaxed);
    if (out->queue) {
        AudioQueueStop(out->queue, true);
        AudioQueueDispose(out->queue, true);
        out->queue = NULL;
    }
    free(out);
}
