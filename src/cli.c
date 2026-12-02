#include "cli.h"

#include <ctype.h>
#include <errno.h>
#include <getopt.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

static int str_eq_ci(const char *a, const char *b) {
    if (!a || !b) return 0;
    while (*a && *b) {
        if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) return 0;
        a++;
        b++;
    }
    return *a == '\0' && *b == '\0';
}

typedef struct {
    size_t start_idx;
    size_t count;
    double scales[2];
    size_t thresh_start_idx;
    size_t thresh_count;
} PendingTrackGroup;

static int parse_bounded_number(
    const char *str,
    double min_val,
    double max_val,
    double pct_scale,
    double *out_val
) {
    if (!str || str[0] == '\0') return -1;

    errno = 0;
    char *end = NULL;
    double val = strtod(str, &end);
    if (errno != 0 || end == str || !isfinite(val)) {
        return -1;
    }

    if (*end == '%') {
        if (end[1] != '\0') return -1;
        val *= pct_scale;
    } else if (*end != '\0') {
        return -1;
    }

    if (val < min_val || val > max_val) {
        return -1;
    }

    *out_val = val;
    return 0;
}

static int parse_volume_value(const char *str, double *out_val) {
    return parse_bounded_number(str, 0.0, 1.0, 0.01, out_val);
}

typedef enum {
    THRESH_UNIT_NONE = 0,    /* Bare number: CPU % for usage profiles, C for fan */
    THRESH_UNIT_PCT = 1,     /* "%" suffix: CPU usage profiles only */
    THRESH_UNIT_CELSIUS = 2  /* "C" suffix: temperature-driven (fan) profiles only */
} ThresholdUnit;

static int parse_threshold_value(const char *str, double *out_val, ThresholdUnit *out_unit) {
    if (!str || str[0] == '\0') return -1;

    size_t len = strlen(str);
    char last = str[len - 1];
    if (last == 'C' || last == 'c') {
        char buf[64];
        if (len < 2 || len >= sizeof(buf)) return -1;
        memcpy(buf, str, len - 1);
        buf[len - 1] = '\0';
        if (strchr(buf, '%')) return -1;
        if (parse_bounded_number(buf, 0.0, 100.0, 1.0, out_val) != 0) return -1;
        *out_unit = THRESH_UNIT_CELSIUS;
        return 0;
    }

    if (parse_bounded_number(str, 0.0, 100.0, 1.0, out_val) != 0) return -1;
    *out_unit = (last == '%') ? THRESH_UNIT_PCT : THRESH_UNIT_NONE;
    return 0;
}

#define HYBRID_TEMP_TRIGGER_MIN_C 50.0
#define HYBRID_TEMP_TRIGGER_MAX_C 80.0
#define HYBRID_CVT_IDLE_RPM       1500.0
#define HYBRID_CVT_TEMP_MAX_RPM   3500.0

static double hybrid_cvt_threshold(double ev_thresh) {
    return ev_thresh + (100.0 - ev_thresh) * 0.5;
}

/* Default threshold for a newly added track: an earlier global -t applies only to
 * CPU-usage profiles; temperature-driven (fan) tracks keep their own default in C. */
static double track_default_threshold(SoundProfile prof, int has_default_thresh, double default_thresh) {
    if (has_default_thresh && !sound_profile_is_temp_driven(prof)) {
        return default_thresh;
    }
    return engine_synth_default_threshold(prof);
}

static int add_composite_tracks(
    AppConfig *cfg,
    PendingTrackGroup *pending,
    SoundProfile prof0,
    double scale0,
    SoundProfile prof1,
    double scale1,
    int is_hybrid,
    double vol,
    int has_inline_vol,
    int has_default_thresh,
    double default_thresh,
    FILE *err_stream
) {
    if (cfg->num_tracks + 2 > MAX_MIXER_TRACKS) {
        if (err_stream) {
            fprintf(err_stream, "Error: too many sound profiles (max %d)\n", MAX_MIXER_TRACKS);
        }
        return -1;
    }
    size_t idx = cfg->num_tracks;
    double thresh0 = track_default_threshold(prof0, has_default_thresh, default_thresh);
    double thresh1 = is_hybrid
        ? hybrid_cvt_threshold(thresh0)
        : track_default_threshold(prof1, has_default_thresh, default_thresh);

    cfg->tracks[idx].profile = prof0;
    cfg->tracks[idx].volume = vol * scale0;
    cfg->tracks[idx].cpu_threshold = thresh0;
    cfg->tracks[idx].has_cpu_threshold = 1;

    cfg->tracks[idx + 1].profile = prof1;
    cfg->tracks[idx + 1].volume = vol * scale1;
    cfg->tracks[idx + 1].cpu_threshold = thresh1;
    cfg->tracks[idx + 1].has_cpu_threshold = 1;
    if (is_hybrid) {
        cfg->tracks[idx + 1].has_temp_trigger = 1;
        cfg->tracks[idx + 1].temp_threshold_c = HYBRID_TEMP_TRIGGER_MIN_C;
        cfg->tracks[idx + 1].temp_max_c = HYBRID_TEMP_TRIGGER_MAX_C;
        cfg->tracks[idx + 1].idle_rpm_override = HYBRID_CVT_IDLE_RPM;
        cfg->tracks[idx + 1].temp_max_rpm = HYBRID_CVT_TEMP_MAX_RPM;
    }

    cfg->num_tracks += 2;
    if (has_inline_vol) {
        pending->count = 0;
    } else {
        pending->start_idx = idx;
        pending->count = 2;
        pending->scales[0] = scale0;
        pending->scales[1] = scale1;
    }
    return 0;
}

