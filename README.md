# cpu-sound

A lightweight macOS terminal app that synthesizes a continuous CVT-style engine sound driven by your system's moving-average CPU usage.

## Features

- **Continuous CVT engine synthesis**: Smoothly sweeps virtual RPM (800–6500 RPM) based on CPU load with no gear shifts.
- **Sliding-window CPU averaging**: Samples host CPU load via macOS Mach APIs and averages it over a configurable time window (default: **10 seconds**).
- **Configurable CLI parameters**: Pass volume and averaging interval via flags, or run with defaults.
- **Zero external dependencies**: Built with standard C11 and macOS `AudioToolbox`.

## Build & Run

```sh
make
./cpu-sound
```

### Options

```text
-v, --volume <level>     Output volume from 0.0 to 1.0, or 0% to 100% (default: 0.5)
-i, --interval <seconds> CPU usage averaging window in seconds (default: 10.0)
-q, --quiet              Disable live terminal status output
-h, --help               Show help message and exit
```

Examples:

```sh
./cpu-sound --volume 0.3 --interval 5
./cpu-sound -v 75% -i 15
```

Press `Ctrl+C` to stop.

## Tests

```sh
make test
```
