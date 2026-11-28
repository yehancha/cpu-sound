#ifndef THERMAL_MONITOR_H
#define THERMAL_MONITOR_H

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

/* Returns 1 if thermal pressure is normal (Nominal), 0 otherwise. */
int thermal_level_is_normal(ThermalLevel level);

/* Returns a short human-readable label for the thermal pressure level. */
const char *thermal_level_name(ThermalLevel level);

/* Advances the alarm timer by dt_sec for the observed level.
 * Returns 1 when an alarm beep should fire (at most once per alarm_interval_sec), 0 otherwise. */
int thermal_monitor_tick(ThermalMonitor *mon, ThermalLevel level, double dt_sec);

#endif /* THERMAL_MONITOR_H */
