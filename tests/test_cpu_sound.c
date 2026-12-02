#include "adaptive_trans.h"
#include "cli.h"
#include "cpu_monitor.h"
#include "engine_synth.h"
#include "fan_temp.h"
#include "thermal_monitor.h"

#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

static void test_cpu_monitor_sliding_window(void) {
    CpuMonitor mon;
    /* 10.0s window at 100ms -> 100 samples */
    assert(cpu_monitor_init(&mon, 10.0, 100) == 0);
    assert(mon.window.capacity == 100);
    assert(cpu_monitor_average(&mon) == 0.0);
    cpu_monitor_destroy(&mon);

    /* 1.0s window at 100ms -> 10 samples */
    assert(cpu_monitor_init(&mon, 1.0, 100) == 0);
    assert(mon.window.capacity == 10);

    for (int i = 0; i < 5; i++) {
        cpu_monitor_push_sample(&mon, 40.0);
    }
    assert(fabs(cpu_monitor_average(&mon) - 40.0) < 1e-9);

    for (int i = 0; i < 5; i++) {
        cpu_monitor_push_sample(&mon, 60.0);
    }
    assert(fabs(cpu_monitor_average(&mon) - 50.0) < 1e-9);

    /* Push 10 samples of 20.0 -> old samples evict completely */
    for (int i = 0; i < 10; i++) {
        cpu_monitor_push_sample(&mon, 20.0);
    }
    assert(fabs(cpu_monitor_average(&mon) - 20.0) < 1e-9);

    /* Clamping out-of-range samples */
    assert(cpu_monitor_init(&mon, 0.2, 100) == 0);
    cpu_monitor_push_sample(&mon, -25.0);
    cpu_monitor_push_sample(&mon, 150.0);
    assert(fabs(cpu_monitor_average(&mon) - 50.0) < 1e-9);
    cpu_monitor_destroy(&mon);

    /* Live Mach host CPU sampling */
    assert(cpu_monitor_init(&mon, 10.0, 100) == 0);
    double inst = -1.0, avg = -1.0;
    assert(cpu_monitor_sample(&mon, &inst, &avg) == 0);
    assert(inst >= 0.0 && inst <= 100.0);
    assert(avg >= 0.0 && avg <= 100.0);
    cpu_monitor_destroy(&mon);
}

static double measure_zero_crossing_rate(const float *buf, size_t n, double sr) {
    size_t crossings = 0;
    for (size_t i = 1; i < n; i++) {
        if ((buf[i - 1] < 0.0f && buf[i] >= 0.0f) ||
            (buf[i - 1] >= 0.0f && buf[i] < 0.0f)) {
            crossings++;
        }
    }
    double duration = (double)n / sr;
    return ((double)crossings * 0.5) / duration;
}

static void verify_profile_synthesis(SoundProfile profile) {
    /* RPM curve must be strictly monotonically increasing (no gear shifts) */
    double prev_rpm = 0.0;
    for (int pct = 0; pct <= 100; pct++) {
        double rpm = engine_synth_load_to_rpm(profile, (double)pct / 100.0);
        assert(rpm > prev_rpm);
        prev_rpm = rpm;
    }

    /* Zero volume produces silence */
    EngineSynth silent;
    engine_synth_init(&silent, 44100.0, 0.0, profile);
    engine_synth_set_cpu(&silent, 75.0);
    float sbuf[2048];
    engine_synth_render_f32(&silent, sbuf, 2048);
    for (size_t i = 0; i < 2048; i++) {
        assert(sbuf[i] == 0.0f);
    }

    /* Pitch increases smoothly from low CPU to high CPU */
    EngineSynth synth_low, synth_high;
    engine_synth_init(&synth_low, 44100.0, 0.8, profile);
    engine_synth_init(&synth_high, 44100.0, 0.8, profile);
    double low_cpu = (profile == SOUND_PROFILE_EV) ? 35.0
                   : (profile == SOUND_PROFILE_FAN) ? 65.0 /* C, above 50C default */
                   : 5.0;
    engine_synth_set_cpu(&synth_low, low_cpu);
    engine_synth_set_cpu(&synth_high, 90.0);

    /* Render 1.5s so smoothed_load converges, then measure last 0.5s */
    const size_t total = 44100 + 22050;
    float *buf_low = malloc(total * sizeof(float));
    float *buf_high = malloc(total * sizeof(float));
    assert(buf_low && buf_high);

    /* Render in chunked buffers to also verify chunk-boundary continuity */
    for (size_t off = 0; off < total; off += 1024) {
        size_t n = (total - off > 1024) ? 1024 : (total - off);
        engine_synth_render_f32(&synth_low, buf_low + off, n);
        engine_synth_render_f32(&synth_high, buf_high + off, n);
    }

    double rms_low = 0.0, rms_high = 0.0;
    for (size_t i = 44100; i < total; i++) {
        assert(isfinite(buf_low[i]) && fabs(buf_low[i]) <= 1.0f);
        assert(isfinite(buf_high[i]) && fabs(buf_high[i]) <= 1.0f);
        rms_low += (double)buf_low[i] * (double)buf_low[i];
        rms_high += (double)buf_high[i] * (double)buf_high[i];
        /* Check no discontinuous jump across sample/chunk boundaries */
        assert(fabs(buf_low[i] - buf_low[i - 1]) < 0.25f);
        assert(fabs(buf_high[i] - buf_high[i - 1]) < 0.35f);
    }
    rms_low = sqrt(rms_low / 22050.0);
    rms_high = sqrt(rms_high / 22050.0);
    assert(rms_low > 0.01 && rms_high > 0.01);

    double zcr_low = measure_zero_crossing_rate(buf_low + 44100, 22050, 44100.0);
    double zcr_high = measure_zero_crossing_rate(buf_high + 44100, 22050, 44100.0);
    assert(zcr_high > zcr_low);

    free(buf_low);
    free(buf_high);
}

static void test_geared_automatic_transmission(void) {
    float buf[2048];

    /* 1. Slow CPU ramp (5% -> 80% over 12s): relaxed early shifts */
    EngineSynth slow;
    engine_synth_init(&slow, 44100.0, 0.8, SOUND_PROFILE_GEARED);
    assert(slow.current_gear == 1);

    int prev_gear = slow.current_gear;
    double prev_rpm = slow.current_rpm;
    int max_gear_slow = 1;
    double max_upshift_rpm_slow = 0.0;
    int upshifts_slow = 0;

    const int slow_steps = 120; /* 12s in 100ms steps */
    for (int s = 0; s < slow_steps; s++) {
        double pct = 5.0 + (75.0 * (double)s / (double)(slow_steps - 1));
        engine_synth_set_cpu_state(&slow, pct, pct);
        /* Render ~100ms in chunks */
        for (int c = 0; c < 2; c++) {
            engine_synth_render_f32(&slow, buf, 2048);
            if (slow.current_gear > prev_gear) {
                upshifts_slow++;
                if (prev_rpm > max_upshift_rpm_slow) max_upshift_rpm_slow = prev_rpm;
            }
            if (slow.current_gear > max_gear_slow) max_gear_slow = slow.current_gear;
            prev_gear = slow.current_gear;
            prev_rpm = slow.current_rpm;
        }
    }
    assert(upshifts_slow >= 4);
    assert(max_gear_slow == 5);
    assert(max_upshift_rpm_slow < 3600.0);

    /* 2. Sudden CPU spike (5% -> 90%): high-RPM gear shifts */
    EngineSynth spike;
    engine_synth_init(&spike, 44100.0, 0.8, SOUND_PROFILE_GEARED);
    engine_synth_set_cpu_state(&spike, 5.0, 5.0);
    for (int c = 0; c < 10; c++) {
        engine_synth_render_f32(&spike, buf, 2048);
    }

    engine_synth_set_cpu_state(&spike, 90.0, 95.0);
    prev_gear = spike.current_gear;
    prev_rpm = spike.current_rpm;
    int max_gear_spike = 1;
    double max_upshift_rpm_spike = 0.0;
    int upshifts_spike = 0;

    for (int c = 0; c < 135; c++) { /* ~6.3s */
        engine_synth_render_f32(&spike, buf, 2048);
        if (spike.current_gear > prev_gear) {
            upshifts_spike++;
            if (prev_rpm > max_upshift_rpm_spike) max_upshift_rpm_spike = prev_rpm;
        }
        if (spike.current_gear > max_gear_spike) max_gear_spike = spike.current_gear;
        prev_gear = spike.current_gear;
        prev_rpm = spike.current_rpm;
    }
    assert(upshifts_spike >= 4);
    assert(max_gear_spike == 5);
    assert(max_upshift_rpm_spike > 4500.0);
    assert(max_upshift_rpm_spike > max_upshift_rpm_slow + 1200.0);

    /* 3. Cruise stability & kickdown:
     * Minor jitter (+/-7%) while cruising in Gear 5 must NOT trigger downshifts,
     * while a true sudden spike (inst = 95%) DOES trigger a kickdown. */
    EngineSynth kick;
    engine_synth_init(&kick, 44100.0, 0.8, SOUND_PROFILE_GEARED);
    for (int s = 0; s < 80; s++) {
        double pct = 5.0 + (39.0 * (double)s / 79.0);
        engine_synth_set_cpu_state(&kick, pct, pct);
        engine_synth_render_f32(&kick, buf, 2048);
        engine_synth_render_f32(&kick, buf, 2048);
    }
    for (int c = 0; c < 60; c++) {
        engine_synth_render_f32(&kick, buf, 2048);
    }
    assert(kick.current_gear == 5);

    for (int j = 0; j < 20; j++) {
        double jitter = (j % 2 == 0) ? 49.0 : 40.0;
        engine_synth_set_cpu_state(&kick, 44.0, jitter);
        engine_synth_render_f32(&kick, buf, 2048);
        engine_synth_render_f32(&kick, buf, 2048);
        assert(kick.current_gear == 5);
    }

    engine_synth_set_cpu_state(&kick, 48.0, 95.0);
    int downshifted = 0;
    for (int c = 0; c < 30; c++) {
        engine_synth_render_f32(&kick, buf, 2048);
        if (kick.current_gear < 5) {
            downshifted = 1;
            break;
        }
    }
    assert(downshifted == 1);

    /* 4. Settling after a spike must space out upper-gear upshifts (no rapid chaining). */
    EngineSynth settle;
    engine_synth_init(&settle, 44100.0, 0.8, SOUND_PROFILE_GEARED);
    engine_synth_set_cpu_state(&settle, 90.0, 95.0);
    for (int c = 0; c < 40; c++) { /* ~1.85s spike acceleration */
        engine_synth_render_f32(&settle, buf, 2048);
    }
    /* Now CPU settles down to 45% */
    engine_synth_set_cpu_state(&settle, 45.0, 45.0);
    int settle_upshifts = 0;
    int last_g = settle.current_gear;
    for (int c = 0; c < 25; c++) { /* ~1.16s window */
        engine_synth_render_f32(&settle, buf, 2048);
        if (settle.current_gear > last_g) {
            settle_upshifts++;
        }
        last_g = settle.current_gear;
    }
    assert(settle_upshifts <= 1);
}

