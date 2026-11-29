#include "thermal_monitor.h"

#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/hidsystem/IOHIDEventSystemClient.h>
#include <libkern/OSThermalNotification.h>
#include <notify.h>
#include <stddef.h>
#include <string.h>

typedef struct __IOHIDEvent *IOHIDEventRef;
typedef struct __IOHIDServiceClient *IOHIDServiceClientRef;

extern IOHIDEventSystemClientRef IOHIDEventSystemClientCreate(CFAllocatorRef allocator);
extern int IOHIDEventSystemClientSetMatching(IOHIDEventSystemClientRef client, CFDictionaryRef match);
extern CFArrayRef IOHIDEventSystemClientCopyServices(IOHIDEventSystemClientRef client);
extern IOHIDEventRef IOHIDServiceClientCopyEvent(IOHIDServiceClientRef service, int64_t type, int32_t options, int64_t timeout);
extern CFTypeRef IOHIDServiceClientCopyProperty(IOHIDServiceClientRef service, CFStringRef key);
extern double IOHIDEventGetFloatValue(IOHIDEventRef event, int32_t field);

#define HID_EVENT_TYPE_TEMPERATURE 15
#define HID_EVENT_FIELD_TEMPERATURE_LEVEL (HID_EVENT_TYPE_TEMPERATURE << 16)

static int is_cpu_die_sensor_name(const char *name) {
    if (!name || name[0] == '\0') return 0;

    /* Exclude calibration, board/ambient tdev, battery, storage, and non-CPU blocks */
    if (strstr(name, "tcal") || strstr(name, "tdev") || strstr(name, "battery") ||
        strstr(name, "NAND") || strstr(name, "GPU") || strstr(name, "ANE") ||
        strstr(name, "ISP") || strstr(name, "TP")) {
        return 0;
    }

    /* Match Apple Silicon CPU clusters / die sensors and Intel CPU package sensors */
    if (strstr(name, "pACC") || strstr(name, "eACC") ||
        strstr(name, "tdie") || strstr(name, "SOC") ||
        strstr(name, "CPU") || strstr(name, "TC0")) {
        return 1;
    }
    return 0;
}

static void init_hid_temp_client(ThermalMonitor *mon) {
    int page = 0xff00;
    int usage = 5;
    CFNumberRef page_num = CFNumberCreate(kCFAllocatorDefault, kCFNumberIntType, &page);
    CFNumberRef usage_num = CFNumberCreate(kCFAllocatorDefault, kCFNumberIntType, &usage);
    if (!page_num || !usage_num) {
        if (page_num) CFRelease(page_num);
        if (usage_num) CFRelease(usage_num);
        return;
    }

    const void *keys[2] = { CFSTR("PrimaryUsagePage"), CFSTR("PrimaryUsage") };
    const void *vals[2] = { page_num, usage_num };
    CFDictionaryRef match = CFDictionaryCreate(
        kCFAllocatorDefault,
        keys,
        vals,
        2,
        &kCFTypeDictionaryKeyCallBacks,
        &kCFTypeDictionaryValueCallBacks
    );
    CFRelease(page_num);
    CFRelease(usage_num);
    if (!match) return;

    IOHIDEventSystemClientRef client = IOHIDEventSystemClientCreate(kCFAllocatorDefault);
    if (client) {
        IOHIDEventSystemClientSetMatching(client, match);
        mon->hid_client = (void *)client;
        mon->has_temp_sensor = 1;
    }
    CFRelease(match);
}

int thermal_monitor_init(ThermalMonitor *mon, double alarm_interval_sec) {
    if (!mon) return -1;

    mon->notify_token = 0;
    mon->has_token = 0;
    mon->hid_client = NULL;
    mon->has_temp_sensor = 0;
    mon->temp_window.samples = NULL;
    mon->temp_window.capacity = 0;
    mon->temp_window.head = 0;
    mon->temp_window.count = 0;
    mon->temp_window.running_sum = 0.0;
    mon->alarm_interval_sec = (alarm_interval_sec > 0.0) ? alarm_interval_sec : THERMAL_ALARM_INTERVAL_SEC;
    mon->cooldown_remaining_sec = 0.0;

    uint32_t rc = notify_register_check(kOSThermalNotificationPressureLevelName, &mon->notify_token);
    if (rc == NOTIFY_STATUS_OK) {
        mon->has_token = 1;
    }

    init_hid_temp_client(mon);
    return 0;
}

