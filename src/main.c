#include "audio_output.h"
#include "cli.h"
#include "cpu_monitor.h"
#include "fan_temp.h"
#include "thermal_monitor.h"

#include <signal.h>
#include <stdio.h>
#include <sys/ioctl.h>
#include <unistd.h>

#define SAMPLE_RATE_HZ 44100.0
#define POLL_INTERVAL_MS 100
#define THERMAL_WINDOW_MULTIPLIER 10.0
#define STATUS_BAR_WIDTH 16

static volatile sig_atomic_t g_running = 1;

static void handle_signal(int sig) {
    (void)sig;
    g_running = 0;
}

static void format_bar(double pct, char *buf, size_t width) {
    size_t filled = (size_t)((pct / 100.0) * (double)width + 0.5);
    if (filled > width) filled = width;
    for (size_t i = 0; i < width; i++) {
        buf[i] = (i < filled) ? '#' : '-';
    }
    buf[width] = '\0';
}

static int get_terminal_cols(void) {
    struct winsize ws;
    if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &ws) == 0 && ws.ws_col > 0) {
        return (int)ws.ws_col;
    }
    return 80;
}

static const char *short_profile_label(SoundProfile profile) {
    switch (profile) {
        case SOUND_PROFILE_CVT:    return "CVT";
        case SOUND_PROFILE_EV:     return "EV";
        case SOUND_PROFILE_GEARED: return "Geared";
        case SOUND_PROFILE_FAN:    return "Fan";
        default:                   return "Sound";
    }
}

static void print_header(const AppConfig *cfg) {
    printf("CPU Sound (");
    for (size_t i = 0; i < cfg->num_tracks; i++) {
        if (i > 0) printf(" + ");
        printf("%s @ %.0f%%",
               sound_profile_name(cfg->tracks[i].profile),
               cfg->tracks[i].volume * 100.0);
        if (sound_profile_is_temp_driven(cfg->tracks[i].profile)) {
            printf(" [%g-100C]", cfg->tracks[i].cpu_threshold);
        } else if (cfg->tracks[i].has_temp_trigger) {
            printf(" [%g-100%%|%g-%gC]",
                   cfg->tracks[i].cpu_threshold,
                   cfg->tracks[i].temp_threshold_c,
                   cfg->tracks[i].temp_max_c);
        } else if (cfg->tracks[i].cpu_threshold > 0.0) {
            printf(" [%g-100%%]", cfg->tracks[i].cpu_threshold);
        }
    }
    printf(") | Avg: %.1fs (Therm: %.1fs) | Press Ctrl+C to stop\n",
           cfg->interval_sec,
           cfg->interval_sec * THERMAL_WINDOW_MULTIPLIER);
    fflush(stdout);
}