static void test_engine_synth_profiles(void) {
    SoundProfile prof;
    assert(sound_profile_from_str("cvt", &prof) == 0 && prof == SOUND_PROFILE_CVT);
    assert(sound_profile_from_str("EV", &prof) == 0 && prof == SOUND_PROFILE_EV);
    assert(sound_profile_from_str("Geared", &prof) == 0 && prof == SOUND_PROFILE_GEARED);
    assert(sound_profile_from_str("unknown", &prof) != 0);

    verify_profile_synthesis(SOUND_PROFILE_CVT);
    verify_profile_synthesis(SOUND_PROFILE_EV);
    verify_profile_synthesis(SOUND_PROFILE_GEARED);
    test_geared_automatic_transmission();
}

static void test_cli_parsing(void) {
    AppConfig cfg;

    /* Default values when no arguments passed */
    char *args_default[] = {"cpu-sound"};
    assert(cli_parse_args(1, args_default, &cfg, NULL) == CLI_OK);
    assert(cfg.num_tracks == 1);
    assert(fabs(cfg.tracks[0].volume - 0.05) < 1e-9);
    assert(cfg.tracks[0].profile == SOUND_PROFILE_EV);
    assert(fabs(cfg.tracks[0].cpu_threshold - 20.0) < 1e-9);
    assert(cfg.tracks[0].has_cpu_threshold == 1);
    assert(fabs(cfg.volume - 0.05) < 1e-9);
    assert(fabs(cfg.cpu_threshold - 20.0) < 1e-9);
    assert(fabs(cfg.interval_sec - 10.0) < 1e-9);
    assert(cfg.profile == SOUND_PROFILE_EV);
    assert(cfg.adaptive_trans == 1);
    assert(cfg.quiet == 0);

    /* Non-EV profiles default threshold to 0%, car defaults geared to 0% and ev to 20% */
    char *args_cvt_def[] = {"cpu-sound", "-p", "cvt"};
    assert(cli_parse_args(3, args_cvt_def, &cfg, NULL) == CLI_OK);
    assert(cfg.profile == SOUND_PROFILE_CVT);
    assert(fabs(cfg.cpu_threshold - 0.0) < 1e-9);

    /* Explicit -t / --threshold per-track, global, and with car */
    char *args_thresh_def[] = {"cpu-sound", "-t", "12.5%"};
    assert(cli_parse_args(3, args_thresh_def, &cfg, NULL) == CLI_OK);
    assert(cfg.profile == SOUND_PROFILE_EV);
    assert(fabs(cfg.cpu_threshold - 12.5) < 1e-9);

    char *args_thresh_paired[] = {"cpu-sound", "-p", "ev", "-v", "0.1", "-t", "30", "-p", "geared", "--threshold", "15%"};
    assert(cli_parse_args(11, args_thresh_paired, &cfg, NULL) == CLI_OK);
    assert(cfg.num_tracks == 2);
    assert(fabs(cfg.tracks[0].volume - 0.1) < 1e-9);
    assert(fabs(cfg.tracks[0].cpu_threshold - 30.0) < 1e-9);
    assert(fabs(cfg.tracks[1].cpu_threshold - 15.0) < 1e-9);

    char *args_thresh_global[] = {"cpu-sound", "-t", "18", "-p", "ev", "-p", "geared"};
    assert(cli_parse_args(7, args_thresh_global, &cfg, NULL) == CLI_OK);
    assert(cfg.num_tracks == 2);
    assert(fabs(cfg.tracks[0].cpu_threshold - 18.0) < 1e-9);
    assert(fabs(cfg.tracks[1].cpu_threshold - 18.0) < 1e-9);

    char *args_thresh_car[] = {"cpu-sound", "-p", "car", "-t", "25"};
    assert(cli_parse_args(5, args_thresh_car, &cfg, NULL) == CLI_OK);
    assert(cfg.num_tracks == 2);
    assert(fabs(cfg.tracks[0].cpu_threshold - 25.0) < 1e-9);
    assert(fabs(cfg.tracks[1].cpu_threshold - 25.0) < 1e-9);

    /* Explicit --no-adaptive and --adaptive flags */
    char *args_no_adapt[] = {"cpu-sound", "-p", "geared", "--no-adaptive"};
    assert(cli_parse_args(4, args_no_adapt, &cfg, NULL) == CLI_OK);
    assert(cfg.adaptive_trans == 0);

    char *args_adapt[] = {"cpu-sound", "-p", "geared", "--no-adaptive", "--adaptive"};
    assert(cli_parse_args(5, args_adapt, &cfg, NULL) == CLI_OK);
    assert(cfg.adaptive_trans == 1);

    /* Multiple profiles via paired -p / -v flags */
    char *args_paired[] = {"cpu-sound", "-p", "ev", "-v", "0.15", "-p", "geared", "-v", "0.35"};
    assert(cli_parse_args(9, args_paired, &cfg, NULL) == CLI_OK);
    assert(cfg.num_tracks == 2);
    assert(cfg.tracks[0].profile == SOUND_PROFILE_EV && fabs(cfg.tracks[0].volume - 0.15) < 1e-9);
    assert(cfg.tracks[1].profile == SOUND_PROFILE_GEARED && fabs(cfg.tracks[1].volume - 0.35) < 1e-9);

    /* Multiple profiles via inline :vol and comma-separated =pct */
    char *args_inline[] = {"cpu-sound", "-p", "ev:0.1,geared=25%,cvt:0.05", "-i", "12"};
    assert(cli_parse_args(5, args_inline, &cfg, NULL) == CLI_OK);
    assert(cfg.num_tracks == 3);
    assert(cfg.tracks[0].profile == SOUND_PROFILE_EV && fabs(cfg.tracks[0].volume - 0.1) < 1e-9);
    assert(cfg.tracks[1].profile == SOUND_PROFILE_GEARED && fabs(cfg.tracks[1].volume - 0.25) < 1e-9);
    assert(cfg.tracks[2].profile == SOUND_PROFILE_CVT && fabs(cfg.tracks[2].volume - 0.05) < 1e-9);
    assert(fabs(cfg.interval_sec - 12.0) < 1e-9);

    /* Global -v before -p applies to profiles without explicit volume */
    char *args_global_v[] = {"cpu-sound", "-v", "0.4", "-p", "ev", "-p", "cvt:0.2"};
    assert(cli_parse_args(7, args_global_v, &cfg, NULL) == CLI_OK);
    assert(cfg.num_tracks == 2);
    assert(cfg.tracks[0].profile == SOUND_PROFILE_EV && fabs(cfg.tracks[0].volume - 0.4) < 1e-9);
    assert(cfg.tracks[1].profile == SOUND_PROFILE_CVT && fabs(cfg.tracks[1].volume - 0.2) < 1e-9);

    /* Combined geared+ev alias: default volume, trailing -v, leading -v, and inline :vol */
    char *args_gf_default[] = {"cpu-sound", "-p", "geared+ev"};
    assert(cli_parse_args(3, args_gf_default, &cfg, NULL) == CLI_OK);
    assert(cfg.num_tracks == 2);
    assert(cfg.tracks[0].profile == SOUND_PROFILE_GEARED && fabs(cfg.tracks[0].volume - 0.05) < 1e-9);
    assert(fabs(cfg.tracks[0].cpu_threshold - 0.0) < 1e-9);
    assert(cfg.tracks[1].profile == SOUND_PROFILE_EV && fabs(cfg.tracks[1].volume - 0.0125) < 1e-9);
    assert(fabs(cfg.tracks[1].cpu_threshold - 20.0) < 1e-9);

    char *args_gf_trail_v[] = {"cpu-sound", "-p", "geared+ev", "-v", "0.2"};
    assert(cli_parse_args(5, args_gf_trail_v, &cfg, NULL) == CLI_OK);
    assert(cfg.num_tracks == 2);
    assert(cfg.tracks[0].profile == SOUND_PROFILE_GEARED && fabs(cfg.tracks[0].volume - 0.2) < 1e-9);
    assert(cfg.tracks[1].profile == SOUND_PROFILE_EV && fabs(cfg.tracks[1].volume - 0.05) < 1e-9);

    char *args_gf_lead_v[] = {"cpu-sound", "-v", "0.3", "-p", "Geared-EV"};
    assert(cli_parse_args(5, args_gf_lead_v, &cfg, NULL) == CLI_OK);
    assert(cfg.num_tracks == 2);
    assert(cfg.tracks[0].profile == SOUND_PROFILE_GEARED && fabs(cfg.tracks[0].volume - 0.3) < 1e-9);
    assert(cfg.tracks[1].profile == SOUND_PROFILE_EV && fabs(cfg.tracks[1].volume - 0.075) < 1e-9);

    char *args_gf_inline[] = {"cpu-sound", "-p", "geared+ev:40%"};
    assert(cli_parse_args(3, args_gf_inline, &cfg, NULL) == CLI_OK);
    assert(cfg.num_tracks == 2);
    assert(cfg.tracks[0].profile == SOUND_PROFILE_GEARED && fabs(cfg.tracks[0].volume - 0.4) < 1e-9);
    assert(cfg.tracks[1].profile == SOUND_PROFILE_EV && fabs(cfg.tracks[1].volume - 0.1) < 1e-9);

    char *args_car[] = {"cpu-sound", "-p", "car", "-v", "0.24"};
    assert(cli_parse_args(5, args_car, &cfg, NULL) == CLI_OK);
    assert(cfg.num_tracks == 2);
    assert(cfg.tracks[0].profile == SOUND_PROFILE_GEARED && fabs(cfg.tracks[0].volume - 0.24) < 1e-9);
    assert(cfg.tracks[1].profile == SOUND_PROFILE_EV && fabs(cfg.tracks[1].volume - 0.06) < 1e-9);

    /* Invalid inline / trailing comma / too many tracks */
    char *args_bad_inline[] = {"cpu-sound", "-p", "ev:1.5"};
    assert(cli_parse_args(3, args_bad_inline, &cfg, NULL) == CLI_ERROR);

    char *args_bad_comma[] = {"cpu-sound", "-p", "ev,"};
    assert(cli_parse_args(3, args_bad_comma, &cfg, NULL) == CLI_ERROR);

    char *args_too_many[] = {"cpu-sound", "-p", "ev,cvt,geared,ev,cvt,geared,ev,cvt,geared"};
    assert(cli_parse_args(3, args_too_many, &cfg, NULL) == CLI_ERROR);

    /* Explicit float volume, interval, and geared profile */
    char *args_custom[] = {"cpu-sound", "--profile", "geared", "--volume", "0.85", "--interval", "5.5", "--quiet"};
    assert(cli_parse_args(8, args_custom, &cfg, NULL) == CLI_OK);
    assert(cfg.profile == SOUND_PROFILE_GEARED);
    assert(fabs(cfg.volume - 0.85) < 1e-9);
    assert(fabs(cfg.interval_sec - 5.5) < 1e-9);
    assert(cfg.quiet == 1);

    /* Percentage volume & short flags */
    char *args_pct[] = {"cpu-sound", "-p", "EV", "-v", "75%", "-i", "15"};
    assert(cli_parse_args(7, args_pct, &cfg, NULL) == CLI_OK);
    assert(cfg.profile == SOUND_PROFILE_EV);
    assert(fabs(cfg.volume - 0.75) < 1e-9);
    assert(fabs(cfg.interval_sec - 15.0) < 1e-9);

    /* Help flag */
    char *args_help[] = {"cpu-sound", "--help"};
    assert(cli_parse_args(2, args_help, &cfg, NULL) == CLI_EXIT_HELP);
    assert(cfg.show_help == 1);

    /* Invalid profile / volume / interval / unknown flags */
    char *args_bad_prof[] = {"cpu-sound", "-p", "diesel"};
    assert(cli_parse_args(3, args_bad_prof, &cfg, NULL) == CLI_ERROR);

    char *args_bad_vol1[] = {"cpu-sound", "-v", "-0.1"};
    assert(cli_parse_args(3, args_bad_vol1, &cfg, NULL) == CLI_ERROR);

    char *args_bad_vol2[] = {"cpu-sound", "-v", "120%"};
    assert(cli_parse_args(3, args_bad_vol2, &cfg, NULL) == CLI_ERROR);

    char *args_bad_int[] = {"cpu-sound", "-i", "0"};
    assert(cli_parse_args(3, args_bad_int, &cfg, NULL) == CLI_ERROR);

    char *args_bad_thresh1[] = {"cpu-sound", "-t", "-1"};
    assert(cli_parse_args(3, args_bad_thresh1, &cfg, NULL) == CLI_ERROR);

    char *args_bad_thresh2[] = {"cpu-sound", "-t", "105%"};
    assert(cli_parse_args(3, args_bad_thresh2, &cfg, NULL) == CLI_ERROR);

    char *args_bad_thresh3[] = {"cpu-sound", "-t", "20%%"};
    assert(cli_parse_args(3, args_bad_thresh3, &cfg, NULL) == CLI_ERROR);

    char *args_pos[] = {"cpu-sound", "extra"};
    assert(cli_parse_args(2, args_pos, &cfg, NULL) == CLI_ERROR);
}

