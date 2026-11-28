# cpu-sound

A lightweight macOS terminal app that synthesizes and layers continuous engine, CPU fan, or 5-speed automatic geared vehicle sounds driven by your system's CPU usage.

## Features

- **Sound profiles** (playable individually or layered together with separate volumes):
  - `fan` (default): Continuous CPU cooling fan airflow whoosh and subtle 7-blade passing hum sweeping 1200–5600 RPM.
  - `cvt`: Continuous CVT-style combustion engine purr sweeping 800–6500 RPM with no gear shifts.
  - `geared`: 5-speed automatic transmission vehicle (`G1`–`G5`). Slow CPU increases trigger relaxed, early upshifts, while sudden CPU spikes trigger kickdown downshifts and high-RPM shifts.
  - `car` / `geared+fan` / `geared-fan`: Combined alias playing `geared` at the configured/default volume and `fan` at half that volume.
- **Sliding-window CPU averaging**: Samples host CPU load via macOS Mach APIs and averages it over a configurable time window (default: **10 seconds**).
- **Thermal pressure alarm**: Monitors macOS thermal pressure (`com.apple.system.thermalpressurelevel`) and plays a warning beep once every 10 seconds whenever thermal pressure is above `Nominal`.
- **Zero external dependencies**: Built with standard C11 and macOS `AudioToolbox`.

## Build & Run

```sh
make
./cpu-sound
```

### Options

```text
-p, --profile <spec>     Sound profile: cvt, fan, geared, car, geared+fan (default: fan)
                         Repeat -p or use commas / :vol to layer sounds
-v, --volume <level>     Volume from 0.0 to 1.0, or 0% to 100% (default: 0.05)
                         Applies to the preceding -p profile or as default
-i, --interval <seconds> CPU usage averaging window in seconds (default: 10.0)
-q, --quiet              Disable live terminal status output
-h, --help               Show help message and exit
```

Examples:

```sh
./cpu-sound --profile geared --volume 0.2
./cpu-sound -p fan:0.1 -p geared:0.25
./cpu-sound -p fan=10%,geared=25%,cvt=5% -i 15
./cpu-sound -p fan -v 0.1 -p geared -v 0.25
```

Press `Ctrl+C` to stop.

## Tests

```sh
make test
```