static void format_tracks_telemetry(const AppConfig *cfg, AudioOutput *audio, const FanTemp *fan,
                                    char *buf, size_t buf_sz) {
    size_t used = 0;
    buf[0] = '\0';
    /* "~" marks a fan temperature estimated from CPU load / thermal pressure (no sensor). */
    const char *est = fan->estimated ? "~" : "";

    if (cfg->num_tracks == 1) {
        int is_fan = sound_profile_is_temp_driven(cfg->tracks[0].profile);
        if (!audio_output_is_track_active(audio, 0)) {
            if (is_fan) {
                snprintf(buf, buf_sz, "Off (%s%.1fC <= %gC)", est, fan->temp_c, cfg->tracks[0].cpu_threshold);
            } else {
                snprintf(buf, buf_sz, "Off (<=%g%%)", cfg->tracks[0].cpu_threshold);
            }
            return;
        }
        double rpm = audio_output_get_track_rpm(audio, 0);
        if (is_fan) {
            snprintf(buf, buf_sz, "%4.0f RPM @ %s%.1fC", rpm, est, fan->temp_c);
        } else if (cfg->tracks[0].profile == SOUND_PROFILE_GEARED) {
            double sport = audio_output_get_track_sport_factor(audio, 0);
            int gear = audio_output_get_track_gear(audio, 0);
            if (sport >= 0.01) {
                snprintf(buf, buf_sz, "G%d(S%.0f%%) | %4.0f RPM", gear, sport * 100.0, rpm);
            } else {
                snprintf(buf, buf_sz, "G%d | %4.0f RPM", gear, rpm);
            }
        } else {
            snprintf(buf, buf_sz, "%4.0f RPM", rpm);
        }
        return;
    }

    for (size_t i = 0; i < cfg->num_tracks && used + 1 < buf_sz; i++) {
        const char *name = short_profile_label(cfg->tracks[i].profile);
        int is_fan = sound_profile_is_temp_driven(cfg->tracks[i].profile);
        int written = 0;
        if (i > 0) {
            written = snprintf(buf + used, buf_sz - used, " | ");
            if (written > 0) used += ((size_t)written < buf_sz - used) ? (size_t)written : (buf_sz - used - 1);
        }
        if (is_fan) {
            if (!audio_output_is_track_active(audio, i)) {
                written = snprintf(buf + used, buf_sz - used, "%s%s:Off(%.0fC)", name, est, fan->temp_c);
            } else {
                written = snprintf(buf + used, buf_sz - used, "%s%s:%.0f(%.0fC)",
                                   name, est, audio_output_get_track_rpm(audio, i), fan->temp_c);
            }
        } else if (!audio_output_is_track_active(audio, i)) {
            written = snprintf(buf + used, buf_sz - used, "%s:Off", name);
        } else {
            double rpm = audio_output_get_track_rpm(audio, i);
            if (cfg->tracks[i].profile == SOUND_PROFILE_GEARED) {
                double sport = audio_output_get_track_sport_factor(audio, i);
                int gear = audio_output_get_track_gear(audio, i);
                if (sport >= 0.01) {
                    written = snprintf(buf + used, buf_sz - used, "%s:G%d(S%.0f%%)/%.0f",
                                       name, gear, sport * 100.0, rpm);
                } else {
                    written = snprintf(buf + used, buf_sz - used, "%s:G%d/%.0f",
                                       name, gear, rpm);
                }
            } else {
                written = snprintf(buf + used, buf_sz - used, "%s:%.0f", name, rpm);
            }
        }
        if (written > 0) used += ((size_t)written < buf_sz - used) ? (size_t)written : (buf_sz - used - 1);
    }
}

