#ifndef CLI_H
#define CLI_H

#include "engine_synth.h"

#include <stddef.h>
#include <stdio.h>

#define DEFAULT_VOLUME 0.05
#define DEFAULT_INTERVAL_SEC 10.0
#define DEFAULT_PROFILE SOUND_PROFILE_FAN

typedef struct {
    SoundTrackConfig tracks[MAX_MIXER_TRACKS];
    size_t num_tracks;
    double volume;         /* Convenience copy of tracks[0].volume */
    double cpu_threshold;  /* Convenience copy of tracks[0].cpu_threshold */
    double interval_sec;
    SoundProfile profile;  /* Convenience copy of tracks[0].profile */
    int adaptive_trans;    /* Enable adaptive transmission for geared profile (default: 1) */
    int quiet;
    int show_help;
} AppConfig;

typedef enum {
    CLI_OK = 0,
    CLI_EXIT_HELP = 1,
    CLI_ERROR = -1
} CliParseResult;

/* Parses command-line arguments into cfg. Writes diagnostics to err_stream if non-NULL. */
CliParseResult cli_parse_args(int argc, char *const argv[], AppConfig *cfg, FILE *err_stream);

/* Prints usage text to out_stream. */
void cli_print_usage(const char *prog_name, FILE *out_stream);

#endif /* CLI_H */