void thermal_monitor_destroy(ThermalMonitor *mon) {
    if (!mon) return;
    if (mon->has_token) {
        notify_cancel(mon->notify_token);
        mon->has_token = 0;
    }
    if (mon->hid_client) {
        CFRelease((CFTypeRef)mon->hid_client);
        mon->hid_client = NULL;
    }
    sliding_window_destroy(&mon->temp_window);
    mon->has_temp_sensor = 0;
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

int thermal_monitor_read_temp_c(const ThermalMonitor *mon, double *out_temp_c) {
    if (!mon || !mon->has_temp_sensor || !mon->hid_client) {
        return 0;
    }

    IOHIDEventSystemClientRef client = (IOHIDEventSystemClientRef)mon->hid_client;
    CFArrayRef services = IOHIDEventSystemClientCopyServices(client);
    if (!services) {
        return 0;
    }

    double sum_c = 0.0;
    int valid_count = 0;
    CFIndex count = CFArrayGetCount(services);

    for (CFIndex i = 0; i < count; i++) {
        IOHIDServiceClientRef sc = (IOHIDServiceClientRef)CFArrayGetValueAtIndex(services, i);
        if (!sc) continue;

        CFTypeRef prop = IOHIDServiceClientCopyProperty(sc, CFSTR("Product"));
        char name[128] = "";
        if (prop && CFGetTypeID(prop) == CFStringGetTypeID()) {
            CFStringGetCString((CFStringRef)prop, name, sizeof(name), kCFStringEncodingUTF8);
        }
        if (prop) CFRelease(prop);

        if (!is_cpu_die_sensor_name(name)) {
            continue;
        }

        IOHIDEventRef ev = IOHIDServiceClientCopyEvent(sc, HID_EVENT_TYPE_TEMPERATURE, 0, 0);
        if (!ev) continue;

        double temp_c = IOHIDEventGetFloatValue(ev, HID_EVENT_FIELD_TEMPERATURE_LEVEL);
        CFRelease(ev);

        if (temp_c >= 10.0 && temp_c <= 130.0) {
            sum_c += temp_c;
            valid_count++;
        }
    }

    CFRelease(services);
    if (valid_count <= 0) {
        return 0;
    }

    if (out_temp_c) {
        *out_temp_c = sum_c / (double)valid_count;
    }
    return 1;
}

int thermal_monitor_set_window(ThermalMonitor *mon, double window_seconds, int sample_interval_ms) {
    if (!mon) return -1;
    sliding_window_destroy(&mon->temp_window);
    return sliding_window_init(&mon->temp_window, window_seconds, sample_interval_ms);
}

double thermal_monitor_push_temp_c(ThermalMonitor *mon, double temp_c) {
    if (!mon || !mon->temp_window.samples || mon->temp_window.capacity == 0) {
        return temp_c;
    }
    return sliding_window_push(&mon->temp_window, temp_c);
}

double thermal_monitor_avg_temp_c(const ThermalMonitor *mon) {
    if (!mon) return 0.0;
    return sliding_window_average(&mon->temp_window);
}

int thermal_monitor_sample_temp_c(ThermalMonitor *mon, double *out_inst_temp_c, double *out_avg_temp_c) {
    double inst = 0.0;
    if (!thermal_monitor_read_temp_c(mon, &inst)) {
        return 0;
    }
    double avg = thermal_monitor_push_temp_c(mon, inst);
    if (out_inst_temp_c) *out_inst_temp_c = inst;
    if (out_avg_temp_c) *out_avg_temp_c = avg;
    return 1;
}

double thermal_level_floor_temp_c(ThermalLevel level) {
    switch (level) {
        case THERMAL_NOMINAL:  return 0.0;
        case THERMAL_MODERATE: return 70.0;
        case THERMAL_HEAVY:    return 85.0;
        case THERMAL_TRAPPING:
        case THERMAL_SLEEPING: return 95.0;
        case THERMAL_ELEVATED:
        default:               return 65.0;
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
