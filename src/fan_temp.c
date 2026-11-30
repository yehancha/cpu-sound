#include "fan_temp.h"

#include "adaptive_trans.h"

#include <math.h>
#include <string.h>

void fan_temp_init(FanTemp *ft) {
    if (!ft) return;
    memset(ft, 0, sizeof(*ft));
    AdaptiveTransConfig cfg = adaptive_trans_default_config();
    ft->virtual_temp_c = cfg.virt_ambient_c;
    ft->temp_c = cfg.virt_ambient_c;
    ft->estimated = 1;
}

double fan_temp_update(FanTemp *ft, int has_sensor, double avg_sensor_temp_c,
                       double avg_cpu_pct, double pressure_floor_c, double dt_sec) {
    if (!ft) return 0.0;

    /* Keep the fallback model warm so it is ready if the sensor drops out mid-run. */
    double avg_load = avg_cpu_pct / 100.0;
    ft->virtual_temp_c = adaptive_trans_virtual_temp_step(NULL, ft->virtual_temp_c, avg_load, dt_sec);

    if (has_sensor) {
        ft->temp_c = avg_sensor_temp_c;
        ft->estimated = 0;
    } else {
        ft->temp_c = fmax(ft->virtual_temp_c, (pressure_floor_c > 0.0) ? pressure_floor_c : 0.0);
        ft->estimated = 1;
    }
    return ft->temp_c;
}