int main(int argc, char *argv[]) {
    AppConfig cfg;
    CliParseResult parse_res = cli_parse_args(argc, argv, &cfg, stderr);
    if (parse_res == CLI_EXIT_HELP) {
        cli_print_usage(argv[0], stdout);
        return 0;
    }
    if (parse_res != CLI_OK) {
        cli_print_usage(argv[0], stderr);
        return 1;
    }

    CpuMonitor monitor;
    if (cpu_monitor_init(&monitor, cfg.interval_sec, POLL_INTERVAL_MS) != 0) {
        fprintf(stderr, "Error: failed to initialize CPU monitor\n");
        return 1;
    }

    /* Prime baseline CPU tick counters before starting audio. */
    double inst_cpu = 0.0;
    double avg_cpu = 0.0;
    if (cpu_monitor_sample(&monitor, &inst_cpu, &avg_cpu) != 0) {
        fprintf(stderr, "Error: failed to read host CPU usage\n");
        cpu_monitor_destroy(&monitor);
        return 1;
    }

    ThermalMonitor thermal;
    thermal_monitor_init(&thermal, THERMAL_ALARM_INTERVAL_SEC);
    thermal_monitor_set_window(&thermal, cfg.interval_sec * THERMAL_WINDOW_MULTIPLIER, POLL_INTERVAL_MS);

    /* Fan profile uses ThermalMonitor's averaged CPU temperature (with load/pressure fallback). */
    FanTemp fan_temp;
    fan_temp_init(&fan_temp);

    AudioOutput *audio = audio_output_start_tracks(SAMPLE_RATE_HZ, cfg.tracks, cfg.num_tracks);
    if (!audio) {
        fprintf(stderr, "Error: failed to start macOS audio output\n");
        thermal_monitor_destroy(&thermal);
        cpu_monitor_destroy(&monitor);
        return 1;
    }
    audio_output_set_adaptive_enabled(audio, cfg.adaptive_trans);

    double inst_temp_c = 38.0;
    double avg_temp_c = 38.0;
    int has_temp = thermal_monitor_sample_temp_c(&thermal, &inst_temp_c, &avg_temp_c);
    ThermalLevel init_therm = thermal_monitor_read(&thermal);
    audio_output_set_thermal_state(audio, avg_temp_c, has_temp, thermal_level_floor_temp_c(init_therm));
    audio_output_set_fan_temp(audio, fan_temp_update(&fan_temp, has_temp, avg_temp_c, avg_cpu,
                                                     thermal_level_floor_temp_c(init_therm), 0.0));

    struct sigaction sa = {0};
    sa.sa_handler = handle_signal;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);

    int is_tty = isatty(STDOUT_FILENO);
    int prev_len = 0;
    if (!cfg.quiet) {
        print_header(&cfg);
    }

    while (g_running) {
        usleep(POLL_INTERVAL_MS * 1000);
        if (!g_running) break;

        if (cpu_monitor_sample(&monitor, &inst_cpu, &avg_cpu) == 0) {
            audio_output_set_cpu_state(audio, avg_cpu, inst_cpu);
        }

        ThermalLevel therm = thermal_monitor_read(&thermal);
        has_temp = thermal_monitor_sample_temp_c(&thermal, &inst_temp_c, &avg_temp_c);
        audio_output_set_thermal_state(audio, avg_temp_c, has_temp, thermal_level_floor_temp_c(therm));
        audio_output_set_fan_temp(audio, fan_temp_update(&fan_temp, has_temp, avg_temp_c, avg_cpu,
                                                         thermal_level_floor_temp_c(therm),
                                                         (double)POLL_INTERVAL_MS / 1000.0));
        if (thermal_monitor_tick(&thermal, therm, (double)POLL_INTERVAL_MS / 1000.0)) {
            audio_output_trigger_beep(audio);
        }

        if (!cfg.quiet) {
            char bar[STATUS_BAR_WIDTH + 1];
            char telemetry[256];
            char therm_buf[64];
            char line[512];
            format_bar(avg_cpu, bar, STATUS_BAR_WIDTH);
            format_tracks_telemetry(&cfg, audio, &fan_temp, telemetry, sizeof(telemetry));
            const char *therm_str = thermal_level_name(therm);
            const char *alarm_tag = thermal_level_is_normal(therm) ? "" : " [ALARM]";
            if (has_temp) {
                snprintf(therm_buf, sizeof(therm_buf), "%.1fC(avg %.1fC)/%s",
                         inst_temp_c, avg_temp_c, therm_str);
            } else {
                snprintf(therm_buf, sizeof(therm_buf), "%s", therm_str);
            }

            int len = snprintf(
                line,
                sizeof(line),
                "CPU:%5.1f%% | Avg(%gs):%5.1f%% | [%s] | %s | Therm:%s%s",
                inst_cpu, cfg.interval_sec, avg_cpu, bar, telemetry, therm_buf, alarm_tag
            );
            if (len < 0) len = 0;
            if ((size_t)len >= sizeof(line)) len = (int)sizeof(line) - 1;

            if (is_tty) {
                int cols = get_terminal_cols();
                int prev_rows = (prev_len > 0 && cols > 0) ? ((prev_len - 1) / cols + 1) : 1;
                if (prev_rows > 1) {
                    printf("\x1b[%dA", prev_rows - 1);
                }
                printf("\r\x1b[J%s", line);
                prev_len = len;
            } else {
                printf("%s\n", line);
            }
            fflush(stdout);
        }
    }

    if (!cfg.quiet && is_tty) {
        printf("\n");
    }

    audio_output_stop(audio);
    thermal_monitor_destroy(&thermal);
    cpu_monitor_destroy(&monitor);
    return 0;
}
