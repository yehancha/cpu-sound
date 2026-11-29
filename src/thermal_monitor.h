#ifndef THERMAL_MONITOR_H
#define THERMAL_MONITOR_H

#include "sliding_window.h"

#define THERMAL_ALARM_INTERVAL_SEC 10.0

typedef enum {
    THERMAL_NOMINAL = 0,
    THERMAL_MODERATE = 1,
    THERMAL_HEAVY = 2,
    THERMAL_TRAPPING = 3,
    THERMAL_SLEEPING = 4,
    THERMAL_ELEVATED = 5
} ThermalLevel;

typedef struct {
    int notify_token;
    int has_token;
    void *hid_client;
    int has_temp_sensor;
    SlidingWindow temp_window;
    double alarm_interval_sec;
    double cooldown_remaining_sec;
} ThermalMonitor;

/* Initializes the macOS thermal pressure monitor and 10s alarm scheduler.
 * Returns 0 on success (falls back gracefully if notify registration fails). */
int thermal_monitor_init(ThermalMonitor *mon, double alarm_interval_sec);

/* Releases notification resources held by ThermalMonitor. */
void thermal_monitor_destroy(ThermalMonitor *mon);

/* Reads the current macOS thermal pressure level. */
ThermalLevel thermal_monitor_read(const ThermalMonitor *mon);

/* Reads the average CPU die temperature in Celsius via macOS IOHID sensors.
 * Returns 1 if a valid hardware reading was stored into *out_temp_c, 0 if unavailable. */
int thermal_monitor_read_temp_c(const ThermalMonitor *mon, double *out_temp_c);

/* Configures the sliding window used by thermal_monitor_sample_temp_c()
 * (matching the CPU monitor's window_seconds and sample_interval_ms). */
int thermal_monitor_set_window(ThermalMonitor *mon, double window_seconds, int sample_interval_ms);

/* Pushes a CPU temperature reading (C) into the sliding window and returns the moving average. */
double thermal_monitor_push_temp_c(ThermalMonitor *mon, double temp_c);

/* Returns the current sliding-window average CPU temperature (0.0 if empty). */
double thermal_monitor_avg_temp_c(const ThermalMonitor *mon);

/* Reads the live CPU die temperature, pushes it to the sliding window, and stores
 * *out_inst_temp_c and *out_avg_temp_c (when non-NULL). Returns 1 on success, 0 if unavailable. */
int thermal_monitor_sample_temp_c(ThermalMonitor *mon, double *out_inst_temp_c, double *out_avg_temp_c);

/* Maps a discrete macOS ThermalLevel to a conservative temperature floor (C)
 * for fallback use when numeric CPU temperature is unavailable. */
double thermal_level_floor_temp_c(ThermalLevel level);

/* Returns 1 if thermal pressure is normal (Nominal), 0 otherwise. */
int thermal_level_is_normal(ThermalLevel level);

/* Returns a short human-readable label for the thermal pressure level. */
const char *thermal_level_name(ThermalLevel level);

/* Advances the alarm timer by dt_sec for the observed level.
 * Returns 1 when an alarm beep should fire (at most once per alarm_interval_sec), 0 otherwise. */
int thermal_monitor_tick(ThermalMonitor *mon, ThermalLevel level, double dt_sec);

#endif /* THERMAL_MONITOR_H */
