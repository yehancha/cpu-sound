#include "thermal_monitor.h"

#include <libkern/OSThermalNotification.h>
#include <notify.h>
#include <stddef.h>

int thermal_monitor_init(ThermalMonitor *mon, double alarm_interval_sec) {
    if (!mon) return -1;

    mon->notify_token = 0;
    mon->has_token = 0;
    mon->alarm_interval_sec = (alarm_interval_sec > 0.0) ? alarm_interval_sec : THERMAL_ALARM_INTERVAL_SEC;
    mon->cooldown_remaining_sec = 0.0;

    uint32_t rc = notify_register_check(kOSThermalNotificationPressureLevelName, &mon->notify_token);
    if (rc == NOTIFY_STATUS_OK) {
        mon->has_token = 1;
    }
    return 0;
}

void thermal_monitor_destroy(ThermalMonitor *mon) {
    if (!mon) return;
    if (mon->has_token) {
        notify_cancel(mon->notify_token);
        mon->has_token = 0;
    }
}

ThermalLevel thermal_monitor_read(const ThermalMonitor *mon) {
    if (!mon || !mon->has_token) {
        return THERMAL_NOMINAL;
    }

    uint64_t state = 0;
    uint32_t rc = notify_get_state(mon->notify_token, &state);
    if (rc != NOTIFY_STATUS_OK) {
        return THERMAL_NOMINAL;
    }

    switch (state) {
        case kOSThermalPressureLevelNominal:  return THERMAL_NOMINAL;
        case kOSThermalPressureLevelModerate: return THERMAL_MODERATE;
        case kOSThermalPressureLevelHeavy:    return THERMAL_HEAVY;
        case kOSThermalPressureLevelTrapping: return THERMAL_TRAPPING;
        case kOSThermalPressureLevelSleeping: return THERMAL_SLEEPING;
        default:                              return THERMAL_ELEVATED;
    }
}

int thermal_level_is_normal(ThermalLevel level) {
    return level == THERMAL_NOMINAL;
}

const char *thermal_level_name(ThermalLevel level) {
    switch (level) {
        case THERMAL_NOMINAL:  return "Nominal";
        case THERMAL_MODERATE: return "Moderate";
        case THERMAL_HEAVY:    return "Heavy";
        case THERMAL_TRAPPING: return "Trapping";
        case THERMAL_SLEEPING: return "Sleeping";
        case THERMAL_ELEVATED:
        default:               return "Elevated";
    }
}

int thermal_monitor_tick(ThermalMonitor *mon, ThermalLevel level, double dt_sec) {
    if (!mon) return 0;
    if (dt_sec > 0.0 && mon->cooldown_remaining_sec > 0.0) {
        mon->cooldown_remaining_sec -= dt_sec;
        if (mon->cooldown_remaining_sec <= 1e-9) {
            mon->cooldown_remaining_sec = 0.0;
        }
    }

    if (!thermal_level_is_normal(level) && mon->cooldown_remaining_sec <= 0.0) {
        mon->cooldown_remaining_sec = mon->alarm_interval_sec;
        return 1;
    }
    return 0;
}
