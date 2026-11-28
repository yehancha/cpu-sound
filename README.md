# cpu-sound

A lightweight macOS terminal app that synthesizes a continuous engine, CPU fan, or 5-speed automatic geared vehicle sound driven by your system's CPU usage.

## Features

- **Sound profiles**:
  - `fan` (default): Continuous CPU cooling fan airflow whoosh and subtle 7-blade passing hum sweeping 1200–5600 RPM.
  - `cvt`: Continuous CVT-style combustion engine purr sweeping 800–6500 RPM with no gear shifts.
  - `geared`: 5-speed automatic transmission vehicle (`G1`–`G5`). Slow CPU increases trigger relaxed, early upshifts, while sudden CPU spikes trigger kickdown downshifts and high-RPM shifts.
- **Sliding-window CPU averaging**: Samples host CPU load via macOS Mach APIs and averages it over a configurable time window (default: **60 seconds**).
- **Thermal pressure alarm**: Monitors macOS thermal pressure (`com.apple.system.thermalpressurelevel`) and plays a warning beep once every 10 seconds whenever thermal pressure is above `Nominal`.
- **Configurable CLI parameters**: Pass profile, volume (default: **0.1**), and averaging interval via flags, or run with defaults.
- **Zero external dependencies**: Built with standard C11 and macOS `AudioToolbox`.

## Build & Run

```sh
make
./cpu-sound
```

### Options

```text
-p, --profile <name>     Sound profile: cvt, fan, geared (default: fan)
-v, --volume <level>     Output volume from 0.0 to 1.0, or 0% to 100% (default: 0.1)
-i, --interval <seconds> CPU usage averaging window in seconds (default: 60.0)
-q, --quiet              Disable live terminal status output
-h, --help               Show help message and exit
```

Examples:

```sh
./cpu-sound --profile geared
./cpu-sound --profile fan --volume 0.25 --interval 10
./cpu-sound -p geared -v 30% -i 5
```

Press `Ctrl+C` to stop.

## Tests

```sh
make test
```
