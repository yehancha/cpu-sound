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

    AudioOutput *audio = audio_output_start(SAMPLE_RATE_HZ, cfg.volume, cfg.profile);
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
        printf("CPU Sound (%s) | Volume: %.0f%% | Avg Window: %.1fs | Press Ctrl+C to stop\n",
               sound_profile_name(cfg.profile), cfg.volume * 100.0, cfg.interval_sec);
        fflush(stdout);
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
            double rpm = audio_output_get_rpm(audio);
            char bar[25];
            format_bar(avg_cpu, bar, 24);
            char gear_str[16] = "";
            if (cfg.profile == SOUND_PROFILE_GEARED) {
                snprintf(gear_str, sizeof(gear_str), "G%d | ", audio_output_get_gear(audio));
            }
            const char *therm_str = thermal_level_name(therm);
            const char *alarm_tag = thermal_level_is_normal(therm) ? "" : " [ALARM]";
            if (is_tty) {
                printf("\rCPU: %5.1f%% | Avg(%4.1fs): %5.1f%% | [%s] | %s%5.0f RPM | Therm: %s%s   ",
                       inst_cpu, cfg.interval_sec, avg_cpu, bar, gear_str, rpm, therm_str, alarm_tag);
            } else {
                printf("CPU: %5.1f%% | Avg(%4.1fs): %5.1f%% | [%s] | %s%5.0f RPM | Therm: %s%s\n",
                       inst_cpu, cfg.interval_sec, avg_cpu, bar, gear_str, rpm, therm_str, alarm_tag);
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
