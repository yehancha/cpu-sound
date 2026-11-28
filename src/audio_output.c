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
    EngineSynth synth;
    _Atomic double target_cpu_pct;
    _Atomic double inst_cpu_pct;
    _Atomic double current_rpm;
    _Atomic int current_gear;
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
    engine_synth_set_cpu_state(&out->synth, avg_cpu, inst_cpu);

    unsigned int seq = atomic_load_explicit(&out->beep_seq, memory_order_relaxed);
    if (seq != out->last_beep_seq) {
        out->last_beep_seq = seq;
        engine_synth_trigger_beep(&out->synth);
    }

    int16_t *pcm = (int16_t *)buf->mAudioData;
    engine_synth_render_i16(&out->synth, pcm, AUDIO_BUFFER_FRAMES);
    buf->mAudioDataByteSize = AUDIO_BUFFER_FRAMES * sizeof(int16_t);

    atomic_store_explicit(&out->current_rpm, out->synth.current_rpm, memory_order_relaxed);
    atomic_store_explicit(&out->current_gear, out->synth.current_gear, memory_order_relaxed);

    AudioQueueEnqueueBuffer(queue, buf, 0, NULL);
}

AudioOutput *audio_output_start(double sample_rate, double volume, SoundProfile profile) {
    AudioOutput *out = calloc(1, sizeof(AudioOutput));
    if (!out) return NULL;

    double sr = (sample_rate > 0.0) ? sample_rate : 44100.0;
    engine_synth_init(&out->synth, sr, volume, profile);
    atomic_init(&out->target_cpu_pct, 0.0);
    atomic_init(&out->inst_cpu_pct, 0.0);
    atomic_init(&out->current_rpm, out->synth.current_rpm);
    atomic_init(&out->current_gear, out->synth.current_gear);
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

void audio_output_set_cpu_state(AudioOutput *out, double avg_cpu_pct, double inst_cpu_pct) {
    if (!out) return;
    atomic_store_explicit(&out->target_cpu_pct, avg_cpu_pct, memory_order_relaxed);
    atomic_store_explicit(&out->inst_cpu_pct, inst_cpu_pct, memory_order_relaxed);
}

void audio_output_set_cpu(AudioOutput *out, double cpu_pct) {
    audio_output_set_cpu_state(out, cpu_pct, cpu_pct);
}

double audio_output_get_rpm(AudioOutput *out) {
    if (!out) return 0.0;
    return atomic_load_explicit(&out->current_rpm, memory_order_relaxed);
}

int audio_output_get_gear(AudioOutput *out) {
    if (!out) return 1;
    return atomic_load_explicit(&out->current_gear, memory_order_relaxed);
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
