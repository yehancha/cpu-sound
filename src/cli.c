#include "cli.h"

#include <errno.h>
#include <getopt.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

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

void cli_print_usage(const char *prog_name, FILE *out_stream) {
    const char *name = (prog_name && prog_name[0] != '\0') ? prog_name : "cpu-sound";
    fprintf(
        out_stream,
        "Usage: %s [OPTIONS]\n"
        "\n"
        "Plays a continuous engine or CPU fan sound modulated by averaged CPU usage.\n"
        "\n"
        "Options:\n"
        "  -p, --profile <name>     Sound profile: cvt, fan, geared (default: %s)\n"
        "  -v, --volume <level>     Output volume from 0.0 to 1.0, or 0%% to 100%%\n"
        "                           (default: %.1f)\n"
        "  -i, --interval <seconds> CPU usage averaging window in seconds, (0, 3600]\n"
        "                           (default: %.1f)\n"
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

    cfg->volume = DEFAULT_VOLUME;
    cfg->interval_sec = DEFAULT_INTERVAL_SEC;
    cfg->profile = DEFAULT_PROFILE;
    cfg->quiet = 0;
    cfg->show_help = 0;

    static const struct option long_opts[] = {
        {"profile",  required_argument, NULL, 'p'},
        {"volume",   required_argument, NULL, 'v'},
        {"interval", required_argument, NULL, 'i'},
        {"quiet",    no_argument,       NULL, 'q'},
        {"help",     no_argument,       NULL, 'h'},
        {NULL,       0,                 NULL, 0}
    };

    /* Reset getopt state so cli_parse_args can be called repeatedly in tests. */
    optind = 1;
    opterr = 0;

    int opt;
    while ((opt = getopt_long(argc, argv, "p:v:i:qh", long_opts, NULL)) != -1) {
        switch (opt) {
            case 'p':
                if (sound_profile_from_str(optarg, &cfg->profile) != 0) {
                    if (err_stream) {
                        fprintf(err_stream,
                                "Error: unknown profile '%s' (expected 'cvt', 'fan', or 'geared')\n",
                                optarg);
                    }
                    return CLI_ERROR;
                }
                break;
            case 'v':
                if (parse_volume_value(optarg, &cfg->volume) != 0) {
                    if (err_stream) {
                        fprintf(err_stream,
                                "Error: invalid volume '%s' (expected 0.0-1.0 or 0%%-100%%)\n",
                                optarg);
                    }
                    return CLI_ERROR;
                }
                break;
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

    return CLI_OK;
}