static void test_thermal_monitor_and_beep(void) {
    ThermalMonitor tm;
    assert(thermal_monitor_init(&tm, 10.0) == 0);

    ThermalLevel live = thermal_monitor_read(&tm);
    assert(live >= THERMAL_NOMINAL && live <= THERMAL_ELEVATED);
    assert(thermal_level_is_normal(THERMAL_NOMINAL) == 1);
    assert(thermal_level_is_normal(THERMAL_MODERATE) == 0);

    /* Normal thermal pressure never triggers beep alarm */
    for (int i = 0; i < 150; i++) {
        assert(thermal_monitor_tick(&tm, THERMAL_NOMINAL, 0.1) == 0);
    }

    /* Non-normal triggers immediately once, then waits full 10s */
    assert(thermal_monitor_tick(&tm, THERMAL_MODERATE, 0.1) == 1);
    for (int i = 0; i < 99; i++) {
        assert(thermal_monitor_tick(&tm, THERMAL_HEAVY, 0.1) == 0);
    }
    /* At t = 10.0s, triggers again */
    assert(thermal_monitor_tick(&tm, THERMAL_HEAVY, 0.1) == 1);

    /* Brief dip back to Nominal inside the 10s window does not bypass cooldown */
    for (int i = 0; i < 50; i++) {
        assert(thermal_monitor_tick(&tm, THERMAL_NOMINAL, 0.1) == 0);
    }
    assert(thermal_monitor_tick(&tm, THERMAL_MODERATE, 0.1) == 0);
    for (int i = 0; i < 48; i++) {
        assert(thermal_monitor_tick(&tm, THERMAL_MODERATE, 0.1) == 0);
    }
    assert(thermal_monitor_tick(&tm, THERMAL_MODERATE, 0.1) == 1);

    /* Verify pressure floor mapping & optional hardware temp reading */
    assert(thermal_level_floor_temp_c(THERMAL_NOMINAL) == 0.0);
    assert(thermal_level_floor_temp_c(THERMAL_MODERATE) >= 65.0);
    assert(thermal_level_floor_temp_c(THERMAL_HEAVY) >= 80.0);
    assert(thermal_level_floor_temp_c(THERMAL_TRAPPING) >= 90.0);

    double hw_temp = 0.0;
    if (thermal_monitor_read_temp_c(&tm, &hw_temp)) {
        assert(hw_temp >= 10.0 && hw_temp <= 130.0);
    }

    /* Thermal sliding window matches CPU average window behavior */
    assert(thermal_monitor_set_window(&tm, 10.0, 100) == 0);
    assert(tm.temp_window.capacity == 100);
    for (int i = 0; i < 90; i++) { /* 9.0s at 45C */
        thermal_monitor_push_temp_c(&tm, 45.0);
    }
    for (int i = 0; i < 10; i++) { /* 1.0s spike to 75C */
        thermal_monitor_push_temp_c(&tm, 75.0);
    }
    /* Average over 10s window stays below 50C (48.0C) during brief 1s spike */
    assert(fabs(thermal_monitor_avg_temp_c(&tm) - 48.0) < 1e-9);

    /* Sustained 80C eventually raises window average well above 50C */
    for (int i = 0; i < 100; i++) {
        thermal_monitor_push_temp_c(&tm, 80.0);
    }
    assert(fabs(thermal_monitor_avg_temp_c(&tm) - 80.0) < 1e-9);

    double inst_t = 0.0, avg_t = 0.0;
    if (thermal_monitor_sample_temp_c(&tm, &inst_t, &avg_t)) {
        assert(inst_t >= 10.0 && inst_t <= 130.0);
        assert(avg_t >= 10.0 && avg_t <= 130.0);
    }

    thermal_monitor_destroy(&tm);

    /* Beep overlay respects silence at volume 0.0 and injects 200ms tone at volume > 0 */
    EngineSynth muted;
    engine_synth_init(&muted, 44100.0, 0.0, SOUND_PROFILE_EV);
    engine_synth_trigger_beep(&muted);
    float mbuf[4410];
    engine_synth_render_f32(&muted, mbuf, 4410);
    for (size_t i = 0; i < 4410; i++) {
        assert(mbuf[i] == 0.0f);
    }

    EngineSynth active;
    engine_synth_init(&active, 44100.0, 0.1, SOUND_PROFILE_EV);
    float base[8820];
    engine_synth_render_f32(&active, base, 8820);
    double rms_base = 0.0;
    for (size_t i = 0; i < 8820; i++) {
        rms_base += (double)base[i] * (double)base[i];
    }
    rms_base = sqrt(rms_base / 8820.0);

    engine_synth_trigger_beep(&active);
    float beep[8820];
    engine_synth_render_f32(&active, beep, 8820);
    double rms_beep = 0.0;
    for (size_t i = 0; i < 8820; i++) {
        assert(isfinite(beep[i]) && fabs(beep[i]) <= 1.0f);
        rms_beep += (double)beep[i] * (double)beep[i];
    }
    rms_beep = sqrt(rms_beep / 8820.0);
    assert(rms_beep > rms_base * 2.0);

    /* After 200ms beep finishes, next chunk returns to normal ev level */
    float after[8820];
    engine_synth_render_f32(&active, after, 8820);
    double rms_after = 0.0;
    for (size_t i = 0; i < 8820; i++) {
        rms_after += (double)after[i] * (double)after[i];
    }
    rms_after = sqrt(rms_after / 8820.0);
    assert(rms_after < rms_beep * 0.5);
}

