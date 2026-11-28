#include "cpu_monitor.h"

#include <mach/mach.h>
#include <mach/processor_info.h>
#include <math.h>
#include <stdlib.h>

static double clamp_pct(double val) {
    if (val < 0.0) return 0.0;
    if (val > 100.0) return 100.0;
    return val;
}

int cpu_monitor_init(CpuMonitor *mon, double window_seconds, int sample_interval_ms) {
    if (!mon || window_seconds <= 0.0 || sample_interval_ms <= 0) {
        return -1;
    }

    double samples_f = (window_seconds * 1000.0) / (double)sample_interval_ms;
    size_t cap = (size_t)llround(samples_f);
    if (cap < 1) {
        cap = 1;
    }

    mon->samples = calloc(cap, sizeof(double));
    if (!mon->samples) {
        return -1;
    }

    mon->capacity = cap;
    mon->head = 0;
    mon->count = 0;
    mon->running_sum = 0.0;
    mon->prev_user = 0;
    mon->prev_system = 0;
    mon->prev_idle = 0;
    mon->prev_nice = 0;
    mon->has_prev_ticks = 0;
    return 0;
}

void cpu_monitor_destroy(CpuMonitor *mon) {
    if (!mon) return;
    free(mon->samples);
    mon->samples = NULL;
    mon->capacity = 0;
    mon->head = 0;
    mon->count = 0;
    mon->running_sum = 0.0;
}

double cpu_monitor_push_sample(CpuMonitor *mon, double instant_pct) {
    if (!mon || !mon->samples || mon->capacity == 0) {
        return 0.0;
    }

    double clamped = clamp_pct(instant_pct);
    if (mon->count == mon->capacity) {
        mon->running_sum -= mon->samples[mon->head];
    } else {
        mon->count++;
    }

    mon->samples[mon->head] = clamped;
    mon->running_sum += clamped;
    mon->head = (mon->head + 1) % mon->capacity;

    /* Guard against floating-point drift on long runs. */
    if (mon->running_sum < 0.0) {
        mon->running_sum = 0.0;
    }
    return cpu_monitor_average(mon);
}

double cpu_monitor_average(const CpuMonitor *mon) {
    if (!mon || mon->count == 0) {
        return 0.0;
    }
    return clamp_pct(mon->running_sum / (double)mon->count);
}

int cpu_monitor_sample(CpuMonitor *mon, double *instant_pct, double *avg_pct) {
    if (!mon) return -1;

    natural_t num_cpus = 0;
    processor_info_array_t cpu_info = NULL;
    mach_msg_type_number_t num_cpu_info = 0;

    kern_return_t kr = host_processor_info(
        mach_host_self(),
        PROCESSOR_CPU_LOAD_INFO,
        &num_cpus,
        &cpu_info,
        &num_cpu_info
    );
    if (kr != KERN_SUCCESS || !cpu_info) {
        return -1;
    }

    unsigned long long user = 0;
    unsigned long long system = 0;
    unsigned long long idle = 0;
    unsigned long long nice = 0;

    for (natural_t i = 0; i < num_cpus; i++) {
        size_t base = (size_t)i * CPU_STATE_MAX;
        user += (unsigned long long)(unsigned int)cpu_info[base + CPU_STATE_USER];
        system += (unsigned long long)(unsigned int)cpu_info[base + CPU_STATE_SYSTEM];
        idle += (unsigned long long)(unsigned int)cpu_info[base + CPU_STATE_IDLE];
        nice += (unsigned long long)(unsigned int)cpu_info[base + CPU_STATE_NICE];
    }

    vm_deallocate(
        mach_task_self(),
        (vm_address_t)cpu_info,
        (vm_size_t)num_cpu_info * sizeof(integer_t)
    );

    if (!mon->has_prev_ticks) {
        mon->prev_user = user;
        mon->prev_system = system;
        mon->prev_idle = idle;
        mon->prev_nice = nice;
        mon->has_prev_ticks = 1;
        if (instant_pct) *instant_pct = 0.0;
        if (avg_pct) *avg_pct = cpu_monitor_average(mon);
        return 0;
    }

    unsigned long long d_user = user - mon->prev_user;
    unsigned long long d_system = system - mon->prev_system;
    unsigned long long d_idle = idle - mon->prev_idle;
    unsigned long long d_nice = nice - mon->prev_nice;

    mon->prev_user = user;
    mon->prev_system = system;
    mon->prev_idle = idle;
    mon->prev_nice = nice;

    unsigned long long busy = d_user + d_system + d_nice;
    unsigned long long total = busy + d_idle;

    double inst = (total > 0) ? ((double)busy * 100.0 / (double)total) : 0.0;
    double avg = cpu_monitor_push_sample(mon, inst);

    if (instant_pct) *instant_pct = inst;
    if (avg_pct) *avg_pct = avg;
    return 0;
}
