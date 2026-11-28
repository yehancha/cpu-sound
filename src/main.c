#include "audio_output.h"
#include "cli.h"
#include "cpu_monitor.h"
#include "thermal_monitor.h"

#include <signal.h>
#include <stdio.h>
#include <unistd.h>

#define SAMPLE_RATE_HZ 44100.0
#define POLL_INTERVAL_MS 100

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

static void print_header(const AppConfig *cfg) {
    printf("CPU Sound (");
    for (size_t i = 0; i < cfg->num_tracks; i++) {
        if (i > 0) printf(" + ");
        printf("%s @ %.0f%%",
               sound_profile_name(cfg->tracks[i].profile),
               cfg->tracks[i].volume * 100.0);
    }
    printf(") | Avg Window: %.1fs | Press Ctrl+C to stop\n", cfg->interval_sec);
    fflush(stdout);
}

static void format_tracks_telemetry(const AppConfig *cfg, AudioOutput *audio, char *buf, size_t buf_sz) {
    size_t used = 0;
    buf[0] = '\0';

    if (cfg->num_tracks == 1) {
        double rpm = audio_output_get_track_rpm(audio, 0);
        if (cfg->tracks[0].profile == SOUND_PROFILE_GEARED) {
            snprintf(buf, buf_sz, "G%d | %5.0f RPM",
                     audio_output_get_track_gear(audio, 0), rpm);
        } else {
            snprintf(buf, buf_sz, "%5.0f RPM", rpm);
        }
        return;
    }

    for (size_t i = 0; i < cfg->num_tracks && used + 1 < buf_sz; i++) {
        double rpm = audio_output_get_track_rpm(audio, i);
        const char *name = sound_profile_name(cfg->tracks[i].profile);
        int written = 0;
        if (i > 0) {
            written = snprintf(buf + used, buf_sz - used, " | ");
            if (written > 0) used += ((size_t)written < buf_sz - used) ? (size_t)written : (buf_sz - used - 1);
        }
        if (cfg->tracks[i].profile == SOUND_PROFILE_GEARED) {
            written = snprintf(buf + used, buf_sz - used, "%s:G%d/%.0f",
                               name, audio_output_get_track_gear(audio, i), rpm);
        } else {
            written = snprintf(buf + used, buf_sz - used, "%s:%.0f", name, rpm);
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

    AudioOutput *audio = audio_output_start_tracks(SAMPLE_RATE_HZ, cfg.tracks, cfg.num_tracks);
    if (!audio) {
        fprintf(stderr, "Error: failed to start macOS audio output\n");
        thermal_monitor_destroy(&thermal);
        cpu_monitor_destroy(&monitor);
        return 1;
    }

    struct sigaction sa = {0};
    sa.sa_handler = handle_signal;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);

    int is_tty = isatty(STDOUT_FILENO);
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
        if (thermal_monitor_tick(&thermal, therm, (double)POLL_INTERVAL_MS / 1000.0)) {
            audio_output_trigger_beep(audio);
        }

        if (!cfg.quiet) {
            char bar[25];
            char telemetry[256];
            format_bar(avg_cpu, bar, 24);
            format_tracks_telemetry(&cfg, audio, telemetry, sizeof(telemetry));
            const char *therm_str = thermal_level_name(therm);
            const char *alarm_tag = thermal_level_is_normal(therm) ? "" : " [ALARM]";
            if (is_tty) {
                printf("\rCPU: %5.1f%% | Avg(%4.1fs): %5.1f%% | [%s] | %s | Therm: %s%s   ",
                       inst_cpu, cfg.interval_sec, avg_cpu, bar, telemetry, therm_str, alarm_tag);
            } else {
                printf("CPU: %5.1f%% | Avg(%4.1fs): %5.1f%% | [%s] | %s | Therm: %s%s\n",
                       inst_cpu, cfg.interval_sec, avg_cpu, bar, telemetry, therm_str, alarm_tag);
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
