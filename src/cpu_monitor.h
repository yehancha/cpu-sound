#ifndef CPU_MONITOR_H
#define CPU_MONITOR_H

#include <stddef.h>

typedef struct {
    double *samples;
    size_t capacity;
    size_t head;
    size_t count;
    double running_sum;

    unsigned long long prev_user;
    unsigned long long prev_system;
    unsigned long long prev_idle;
    unsigned long long prev_nice;
    int has_prev_ticks;
} CpuMonitor;

/* Initializes the CPU monitor with a sliding window of window_seconds
 * sampled at sample_interval_ms. Returns 0 on success, -1 on allocation failure. */
int cpu_monitor_init(CpuMonitor *mon, double window_seconds, int sample_interval_ms);

/* Frees resources allocated by CpuMonitor. */
void cpu_monitor_destroy(CpuMonitor *mon);

/* Feeds an instantaneous CPU percentage [0.0, 100.0] into the sliding window
 * and returns the current moving average. */
double cpu_monitor_push_sample(CpuMonitor *mon, double instant_pct);

/* Returns the current moving average CPU percentage [0.0, 100.0]. */
double cpu_monitor_average(const CpuMonitor *mon);

/* Reads current host CPU ticks via Mach host_processor_info, computes the
 * instantaneous CPU usage since the previous call, pushes it to the window,
 * and stores instant_pct (if non-NULL) and avg_pct (if non-NULL).
 * Returns 0 on success, -1 on system error. */
int cpu_monitor_sample(CpuMonitor *mon, double *instant_pct, double *avg_pct);

#endif /* CPU_MONITOR_H */