static void test_multi_profile_mixer(void) {
    SoundTrackConfig tracks[2] = {
        { .profile = SOUND_PROFILE_EV, .volume = 0.1 },
        { .profile = SOUND_PROFILE_GEARED, .volume = 0.25 }
    };
    EngineMixer mixer;
    assert(engine_mixer_init(&mixer, 44100.0, tracks, 2) == 0);
    assert(mixer.num_tracks == 2);
    assert(fabs(mixer.max_volume - 0.25) < 1e-9);

    engine_mixer_set_cpu_state(&mixer, 45.0, 45.0);
    float mix_buf[8820];
    engine_mixer_render_f32(&mixer, mix_buf, 8820);

    double rms_mix = 0.0;
    for (size_t i = 0; i < 8820; i++) {
        assert(isfinite(mix_buf[i]) && fabs(mix_buf[i]) <= 1.0f);
        rms_mix += (double)mix_buf[i] * (double)mix_buf[i];
    }
    rms_mix = sqrt(rms_mix / 8820.0);
    assert(rms_mix > 0.01);

    /* Adding a second audible profile increases energy compared to first profile alone */
    EngineMixer solo;
    assert(engine_mixer_init(&solo, 44100.0, tracks, 1) == 0);
    engine_mixer_set_cpu_state(&solo, 45.0, 45.0);
    float solo_buf[8820];
    engine_mixer_render_f32(&solo, solo_buf, 8820);
    double rms_solo = 0.0;
    for (size_t i = 0; i < 8820; i++) {
        rms_solo += (double)solo_buf[i] * (double)solo_buf[i];
    }
    rms_solo = sqrt(rms_solo / 8820.0);
    assert(rms_mix > rms_solo);

    /* Single shared beep triggers cleanly over the multi-track mix */
    engine_mixer_trigger_beep(&mixer);
    float beep_mix[8820];
    engine_mixer_render_f32(&mixer, beep_mix, 8820);
    double rms_beep_mix = 0.0;
    for (size_t i = 0; i < 8820; i++) {
        assert(isfinite(beep_mix[i]) && fabs(beep_mix[i]) <= 1.0f);
        rms_beep_mix += (double)beep_mix[i] * (double)beep_mix[i];
    }
    rms_beep_mix = sqrt(rms_beep_mix / 8820.0);
    assert(rms_beep_mix > rms_mix * 1.5);

    /* All tracks muted (0.0) stays silent even with beep */
    SoundTrackConfig muted_tracks[2] = {
        { .profile = SOUND_PROFILE_EV, .volume = 0.0 },
        { .profile = SOUND_PROFILE_CVT, .volume = 0.0 }
    };
    EngineMixer muted_mixer;
    assert(engine_mixer_init(&muted_mixer, 44100.0, muted_tracks, 2) == 0);
    engine_mixer_set_cpu_state(&muted_mixer, 60.0, 60.0);
    engine_mixer_trigger_beep(&muted_mixer);
    float zbuf[4410];
    engine_mixer_render_f32(&muted_mixer, zbuf, 4410);
    for (size_t i = 0; i < 4410; i++) {
        assert(zbuf[i] == 0.0f);
    }
}

static void custom_full_sport_hook(void *ctx, const AdaptiveTransInput *in, AdaptiveTransOutput *out) {
    (void)in;
    int *calls = (int *)ctx;
    if (calls) (*calls)++;
    adaptive_trans_static_output(out);
    out->sport_factor = 1.0;
    out->effective_temp_c = 100.0;
    out->source = ADAPTIVE_SRC_SENSOR;
    out->sustained_load_weight = 0.70;
    out->upshift_rpm_boost = 2300.0;
    out->downshift_rpm_boost = 1350.0;
    out->upshift_max_rpm = 6600.0;
    out->upshift_throttle_exp = 1.0;
    out->throttle_release_tau = 4.0;
}

static void test_adaptive_transmission_module(void) {
    AdaptiveTrans at;
    adaptive_trans_init(&at, NULL);

    AdaptiveTransInput in = {0};
    AdaptiveTransOutput out;
    in.dt_sec = 0.05;
    in.avg_load = 0.50;
    in.inst_load = 0.50;
    in.temp_c = 45.0;
    in.has_temp = 1;

    /* Below 50C: strictly Eco behavior (sport_factor == 0.0) */
    for (int i = 0; i < 100; i++) {
        adaptive_trans_evaluate(&at, &in, &out);
    }
    assert(out.sport_factor == 0.0);
    assert(out.source == ADAPTIVE_SRC_OFF);
    assert(fabs(out.sustained_load_weight - 0.06) < 1e-9);
    assert(out.upshift_rpm_boost == 0.0);

    /* 65C (midpoint of 50C->80C): settles near 50% adaptive demand */
    in.temp_c = 65.0;
    for (int i = 0; i < 300; i++) {
        adaptive_trans_evaluate(&at, &in, &out);
    }
    assert(out.source == ADAPTIVE_SRC_SENSOR);
    assert(fabs(out.sport_factor - 0.50) < 0.03);
    assert(out.upshift_rpm_boost > 700.0);
    assert(out.downshift_rpm_boost > 550.0);

    /* 80C and above (110C): clamps cleanly to 1.0 */
    in.temp_c = 80.0;
    for (int i = 0; i < 300; i++) {
        adaptive_trans_evaluate(&at, &in, &out);
    }
    assert(fabs(out.sport_factor - 1.0) < 1e-4);
    in.temp_c = 110.0;
    for (int i = 0; i < 300; i++) {
        adaptive_trans_evaluate(&at, &in, &out);
    }
    assert(fabs(out.sport_factor - 1.0) < 1e-4);
    assert(out.upshift_max_rpm <= 6650.0);

    /* Cooling back below 50C relaxes cleanly to Eco */
    in.temp_c = 44.0;
    for (int i = 0; i < 900; i++) { /* 45s cool-down */
        adaptive_trans_evaluate(&at, &in, &out);
    }
    assert(out.sport_factor == 0.0);
    assert(out.source == ADAPTIVE_SRC_OFF);

    /* Fallback without hardware temp: sustained 90% load heats virtual RC model > 50C */
    AdaptiveTrans fb;
    adaptive_trans_init(&fb, NULL);
    AdaptiveTransInput fb_in = {0};
    fb_in.dt_sec = 0.1;
    fb_in.avg_load = 0.90;
    fb_in.inst_load = 0.90;
    fb_in.has_temp = 0;
    for (int i = 0; i < 500; i++) { /* 50s sustained load */
        adaptive_trans_evaluate(&fb, &fb_in, &out);
    }
    assert(out.source == ADAPTIVE_SRC_FALLBACK);
    assert(out.effective_temp_c > 75.0);
    assert(out.sport_factor > 0.50);

    /* Fallback OS thermal pressure floor activates immediately when pressure is Moderate/Heavy */
    AdaptiveTrans pr;
    adaptive_trans_init(&pr, NULL);
    AdaptiveTransInput pr_in = {0};
    pr_in.dt_sec = 0.1;
    pr_in.avg_load = 0.35;
    pr_in.inst_load = 0.35;
    pr_in.has_temp = 0;
    pr_in.pressure_floor_c = 85.0;
    for (int i = 0; i < 120; i++) {
        adaptive_trans_evaluate(&pr, &pr_in, &out);
    }
    assert(out.source == ADAPTIVE_SRC_FALLBACK);
    assert(out.sport_factor > 0.60);

    /* Disabling zeroes out modulation */
    adaptive_trans_set_enabled(&pr, 0);
    adaptive_trans_evaluate(&pr, &pr_in, &out);
    assert(out.sport_factor == 0.0);
    assert(out.source == ADAPTIVE_SRC_OFF);
}

