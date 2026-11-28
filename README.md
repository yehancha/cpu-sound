# cpu-sound

A lightweight macOS terminal app that synthesizes a continuous engine or CPU fan sound driven by your system's moving-average CPU usage.

## Features

- **Sound profiles**:
  - `cvt` (default): Continuous CVT-style combustion engine purr sweeping 800–6500 RPM with no gear shifts.
  - `fan`: Continuous CPU cooling fan airflow whoosh and subtle 7-blade passing hum sweeping 1200–5600 RPM.
- **Sliding-window CPU averaging**: Samples host CPU load via macOS Mach APIs and averages it over a configurable time window (default: **30 seconds**).
- **Configurable CLI parameters**: Pass profile, volume (default: **0.1**), and averaging interval via flags, or run with defaults.
- **Zero external dependencies**: Built with standard C11 and macOS `AudioToolbox`.

## Build & Run

```sh
make
./cpu-sound
```

### Options

```text
-p, --profile <name>     Sound profile: cvt, fan (default: cvt)
-v, --volume <level>     Output volume from 0.0 to 1.0, or 0% to 100% (default: 0.1)
-i, --interval <seconds> CPU usage averaging window in seconds (default: 30.0)
-q, --quiet              Disable live terminal status output
-h, --help               Show help message and exit
```

Examples:

```sh
./cpu-sound --profile fan
./cpu-sound --profile fan --volume 0.25 --interval 10
./cpu-sound -v 30% -i 15
```

Press `Ctrl+C` to stop.

## Tests

```sh
make test
```