static int parse_interval_value(const char *str, double *out_val) {
    if (!str || str[0] == '\0') return -1;

    errno = 0;
    char *end = NULL;
    double val = strtod(str, &end);
    if (errno != 0 || end == str || *end != '\0' || !isfinite(val)) {
        return -1;
    }

    if (val <= 0.0 || val > 3600.0) {
        return -1;
    }

    *out_val = val;
    return 0;
}

static int parse_profile_spec(
    const char *spec,
    double default_vol,
    int has_default_thresh,
    double default_thresh,
    AppConfig *cfg,
    PendingTrackGroup *pending,
    FILE *err_stream
) {
    if (!spec || spec[0] == '\0') {
        if (err_stream) {
            fprintf(err_stream, "Error: empty profile specification\n");
        }
        return -1;
    }

    size_t group_start = cfg->num_tracks;
    const char *cur = spec;
    while (*cur != '\0') {
        const char *comma = strchr(cur, ',');
        size_t len = comma ? (size_t)(comma - cur) : strlen(cur);
        if (len == 0 || len >= 64) {
            if (err_stream) {
                fprintf(err_stream, "Error: invalid profile specification '%s'\n", spec);
            }
            return -1;
        }

        char item[64];
        memcpy(item, cur, len);
        item[len] = '\0';

        char *sep = strchr(item, ':');
        if (!sep) sep = strchr(item, '=');

        double vol = default_vol;
        int has_inline_vol = 0;

        if (sep) {
            *sep = '\0';
            const char *vol_str = sep + 1;
            if (parse_volume_value(vol_str, &vol) != 0) {
                if (err_stream) {
                    fprintf(err_stream,
                            "Error: invalid volume '%s' in profile '%s' (expected 0.0-1.0 or 0%%-100%%)\n",
                            vol_str, item);
                }
                return -1;
            }
            has_inline_vol = 1;
        }

        if (str_eq_ci(item, "geared+ev") || str_eq_ci(item, "geared-ev") || str_eq_ci(item, "car")) {
            if (add_composite_tracks(cfg, pending,
                                     SOUND_PROFILE_GEARED, 1.0,
                                     SOUND_PROFILE_EV, 0.25,
                                     0, vol, has_inline_vol,
                                     has_default_thresh, default_thresh, err_stream) != 0) {
                return -1;
            }
        } else if (str_eq_ci(item, "hybrid")) {
            if (add_composite_tracks(cfg, pending,
                                     SOUND_PROFILE_EV, 1.0,
                                     SOUND_PROFILE_CVT, 0.5,
                                     1, vol, has_inline_vol,
                                     has_default_thresh, default_thresh, err_stream) != 0) {
                return -1;
            }
        } else {
            SoundProfile prof;
            if (sound_profile_from_str(item, &prof) != 0) {
                if (err_stream) {
                    fprintf(err_stream,
                            "Error: unknown profile '%s' (expected 'cvt', 'ev', 'geared', 'fan', 'car', or 'hybrid')\n",
                            item);
                }
                return -1;
            }
            if (cfg->num_tracks >= MAX_MIXER_TRACKS) {
                if (err_stream) {
                    fprintf(err_stream, "Error: too many sound profiles (max %d)\n", MAX_MIXER_TRACKS);
                }
                return -1;
            }
            size_t idx = cfg->num_tracks++;
            cfg->tracks[idx].profile = prof;
            cfg->tracks[idx].volume = vol;
            cfg->tracks[idx].cpu_threshold = track_default_threshold(prof, has_default_thresh, default_thresh);
            cfg->tracks[idx].has_cpu_threshold = 1;
            if (has_inline_vol) {
                pending->count = 0;
            } else {
                pending->start_idx = idx;
                pending->count = 1;
                pending->scales[0] = 1.0;
            }
        }

        if (!comma) break;
        cur = comma + 1;
        if (*cur == '\0') {
            if (err_stream) {
                fprintf(err_stream, "Error: trailing comma in profile specification '%s'\n", spec);
            }
            return -1;
        }
    }

    pending->thresh_start_idx = group_start;
    pending->thresh_count = cfg->num_tracks - group_start;
    return 0;
}