static void test_geared_adaptive_transmission(void) {
    float buf[2048];

    /* 1. Steady 50% CPU below 50C (45C): efficient Eco mode reaches G5 at ~3500 RPM */
    EngineSynth eco;
    engine_synth_init(&eco, 44100.0, 0.8, SOUND_PROFILE_GEARED);
    engine_synth_set_cpu_state(&eco, 50.0, 50.0);
    engine_synth_set_thermal_state(&eco, 45.0, 1, 0.0);
    for (int c = 0; c < 180; c++) { /* ~8.3s */
        engine_synth_render_f32(&eco, buf, 2048);
    }
    assert(eco.sport_factor == 0.0);
    assert(eco.current_gear == 5);
    assert(eco.current_rpm < 3650.0);

    /* 2. Steady 50% CPU at 70C: adaptive Sport mode holds lower gear (G4) at higher RPM */
    EngineSynth warm;
    engine_synth_init(&warm, 44100.0, 0.8, SOUND_PROFILE_GEARED);
    engine_synth_set_cpu_state(&warm, 50.0, 50.0);
    engine_synth_set_thermal_state(&warm, 70.0, 1, 0.0);
    for (int c = 0; c < 180; c++) {
        engine_synth_render_f32(&warm, buf, 2048);
    }
    assert(warm.sport_factor > 0.60 && warm.sport_factor < 0.72);
    assert(warm.current_gear <= 4);
    assert(warm.current_rpm > eco.current_rpm + 500.0);

    /* 3. Steady 50% CPU at 80C: full Sport mode holds lower gear (<= G4) with no hunting */
    EngineSynth hot50;
    engine_synth_init(&hot50, 44100.0, 0.8, SOUND_PROFILE_GEARED);
    engine_synth_set_cpu_state(&hot50, 50.0, 50.0);
    engine_synth_set_thermal_state(&hot50, 80.0, 1, 0.0);
    for (int c = 0; c < 180; c++) {
        engine_synth_render_f32(&hot50, buf, 2048);
    }
    assert(hot50.sport_factor > 0.99);
    assert(hot50.current_gear <= 4);
    assert(hot50.current_rpm > 4200.0);

    /* Verify steady state does not hunt gears once settled at 80C / 50% */
    int shifts = 0;
    int prev_gear = hot50.current_gear;
    for (int c = 0; c < 60; c++) {
        engine_synth_render_f32(&hot50, buf, 2048);
        if (hot50.current_gear != prev_gear) {
            shifts++;
            prev_gear = hot50.current_gear;
        }
    }
    assert(shifts == 0);

    /* 4. 80C+ and 100% CPU: G5 is reachable and hits 7000 RPM top speed */
    EngineSynth hot100;
    engine_synth_init(&hot100, 44100.0, 0.8, SOUND_PROFILE_GEARED);
    engine_synth_set_cpu_state(&hot100, 100.0, 100.0);
    engine_synth_set_thermal_state(&hot100, 80.0, 1, 0.0);
    for (int c = 0; c < 220; c++) { /* ~10.2s */
        engine_synth_render_f32(&hot100, buf, 2048);
    }
    assert(hot100.sport_factor > 0.99);
    assert(hot100.current_gear == 5);
    assert(hot100.current_rpm > 6900.0 && hot100.current_rpm <= 7000.1);

    /* 5. Unplugging the adaptive module reverts 100C / 50% CPU to Eco G5 cruising */
    EngineSynth unplugged;
    engine_synth_init(&unplugged, 44100.0, 0.8, SOUND_PROFILE_GEARED);
    engine_synth_unplug_adaptive(&unplugged);
    engine_synth_set_cpu_state(&unplugged, 50.0, 50.0);
    engine_synth_set_thermal_state(&unplugged, 100.0, 1, 0.0);
    for (int c = 0; c < 180; c++) {
        engine_synth_render_f32(&unplugged, buf, 2048);
    }
    assert(unplugged.sport_factor == 0.0);
    assert(unplugged.current_gear == 5);
    assert(unplugged.current_rpm < 3650.0);

    /* 6. Plugging a custom AdaptiveTransHookFn works seamlessly */
    EngineSynth custom;
    int hook_calls = 0;
    engine_synth_init(&custom, 44100.0, 0.8, SOUND_PROFILE_GEARED);
    engine_synth_plug_adaptive(&custom, custom_full_sport_hook, &hook_calls);
    engine_synth_set_cpu_state(&custom, 50.0, 50.0);
    engine_synth_set_thermal_state(&custom, 30.0, 1, 0.0);
    for (int c = 0; c < 180; c++) {
        engine_synth_render_f32(&custom, buf, 2048);
    }
    assert(hook_calls > 0);
    assert(custom.sport_factor == 1.0);
    assert(custom.current_gear <= 4);

    /* 7. Eco low-load (12% steady CPU) upshifts early past G1 around ~2200 RPM */
    EngineSynth low_eco;
    engine_synth_init(&low_eco, 44100.0, 0.8, SOUND_PROFILE_GEARED);
    engine_synth_set_cpu_state(&low_eco, 12.0, 12.0);
    engine_synth_set_thermal_state(&low_eco, 40.0, 1, 0.0);
    for (int c = 0; c < 120; c++) { /* ~5.5s */
        engine_synth_render_f32(&low_eco, buf, 2048);
    }
    assert(low_eco.current_gear >= 2);
    assert(low_eco.current_rpm < 2250.0);
}

