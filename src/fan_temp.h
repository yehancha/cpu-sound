#ifndef FAN_TEMP_H
#define FAN_TEMP_H

/* Produces the CPU temperature (C) that drives the temperature-based `fan` profile.
 *
 * With a live sensor reading, it passes through the averaged CPU die temperature
 * computed by ThermalMonitor (the same average shown in the HUD). Without one, it
 * falls back to the same estimate as adaptive transmission: a virtual RC thermal
 * model driven by averaged CPU load, raised to the macOS thermal pressure floor. */
typedef struct {
    double virtual_temp_c;   /* Fallback virtual thermal model state (C) */
    double temp_c;           /* Latest driver temperature (C) */
    int estimated;           /* Non-zero if temp_c came from the fallback estimate */
} FanTemp;

/* Initializes FanTemp to its ambient baseline. */
void fan_temp_init(FanTemp *ft);

/* Advances the source by dt_sec and returns the driver temperature (C).
 * has_sensor/avg_sensor_temp_c: averaged CPU die reading from ThermalMonitor
 *   (ignored when has_sensor is 0).
 * avg_cpu_pct: averaged CPU usage [0, 100] driving the fallback virtual model.
 * pressure_floor_c: fallback temperature floor from macOS thermal pressure. */
double fan_temp_update(FanTemp *ft, int has_sensor, double avg_sensor_temp_c,
                       double avg_cpu_pct, double pressure_floor_c, double dt_sec);

#endif /* FAN_TEMP_H */
