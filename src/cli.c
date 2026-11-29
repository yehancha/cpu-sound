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
} PendingTrackGroup;

static int parse_volume_value(const char *str, double *out_val) {
    if (!str || str[0] == '\0') return -1;

    errno = 0;
    char *end = NULL;
    double val = strtod(str, &end);
    if (errno != 0 || end == str || !isfinite(val)) {
        return -1;
    }

    if (*end == '%') {
        if (end[1] != '\0') return -1;
        val /= 100.0;
    } else if (*end != '\0') {
        return -1;
    }

    if (val < 0.0 || val > 1.0) {
        return -1;
    }

    *out_val = val;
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

        if (str_eq_ci(item, "geared+fan") || str_eq_ci(item, "geared-fan") || str_eq_ci(item, "car")) {
            if (cfg->num_tracks + 2 > MAX_MIXER_TRACKS) {
                if (err_stream) {
                    fprintf(err_stream, "Error: too many sound profiles (max %d)\n", MAX_MIXER_TRACKS);
                }
                return -1;
            }
            size_t idx = cfg->num_tracks;
            cfg->tracks[idx].profile = SOUND_PROFILE_GEARED;
            cfg->tracks[idx].volume = vol;
            cfg->tracks[idx + 1].profile = SOUND_PROFILE_FAN;
            cfg->tracks[idx + 1].volume = vol * 0.25;
            cfg->num_tracks += 2;
            if (has_inline_vol) {
                pending->count = 0;
            } else {
                pending->start_idx = idx;
                pending->count = 2;
                pending->scales[0] = 1.0;
                pending->scales[1] = 0.25;
            }
        } else {
            SoundProfile prof;
            if (sound_profile_from_str(item, &prof) != 0) {
                if (err_stream) {
                    fprintf(err_stream,
                            "Error: unknown profile '%s' (expected 'cvt', 'fan', 'geared', or 'car')\n",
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

    return 0;
}

void cli_print_usage(const char *prog_name, FILE *out_stream) {
    const char *name = (prog_name && prog_name[0] != '\0') ? prog_name : "cpu-sound";
    fprintf(
        out_stream,
        "Usage: %s [OPTIONS]\n"
        "\n"
        "Plays one or more continuous engine/fan sounds modulated by CPU usage.\n"
        "\n"
        "Options:\n"
        "  -p, --profile <spec>     Sound profile: cvt, fan, geared, car, geared+fan (default: %s)\n"
        "                           car / geared+fan / geared-fan plays geared at vol and fan at 0.25x vol\n"
        "                           Repeat -p or use commas / :vol to layer sounds,\n"
        "                           e.g. -p fan:0.1 -p geared:0.2 or -p fan -v 0.1 -p geared -v 0.2\n"
        "  -v, --volume <level>     Volume from 0.0 to 1.0, or 0%% to 100%% (default: %.2f)\n"
        "                           Applies to the preceding -p profile or as default\n"
        "  -i, --interval <seconds> CPU usage averaging window in seconds, (0, 3600]\n"
        "                           (default: %.1f)\n"
        "      --no-adaptive        Disable thermal adaptive transmission for geared profile\n"
        "  -q, --quiet              Disable live terminal status output\n"
        "  -h, --help               Show this help message and exit\n",
        name,
        "fan",
        DEFAULT_VOLUME,
        DEFAULT_INTERVAL_SEC
    );
}

CliParseResult cli_parse_args(int argc, char *const argv[], AppConfig *cfg, FILE *err_stream) {
    if (!cfg) return CLI_ERROR;

    memset(cfg, 0, sizeof(*cfg));
    cfg->volume = DEFAULT_VOLUME;
    cfg->interval_sec = DEFAULT_INTERVAL_SEC;
    cfg->profile = DEFAULT_PROFILE;
    cfg->adaptive_trans = 1;

    double default_vol = DEFAULT_VOLUME;
    PendingTrackGroup pending = {0, 0, {1.0, 1.0}};

    enum {
        OPT_ADAPTIVE = 1000,
        OPT_NO_ADAPTIVE = 1001
    };

    static const struct option long_opts[] = {
        {"profile",     required_argument, NULL, 'p'},
        {"volume",      required_argument, NULL, 'v'},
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
    while ((opt = getopt_long(argc, argv, "p:v:i:qh", long_opts, NULL)) != -1) {
        switch (opt) {
            case 'p':
                if (parse_profile_spec(optarg, default_vol, cfg, &pending, err_stream) != 0) {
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
        cfg->num_tracks = 1;
    }

    cfg->profile = cfg->tracks[0].profile;
    cfg->volume = cfg->tracks[0].volume;

    return CLI_OK;
}