void cli_print_usage(const char *prog_name, FILE *out_stream) {
    const char *name = (prog_name && prog_name[0] != '\0') ? prog_name : "cpu-sound";
    fprintf(
        out_stream,
        "Usage: %s [OPTIONS]\n"
        "\n"
        "Plays one or more continuous engine/EV/fan sounds modulated by CPU usage or temperature.\n"
        "\n"
        "Options:\n"
        "  -p, --profile <spec>     Sound profile: cvt, ev, geared, fan, car, geared+ev, hybrid (default: %s)\n"
        "                           fan sounds like ev but follows CPU temperature instead of usage\n"
        "                           car / geared+ev / geared-ev plays geared at vol and ev at 0.25x vol\n"
        "                           hybrid plays ev at vol and cvt at 0.5x vol (higher CPU or 50-80C)\n"
        "                           Repeat -p or use commas / :vol to layer sounds,\n"
        "                           e.g. -p ev:0.1 -p geared:0.2 or -p ev -v 0.1 -p geared -v 0.2\n"
        "  -v, --volume <level>     Volume from 0.0 to 1.0, or 0%% to 100%% (default: %.2f)\n"
        "                           Applies to the preceding -p profile or as default\n"
        "  -t, --threshold <pct>    Lower CPU %% acting as 0%% (scales [pct, 100%%] -> [0, 100%%])\n"
        "                           (default: %.0f%% for ev, %.0f%% for others)\n"
        "                           For fan: lower CPU temp in C, e.g. 60 or 60C (scales [t, 100C] -> [0, 100%%])\n"
        "                           (default: %.0fC)\n"
        "                           Applies to the preceding -p profile, or as default for CPU profiles\n"
        "  -i, --interval <seconds> CPU usage averaging window in seconds, (0, 3600]\n"
        "                           (default: %.1f)\n"
        "      --no-adaptive        Disable thermal adaptive transmission for geared profile\n"
        "  -q, --quiet              Disable live terminal status output\n"
        "  -h, --help               Show this help message and exit\n",
        name,
        "ev",
        DEFAULT_VOLUME,
        engine_synth_default_threshold(SOUND_PROFILE_EV),
        engine_synth_default_threshold(SOUND_PROFILE_CVT),
        engine_synth_default_threshold(SOUND_PROFILE_FAN),
        DEFAULT_INTERVAL_SEC
    );
}