static void test_cpu_threshold(void) {
    /* Default thresholds: ev = 20%, cvt/geared = 0% */
    assert(fabs(engine_synth_default_threshold(SOUND_PROFILE_EV) - 20.0) < 1e-9);
    assert(fabs(engine_synth_default_threshold(SOUND_PROFILE_CVT) - 0.0) < 1e-9);
    assert(fabs(engine_synth_default_threshold(SOUND_PROFILE_GEARED) - 0.0) < 1e-9);

    EngineSynth ev;
    engine_synth_init(&ev, 44100.0, 0.5, SOUND_PROFILE_EV);
    assert(fabs(ev.cpu_threshold_pct - 20.0) < 1e-9);
    assert(ev.output_active == 0);

    /* At or below 20% CPU, ev treats 20% as 0% and stays silent */
    float buf[4410];
    engine_synth_set_cpu(&ev, 19.9);
    assert(ev.output_active == 0);
    for (int c = 0; c < 10; c++) {
        engine_synth_render_f32(&ev, buf, 4410);
        for (size_t i = 0; i < 4410; i++) {
            assert(buf[i] == 0.0f);
        }
    }
    engine_synth_set_cpu(&ev, 20.0);
    assert(ev.output_active == 0);
    engine_synth_render_f32(&ev, buf, 4410);
    for (size_t i = 0; i < 4410; i++) {
        assert(buf[i] == 0.0f);
    }

    /* Above 20%, sound scales smoothly from 0 without sudden jump */
    engine_synth_set_cpu(&ev, 22.0);
    assert(ev.output_active == 1);
    for (int c = 0; c < 10; c++) {
        engine_synth_render_f32(&ev, buf, 4410);
    }
    double rms_low = 0.0;
    for (size_t i = 0; i < 4410; i++) {
        rms_low += (double)buf[i] * (double)buf[i];
    }
    rms_low = sqrt(rms_low / 4410.0);
    assert(rms_low > 0.002);

    /* 60% CPU with 20% threshold maps to 50% scaled load; 100% maps to 100% */
    engine_synth_set_cpu(&ev, 60.0);
    for (int c = 0; c < 15; c++) {
        engine_synth_render_f32(&ev, buf, 4410);
    }
    double rms_mid = 0.0;
    for (size_t i = 0; i < 4410; i++) {
        rms_mid += (double)buf[i] * (double)buf[i];
    }
    rms_mid = sqrt(rms_mid / 4410.0);
    assert(rms_mid > rms_low * 2.0);
    assert(fabs(ev.current_rpm - engine_synth_load_to_rpm(SOUND_PROFILE_EV, 0.5)) < 5.0);

    engine_synth_set_cpu(&ev, 100.0);
    for (int c = 0; c < 15; c++) {
        engine_synth_render_f32(&ev, buf, 4410);
    }
    assert(fabs(ev.current_rpm - engine_synth_load_to_rpm(SOUND_PROFILE_EV, 1.0)) < 5.0);

    /* Dropping back below 20% fades smoothly down to exact silence without sudden cutoff */
    engine_synth_set_cpu(&ev, 10.0);
    assert(ev.output_active == 0);
    float prev_sample = 0.0f;
    for (int c = 0; c < 30; c++) { /* 3.0s smooth glide down to 0 */
        engine_synth_render_f32(&ev, buf, 4410);
        for (size_t i = 0; i < 4410; i++) {
            if (c > 0 || i > 0) {
                assert(fabs(buf[i] - prev_sample) < 0.25f);
            }
            prev_sample = buf[i];
        }
    }
    for (size_t i = 0; i < 4410; i++) {
        assert(buf[i] == 0.0f);
    }

    /* Thermal beep still plays when CPU is below threshold */
    engine_synth_trigger_beep(&ev);
    engine_synth_render_f32(&ev, buf, 4410);
    double rms_beep = 0.0;
    for (size_t i = 0; i < 4410; i++) {
        rms_beep += (double)buf[i] * (double)buf[i];
    }
    rms_beep = sqrt(rms_beep / 4410.0);
    assert(rms_beep > 0.05);

    /* Overriding ev threshold to 0% allows output at low CPU */
    engine_synth_set_cpu_threshold(&ev, 0.0);
    engine_synth_set_cpu(&ev, 5.0);
    assert(ev.output_active == 1);
    for (int c = 0; c < 5; c++) {
        engine_synth_render_f32(&ev, buf, 4410);
    }
    double rms_zero_thresh = 0.0;
    for (size_t i = 0; i < 4410; i++) {
        rms_zero_thresh += (double)buf[i] * (double)buf[i];
    }
    assert(sqrt(rms_zero_thresh / 4410.0) > 0.01);

    /* Raising threshold on geared profile gates it off below threshold */
    EngineSynth geared;
    engine_synth_init(&geared, 44100.0, 0.5, SOUND_PROFILE_GEARED);
    assert(fabs(geared.cpu_threshold_pct - 0.0) < 1e-9);
    assert(geared.output_active == 1);
    engine_synth_set_cpu_threshold(&geared, 35.0);
    engine_synth_set_cpu(&geared, 25.0);
    assert(geared.output_active == 0);
    for (int c = 0; c < 25; c++) {
        engine_synth_render_f32(&geared, buf, 4410);
    }
    for (size_t i = 0; i < 4410; i++) {
        assert(buf[i] == 0.0f);
    }

    /* EngineMixer respects per-track thresholds (defaults & overrides) */
    SoundTrackConfig mix_tracks[2] = {
        { .profile = SOUND_PROFILE_GEARED, .volume = 0.2 },
        { .profile = SOUND_PROFILE_EV, .volume = 0.2 }
    };
    EngineMixer mixer;
    assert(engine_mixer_init(&mixer, 44100.0, mix_tracks, 2) == 0);
    assert(fabs(mixer.tracks[0].cpu_threshold_pct - 0.0) < 1e-9);
    assert(fabs(mixer.tracks[1].cpu_threshold_pct - 20.0) < 1e-9);

    engine_mixer_set_cpu_state(&mixer, 10.0, 10.0);
    assert(mixer.tracks[0].output_active == 1);
    assert(mixer.tracks[1].output_active == 0);

    engine_mixer_set_cpu_state(&mixer, 25.0, 25.0);
    assert(mixer.tracks[0].output_active == 1);
    assert(mixer.tracks[1].output_active == 1);
}

static double rms_f32(const float *buf, size_t n) {
    double sum = 0.0;
    for (size_t i = 0; i < n; i++) sum += (double)buf[i] * (double)buf[i];
    return sqrt(sum / (double)n);
}

static void test_fan_profile(void) {
    SoundProfile prof;
    assert(sound_profile_from_str("fan", &prof) == 0 && prof == SOUND_PROFILE_FAN);
    assert(sound_profile_from_str("FAN", &prof) == 0 && prof == SOUND_PROFILE_FAN);
    assert(sound_profile_is_temp_driven(SOUND_PROFILE_FAN));
    assert(!sound_profile_is_temp_driven(SOUND_PROFILE_EV));
    assert(!sound_profile_is_temp_driven(SOUND_PROFILE_CVT));
    assert(!sound_profile_is_temp_driven(SOUND_PROFILE_GEARED));
    assert(fabs(engine_synth_default_threshold(SOUND_PROFILE_FAN) - 50.0) < 1e-9);
    verify_profile_synthesis(SOUND_PROFILE_FAN);

    /* Fan synth: [50C, 100C] -> [0, 1] load, same RPM curve as EV */
    static float buf[4410];
    EngineSynth fan;
    engine_synth_init(&fan, 44100.0, 0.5, SOUND_PROFILE_FAN);
    assert(fan.profile == SOUND_PROFILE_FAN);
    assert(fabs(fan.cpu_threshold_pct - 50.0) < 1e-9);

    engine_synth_set_temp(&fan, 45.0);
    assert(fan.output_active == 0);
    for (int k = 0; k < 5; k++) engine_synth_render_f32(&fan, buf, 4410);
    for (size_t i = 0; i < 4410; i++) assert(buf[i] == 0.0f);

    engine_synth_set_temp(&fan, 75.0);
    assert(fan.output_active == 1);
    for (int k = 0; k < 20; k++) engine_synth_render_f32(&fan, buf, 4410);
    assert(rms_f32(buf, 4410) > 1e-3);
    assert(fabs(fan.current_rpm - engine_synth_load_to_rpm(SOUND_PROFILE_FAN, 0.5)) < 5.0);
    assert(fabs(engine_synth_load_to_rpm(SOUND_PROFILE_FAN, 0.5) -
                engine_synth_load_to_rpm(SOUND_PROFILE_EV, 0.5)) < 1e-9);

    /* Above 100C clamps to full fan speed */
    engine_synth_set_temp(&fan, 120.0);
    for (int k = 0; k < 20; k++) engine_synth_render_f32(&fan, buf, 4410);
    assert(fabs(fan.current_rpm - engine_synth_load_to_rpm(SOUND_PROFILE_FAN, 1.0)) < 5.0);

    /* Mixer routes CPU usage to CPU profiles and temperature to fan tracks only */
    SoundTrackConfig tracks[2] = {
        { .profile = SOUND_PROFILE_FAN, .volume = 0.2 },
        { .profile = SOUND_PROFILE_EV, .volume = 0.2 }
    };
    EngineMixer mixer;
    assert(engine_mixer_init(&mixer, 44100.0, tracks, 2) == 0);
    assert(fabs(mixer.tracks[0].cpu_threshold_pct - 50.0) < 1e-9);
    assert(fabs(mixer.tracks[1].cpu_threshold_pct - 20.0) < 1e-9);

    engine_mixer_set_cpu_state(&mixer, 80.0, 80.0);
    assert(mixer.tracks[0].output_active == 0);
    assert(mixer.tracks[1].output_active == 1);
    assert(fabs(mixer.tracks[0].target_cpu_pct - 0.0) < 1e-9);

    engine_mixer_set_fan_temp(&mixer, 75.0);
    assert(mixer.tracks[0].output_active == 1);
    assert(fabs(mixer.tracks[0].target_cpu_pct - 75.0) < 1e-9);
    assert(fabs(mixer.tracks[1].target_cpu_pct - 80.0) < 1e-9);

    engine_mixer_set_cpu_state(&mixer, 10.0, 10.0);
    assert(mixer.tracks[0].output_active == 1);
    assert(mixer.tracks[1].output_active == 0);

    engine_mixer_set_fan_temp(&mixer, 40.0);
    assert(mixer.tracks[0].output_active == 0);
}