CliParseResult cli_parse_args(int argc, char *const argv[], AppConfig *cfg, FILE *err_stream) {
    if (!cfg) return CLI_ERROR;

    memset(cfg, 0, sizeof(*cfg));
    cfg->volume = DEFAULT_VOLUME;
    cfg->cpu_threshold = engine_synth_default_threshold(DEFAULT_PROFILE);
    cfg->interval_sec = DEFAULT_INTERVAL_SEC;
    cfg->profile = DEFAULT_PROFILE;
    cfg->adaptive_trans = 1;

    double default_vol = DEFAULT_VOLUME;
    int has_default_thresh = 0;
    double default_thresh = 0.0;
    PendingTrackGroup pending = {0, 0, {1.0, 1.0}, 0, 0};

    enum {
        OPT_ADAPTIVE = 1000,
        OPT_NO_ADAPTIVE = 1001
    };

    static const struct option long_opts[] = {
        {"profile",     required_argument, NULL, 'p'},
        {"volume",      required_argument, NULL, 'v'},
        {"threshold",   required_argument, NULL, 't'},
        {"interval",    required_argument, NULL, 'i'},
        {"adaptive",    no_argument,       NULL, OPT_ADAPTIVE},
        {"no-adaptive", no_argument,       NULL, OPT_NO_ADAPTIVE},
        {"quiet",       no_argument,       NULL, 'q'},
        {"help",        no_argument,       NULL, 'h'},
        {NULL,          0,                 NULL, 0}
    };

    /* Reset getopt state so cli_parse_args can be called repeatedly in tests. */
    optind = 1;
    opterr = 0;

    int opt;
    while ((opt = getopt_long(argc, argv, "p:v:t:i:qh", long_opts, NULL)) != -1) {
        switch (opt) {
            case 'p':
                if (parse_profile_spec(optarg, default_vol, has_default_thresh, default_thresh,
                                       cfg, &pending, err_stream) != 0) {
                    return CLI_ERROR;
                }
                break;
            case 'v': {
                double vol = DEFAULT_VOLUME;
                if (parse_volume_value(optarg, &vol) != 0) {
                    if (err_stream) {
                        fprintf(err_stream,
                                "Error: invalid volume '%s' (expected 0.0-1.0 or 0%%-100%%)\n",
                                optarg);
                    }
                    return CLI_ERROR;
                }
                if (pending.count > 0) {
                    for (size_t i = 0; i < pending.count; i++) {
                        cfg->tracks[pending.start_idx + i].volume = vol * pending.scales[i];
                    }
                    pending.count = 0;
                } else {
                    default_vol = vol;
                }
                break;
            }
            case 't': {
                double thresh = 0.0;
                ThresholdUnit unit = THRESH_UNIT_NONE;
                if (parse_threshold_value(optarg, &thresh, &unit) != 0) {
                    if (err_stream) {
                        fprintf(err_stream,
                                "Error: invalid threshold '%s' (expected 0-100, 0%%-100%%, or 0C-100C for fan)\n",
                                optarg);
                    }
                    return CLI_ERROR;
                }
                if (pending.thresh_count > 0) {
                    for (size_t i = 0; i < pending.thresh_count; i++) {
                        SoundProfile prof = cfg->tracks[pending.thresh_start_idx + i].profile;
                        int is_temp = sound_profile_is_temp_driven(prof);
                        if ((is_temp && unit == THRESH_UNIT_PCT) || (!is_temp && unit == THRESH_UNIT_CELSIUS)) {
                            if (err_stream) {
                                fprintf(err_stream,
                                        is_temp
                                            ? "Error: threshold '%s' for %s must be a temperature in C (e.g. 60 or 60C)\n"
                                            : "Error: threshold '%s' for %s must be a CPU %% (e.g. 20 or 20%%)\n",
                                        optarg, sound_profile_name(prof));
                            }
                            return CLI_ERROR;
                        }
                    }
                    for (size_t i = 0; i < pending.thresh_count; i++) {
                        SoundTrackConfig *t = &cfg->tracks[pending.thresh_start_idx + i];
                        t->cpu_threshold = t->has_temp_trigger ? hybrid_cvt_threshold(thresh) : thresh;
                        t->has_cpu_threshold = 1;
                    }
                    pending.thresh_count = 0;
                } else if (unit == THRESH_UNIT_CELSIUS) {
                    if (err_stream) {
                        fprintf(err_stream,
                                "Error: temperature threshold '%s' must follow a fan profile (e.g. -p fan -t %s)\n",
                                optarg, optarg);
                    }
                    return CLI_ERROR;
                } else {
                    has_default_thresh = 1;
                    default_thresh = thresh;
                }
                break;
            }
            case 'i':
                if (parse_interval_value(optarg, &cfg->interval_sec) != 0) {
                    if (err_stream) {
                        fprintf(err_stream,
                                "Error: invalid interval '%s' (expected seconds in (0, 3600])\n",
                                optarg);
                    }
                    return CLI_ERROR;
                }
                break;
            case 'q':
                cfg->quiet = 1;
                break;
            case OPT_ADAPTIVE:
                cfg->adaptive_trans = 1;
                break;
            case OPT_NO_ADAPTIVE:
                cfg->adaptive_trans = 0;
                break;
            case 'h':
                cfg->show_help = 1;
                return CLI_EXIT_HELP;
            case '?':
            default:
                if (err_stream) {
                    fprintf(err_stream,
                            "Error: unknown or incomplete option '%s'\n",
                            (optind > 0 && optind <= argc && argv[optind - 1])
                                ? argv[optind - 1]
                                : "");
                }
                return CLI_ERROR;
        }
    }

    if (optind < argc) {
        if (err_stream) {
            fprintf(err_stream, "Error: unexpected argument '%s'\n", argv[optind]);
        }
        return CLI_ERROR;
    }

    if (cfg->num_tracks == 0) {
        cfg->tracks[0].profile = DEFAULT_PROFILE;
        cfg->tracks[0].volume = default_vol;
        cfg->tracks[0].cpu_threshold = track_default_threshold(DEFAULT_PROFILE, has_default_thresh, default_thresh);
        cfg->tracks[0].has_cpu_threshold = 1;
        cfg->num_tracks = 1;
    }

    cfg->profile = cfg->tracks[0].profile;
    cfg->volume = cfg->tracks[0].volume;
    cfg->cpu_threshold = cfg->tracks[0].cpu_threshold;

    return CLI_OK;
}