static void test_fan_cli(void) {
    AppConfig cfg;

    /* Fan defaults to 50C */
    char *args_fan[] = {"cpu-sound", "-p", "fan"};
    assert(cli_parse_args(3, args_fan, &cfg, NULL) == CLI_OK);
    assert(cfg.num_tracks == 1 && cfg.tracks[0].profile == SOUND_PROFILE_FAN);
    assert(fabs(cfg.tracks[0].cpu_threshold - 50.0) < 1e-9);

    /* Per-profile -t in C: bare number or C suffix */
    char *args_fan_t[] = {"cpu-sound", "-p", "fan", "-t", "60"};
    assert(cli_parse_args(5, args_fan_t, &cfg, NULL) == CLI_OK);
    assert(fabs(cfg.tracks[0].cpu_threshold - 60.0) < 1e-9);

    char *args_fan_tc[] = {"cpu-sound", "-p", "fan:0.1", "--threshold", "65.5C"};
    assert(cli_parse_args(5, args_fan_tc, &cfg, NULL) == CLI_OK);
    assert(fabs(cfg.tracks[0].cpu_threshold - 65.5) < 1e-9);
    assert(fabs(cfg.tracks[0].volume - 0.1) < 1e-9);

    char *args_fan_tlc[] = {"cpu-sound", "-p", "fan", "-t", "70c"};
    assert(cli_parse_args(5, args_fan_tlc, &cfg, NULL) == CLI_OK);
    assert(fabs(cfg.tracks[0].cpu_threshold - 70.0) < 1e-9);

    /* Global -t applies only to CPU profiles; fan keeps 50C */
    char *args_global[] = {"cpu-sound", "-t", "30", "-p", "fan", "-p", "ev", "-p", "car"};
    assert(cli_parse_args(9, args_global, &cfg, NULL) == CLI_OK);
    assert(cfg.num_tracks == 4);
    assert(fabs(cfg.tracks[0].cpu_threshold - 50.0) < 1e-9);
    assert(fabs(cfg.tracks[1].cpu_threshold - 30.0) < 1e-9);
    assert(fabs(cfg.tracks[2].cpu_threshold - 30.0) < 1e-9);
    assert(fabs(cfg.tracks[3].cpu_threshold - 30.0) < 1e-9);

    /* Mixed per-profile -t: bare number fan,ev group applies to both */
    char *args_mixed[] = {"cpu-sound", "-p", "fan,ev", "-t", "40"};
    assert(cli_parse_args(5, args_mixed, &cfg, NULL) == CLI_OK);
    assert(fabs(cfg.tracks[0].cpu_threshold - 40.0) < 1e-9);
    assert(fabs(cfg.tracks[1].cpu_threshold - 40.0) < 1e-9);

    /* Per-profile pairing: fan in C, ev in % */
    char *args_pair[] = {"cpu-sound", "-p", "fan", "-t", "55C", "-p", "ev", "-t", "25%"};
    assert(cli_parse_args(9, args_pair, &cfg, NULL) == CLI_OK);
    assert(fabs(cfg.tracks[0].cpu_threshold - 55.0) < 1e-9);
    assert(fabs(cfg.tracks[1].cpu_threshold - 25.0) < 1e-9);

    /* Unit mismatches and out-of-range values are rejected */
    char *bad_fan_pct[] = {"cpu-sound", "-p", "fan", "-t", "60%"};
    assert(cli_parse_args(5, bad_fan_pct, &cfg, NULL) == CLI_ERROR);
    char *bad_ev_c[] = {"cpu-sound", "-p", "ev", "-t", "60C"};
    assert(cli_parse_args(5, bad_ev_c, &cfg, NULL) == CLI_ERROR);
    char *bad_mixed_pct[] = {"cpu-sound", "-p", "fan,ev", "-t", "40%"};
    assert(cli_parse_args(5, bad_mixed_pct, &cfg, NULL) == CLI_ERROR);
    char *bad_global_c[] = {"cpu-sound", "-t", "60C", "-p", "fan"};
    assert(cli_parse_args(5, bad_global_c, &cfg, NULL) == CLI_ERROR);
    char *bad_range[] = {"cpu-sound", "-p", "fan", "-t", "101C"};
    assert(cli_parse_args(5, bad_range, &cfg, NULL) == CLI_ERROR);
    char *bad_c_only[] = {"cpu-sound", "-p", "fan", "-t", "C"};
    assert(cli_parse_args(5, bad_c_only, &cfg, NULL) == CLI_ERROR);
    char *bad_pct_c[] = {"cpu-sound", "-p", "fan", "-t", "50%C"};
    assert(cli_parse_args(5, bad_pct_c, &cfg, NULL) == CLI_ERROR);
}

static void test_fan_temp_source(void) {
    const double dt = 0.1;

    /* Sensor path: uses ThermalMonitor's averaged CPU temperature directly */
    ThermalMonitor therm;
    assert(thermal_monitor_init(&therm, 10.0) == 0);
    assert(thermal_monitor_set_window(&therm, 1.0, 100) == 0);

    FanTemp ft;
    fan_temp_init(&ft);
    for (int i = 0; i < 5; i++) {
        double avg_c = thermal_monitor_push_temp_c(&therm, 60.0);
        fan_temp_update(&ft, 1, avg_c, 50.0, 0.0, dt);
    }
    assert(ft.estimated == 0);
    assert(fabs(ft.temp_c - thermal_monitor_avg_temp_c(&therm)) < 1e-9);
    assert(fabs(ft.temp_c - 60.0) < 1e-9);
    for (int i = 0; i < 5; i++) {
        double avg_c = thermal_monitor_push_temp_c(&therm, 70.0);
        fan_temp_update(&ft, 1, avg_c, 50.0, 0.0, dt);
    }
    assert(fabs(ft.temp_c - thermal_monitor_avg_temp_c(&therm)) < 1e-9);
    assert(fabs(ft.temp_c - 65.0) < 1e-9);
    thermal_monitor_destroy(&therm);

    /* Sensor drop-out switches to the fallback estimate (kept warm in the background) */
    double est = fan_temp_update(&ft, 0, 0.0, 50.0, 0.0, dt);
    assert(ft.estimated == 1);
    assert(fabs(est - ft.virtual_temp_c) < 1e-9);
    assert(est > 38.0 && est < 80.0);

    /* Fallback: idle stays at ambient 38C, sustained 100% CPU heats toward 103C */
    fan_temp_init(&ft);
    for (int i = 0; i < 100; i++) fan_temp_update(&ft, 0, 0.0, 0.0, 0.0, dt);
    assert(fabs(ft.temp_c - 38.0) < 1e-6);
    for (int i = 0; i < 100; i++) fan_temp_update(&ft, 0, 0.0, 100.0, 0.0, dt);
    double after_10s = ft.temp_c;
    assert(after_10s > 45.0 && after_10s < 70.0);  /* ~22s heating time constant */
    for (int i = 0; i < 3000; i++) fan_temp_update(&ft, 0, 0.0, 100.0, 0.0, dt);
    assert(fabs(ft.temp_c - 103.0) < 0.5);

    /* Fallback cools more slowly (~35s) once CPU load drops */
    for (int i = 0; i < 100; i++) fan_temp_update(&ft, 0, 0.0, 0.0, 0.0, dt);
    assert(ft.temp_c > 85.0 && ft.temp_c < 103.0);

    /* Fallback: macOS thermal pressure floor raises the estimate */
    fan_temp_init(&ft);
    fan_temp_update(&ft, 0, 0.0, 0.0, 85.0, dt);
    assert(fabs(ft.temp_c - 85.0) < 1e-9);
    assert(ft.estimated == 1);
    /* Sensor present ignores pressure floor */
    fan_temp_update(&ft, 1, 55.0, 0.0, 85.0, dt);
    assert(fabs(ft.temp_c - 55.0) < 1e-9);
    assert(ft.estimated == 0);

    /* Fallback estimate crosses the 50C fan default at roughly 21% sustained CPU */
    fan_temp_init(&ft);
    for (int i = 0; i < 3000; i++) fan_temp_update(&ft, 0, 0.0, 18.0, 0.0, dt);
    assert(ft.temp_c < 50.0);
    for (int i = 0; i < 3000; i++) fan_temp_update(&ft, 0, 0.0, 25.0, 0.0, dt);
    assert(ft.temp_c > 50.0);
}

static void test_hybrid_cli(void) {
    AppConfig cfg;

    /* Default hybrid: EV at default vol (0.05) & 20% threshold, CVT at 0.5x vol & 60% threshold + 50-80C */
    char *args_def[] = {"cpu-sound", "-p", "hybrid"};
    assert(cli_parse_args(3, args_def, &cfg, NULL) == CLI_OK);
    assert(cfg.num_tracks == 2);
    assert(cfg.tracks[0].profile == SOUND_PROFILE_EV);
    assert(fabs(cfg.tracks[0].volume - DEFAULT_VOLUME) < 1e-9);
    assert(fabs(cfg.tracks[0].cpu_threshold - 20.0) < 1e-9);
    assert(cfg.tracks[0].has_temp_trigger == 0);
    assert(cfg.tracks[1].profile == SOUND_PROFILE_CVT);
    assert(fabs(cfg.tracks[1].volume - DEFAULT_VOLUME * 0.5) < 1e-9);
    assert(fabs(cfg.tracks[1].cpu_threshold - 60.0) < 1e-9);
    assert(cfg.tracks[1].has_temp_trigger == 1);
    assert(fabs(cfg.tracks[1].temp_threshold_c - 50.0) < 1e-9);
    assert(fabs(cfg.tracks[1].temp_max_c - 80.0) < 1e-9);
    assert(fabs(cfg.tracks[1].idle_rpm_override - 1500.0) < 1e-9);
    assert(fabs(cfg.tracks[1].temp_max_rpm - 3500.0) < 1e-9);

    /* Trailing -v, leading -v, and inline :vol scale EV=1.0x and CVT=0.5x */
    char *args_v[] = {"cpu-sound", "-p", "hybrid", "-v", "0.4"};
    assert(cli_parse_args(5, args_v, &cfg, NULL) == CLI_OK);
    assert(fabs(cfg.tracks[0].volume - 0.4) < 1e-9);
    assert(fabs(cfg.tracks[1].volume - 0.2) < 1e-9);

    char *args_inline[] = {"cpu-sound", "-p", "hybrid:0.3"};
    assert(cli_parse_args(3, args_inline, &cfg, NULL) == CLI_OK);
    assert(fabs(cfg.tracks[0].volume - 0.3) < 1e-9);
    assert(fabs(cfg.tracks[1].volume - 0.15) < 1e-9);

    char *args_lead_v[] = {"cpu-sound", "-v", "0.24", "-p", "HYBRID"};
    assert(cli_parse_args(5, args_lead_v, &cfg, NULL) == CLI_OK);
    assert(fabs(cfg.tracks[0].volume - 0.24) < 1e-9);
    assert(fabs(cfg.tracks[1].volume - 0.12) < 1e-9);

    /* -t sets EV threshold and derives CVT = ev_thresh + (100 - ev_thresh) / 2 */
    char *args_t0[] = {"cpu-sound", "-p", "hybrid", "-t", "0"};
    assert(cli_parse_args(5, args_t0, &cfg, NULL) == CLI_OK);
    assert(fabs(cfg.tracks[0].cpu_threshold - 0.0) < 1e-9);
    assert(fabs(cfg.tracks[1].cpu_threshold - 50.0) < 1e-9);

    char *args_t30[] = {"cpu-sound", "-p", "hybrid", "-t", "30%"};
    assert(cli_parse_args(5, args_t30, &cfg, NULL) == CLI_OK);
    assert(fabs(cfg.tracks[0].cpu_threshold - 30.0) < 1e-9);
    assert(fabs(cfg.tracks[1].cpu_threshold - 65.0) < 1e-9);

    char *args_global_t[] = {"cpu-sound", "-t", "60", "-p", "hybrid"};
    assert(cli_parse_args(5, args_global_t, &cfg, NULL) == CLI_OK);
    assert(fabs(cfg.tracks[0].cpu_threshold - 60.0) < 1e-9);
    assert(fabs(cfg.tracks[1].cpu_threshold - 80.0) < 1e-9);

    /* Temperature unit rejected for hybrid */
    char *bad_c[] = {"cpu-sound", "-p", "hybrid", "-t", "50C"};
    assert(cli_parse_args(5, bad_c, &cfg, NULL) == CLI_ERROR);
}

static double hybrid_cvt_rpm(double norm, double max_rpm) {
    return 1500.0 + (max_rpm - 1500.0) * pow(norm, 0.85);
}

static void test_hybrid_profile(void) {
    AppConfig cfg;
    char *args[] = {"cpu-sound", "-p", "hybrid", "-v", "0.4"};
    assert(cli_parse_args(5, args, &cfg, NULL) == CLI_OK);

    EngineMixer mixer;
    assert(engine_mixer_init(&mixer, 44100.0, cfg.tracks, cfg.num_tracks) == 0);
    assert(fabs(mixer.tracks[1].current_rpm - 1500.0) < 1e-9);

    float buf[4410];

    /* 1. Low CPU (15%) and cool temp (45C): both EV and CVT are silent/off (CVT stays at 1500 RPM) */
    engine_mixer_set_cpu_state(&mixer, 15.0, 15.0);
    engine_mixer_set_fan_temp(&mixer, 45.0);
    assert(mixer.tracks[0].output_active == 0);
    assert(mixer.tracks[1].output_active == 0);
    for (int k = 0; k < 5; k++) engine_mixer_render_f32(&mixer, buf, 4410);
    assert(fabs(mixer.tracks[1].current_rpm - 1500.0) < 1e-9);
    double peak = 0.0;
    for (size_t i = 0; i < 4410; i++) {
        double a = fabs((double)buf[i]);
        if (a > peak) peak = a;
    }
    assert(peak < 1e-6);

    /* 2. Moderate CPU (40%) and cool temp (45C): EV active, CVT still off (<60% and <=50C) */
    engine_mixer_set_cpu_state(&mixer, 40.0, 40.0);
    engine_mixer_set_fan_temp(&mixer, 45.0);
    assert(mixer.tracks[0].output_active == 1);
    assert(mixer.tracks[1].output_active == 0);
    for (int k = 0; k < 20; k++) engine_mixer_render_f32(&mixer, buf, 4410);
    assert(mixer.tracks[1].gate_gain == 0.0);
    assert(fabs(mixer.tracks[0].current_rpm - engine_synth_load_to_rpm(SOUND_PROFILE_EV, 0.25)) < 5.0);

    /* 3. Just above 50C (51.5C -> 0.05 trigger): smooth fade-in knee near 1500 RPM */
    engine_mixer_set_cpu_state(&mixer, 10.0, 10.0);
    engine_mixer_set_fan_temp(&mixer, 51.5);
    assert(mixer.tracks[1].output_active == 1);
    for (int k = 0; k < 20; k++) engine_mixer_render_f32(&mixer, buf, 4410);
    assert(mixer.tracks[1].gate_gain > 0.5 && mixer.tracks[1].gate_gain < 0.9);
    assert(fabs(mixer.tracks[1].current_rpm - hybrid_cvt_rpm(0.05, 3500.0)) < 5.0);

    /* 4. Low CPU (10%) and hot temp (65C -> 0.5 in 50-80C): EV off, CVT charging between 1500-3500 */
    engine_mixer_set_fan_temp(&mixer, 65.0);
    for (int k = 0; k < 20; k++) engine_mixer_render_f32(&mixer, buf, 4410);
    assert(mixer.tracks[1].gate_gain > 0.99);
    assert(fabs(mixer.tracks[1].current_rpm - hybrid_cvt_rpm(0.5, 3500.0)) < 5.0);

    /* 5. Temp at 80C and 95C caps CVT charging at 3500 RPM when CPU is low */
    engine_mixer_set_fan_temp(&mixer, 80.0);
    for (int k = 0; k < 20; k++) engine_mixer_render_f32(&mixer, buf, 4410);
    assert(fabs(mixer.tracks[1].current_rpm - 3500.0) < 5.0);
    engine_mixer_set_fan_temp(&mixer, 95.0);
    for (int k = 0; k < 20; k++) engine_mixer_render_f32(&mixer, buf, 4410);
    assert(fabs(mixer.tracks[1].current_rpm - 3500.0) < 5.0);

    /* 6. 100% CPU still takes CVT to 7000 RPM */
    engine_mixer_set_cpu_state(&mixer, 100.0, 100.0);
    for (int k = 0; k < 20; k++) engine_mixer_render_f32(&mixer, buf, 4410);
    assert(fabs(mixer.tracks[1].current_rpm - 7000.0) < 5.0);

    /* 7. Max(cpu_rpm, temp_rpm): CPU 90% (0.75 in [60, 100] -> ~5807 RPM) beats 80C (3500 RPM) */
    engine_mixer_set_cpu_state(&mixer, 90.0, 90.0);
    engine_mixer_set_fan_temp(&mixer, 80.0);
    for (int k = 0; k < 20; k++) engine_mixer_render_f32(&mixer, buf, 4410);
    assert(fabs(mixer.tracks[1].current_rpm - hybrid_cvt_rpm(0.75, 7000.0)) < 5.0);

    /* 8. Max(cpu_rpm, temp_rpm): 80C (3500 RPM) beats CPU 70% (0.25 in [60, 100] -> ~3194 RPM) */
    engine_mixer_set_cpu_state(&mixer, 70.0, 70.0);
    engine_mixer_set_fan_temp(&mixer, 80.0);
    for (int k = 0; k < 20; k++) engine_mixer_render_f32(&mixer, buf, 4410);
    assert(fabs(mixer.tracks[1].current_rpm - 3500.0) < 5.0);
}

int main(void) {
    test_cpu_monitor_sliding_window();
    test_engine_synth_profiles();
    test_cli_parsing();
    test_thermal_monitor_and_beep();
    test_multi_profile_mixer();
    test_adaptive_transmission_module();
    test_geared_adaptive_transmission();
    test_cpu_threshold();
    test_fan_profile();
    test_fan_cli();
    test_fan_temp_source();
    test_hybrid_cli();
    test_hybrid_profile();
    printf("All tests passed!\n");
    return 0;
}
