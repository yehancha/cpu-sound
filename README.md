# cpu-sound

A lightweight, zero-dependency macOS terminal app written in C11 that turns your Mac's CPU usage into real-time synthesized audio — from a subtle CPU cooling fan to a continuous CVT engine or a 5-speed automatic car.

## Features

- **Real-time audio synthesis (no audio files required)**: Synthesizes sound on the fly at 44.1 kHz via macOS `AudioToolbox` (`AudioQueue`).
- **Multiple sound profiles** (playable solo or layered together with independent volumes):
  - `fan` *(default)*: Continuous CPU cooling fan airflow whoosh with subtle 7-blade passing hum (`1200–5600 RPM`, starts at `20%` CPU by default).
  - `cvt`: Continuous CVT-style 4-cylinder engine purr with no gear shifts (`800–7000 RPM`, starts at `0%` CPU by default).
  - `geared`: 5-speed automatic transmission (`G1`–`G5`, `800–7000 RPM`, starts at `0%` CPU by default). Gradual CPU increases produce relaxed, early upshifts, while sudden CPU spikes trigger kickdown downshifts and high-RPM shifts.
  - `car` *(alias for `geared+fan` / `geared-fan`)*: Layers `geared` at your chosen/default volume with `fan` at 0.25x that volume.
- **Sliding-window CPU averaging**: Samples host CPU ticks every 100 ms via macOS Mach APIs (`host_processor_info`) and averages over a configurable time window (default: **10 seconds**).
- **Thermal pressure alarm**: Monitors macOS thermal pressure (`com.apple.system.thermalpressurelevel`). Whenever thermal pressure rises above `Nominal`, it displays `[ALARM]` and plays a short warning beep once every 10 seconds (if volume > `0`).
- **Live in-place terminal HUD**: Displays instantaneous CPU %, averaged CPU %, load bar, active profile RPM/gear, and thermal status on a self-updating line.

## Requirements

- **macOS** (uses `AudioToolbox`, `CoreFoundation`, Mach `host_processor_info`, and Darwin `notify`)
- **Xcode Command Line Tools** (`clang` and `make`)

Install Command Line Tools if needed:

```sh
xcode-select --install
```

## Build & Run

```sh
git clone https://github.com/yehancha/cpu-sound.git
cd cpu-sound
make
./cpu-sound
```

Press `Ctrl+C` to stop cleanly.

## Usage

```text
Usage: ./cpu-sound [OPTIONS]

Options:
  -p, --profile <spec>     Sound profile: cvt, fan, geared, car, geared+fan (default: fan)
                           car / geared+fan / geared-fan plays geared at vol and fan at 0.25x vol
                           Repeat -p or use commas / :vol to layer sounds,
                           e.g. -p fan:0.1 -p geared:0.2 or -p fan -v 0.1 -p geared -v 0.2
  -v, --volume <level>     Volume from 0.0 to 1.0, or 0% to 100% (default: 0.05)
                           Applies to the preceding -p profile or as default
  -t, --threshold <pct>    Lower CPU % acting as 0% (scales [pct, 100%] -> [0, 100%])
                           (default: 20% for fan, 0% for others)
                           Applies to the preceding -p profile or as default
  -i, --interval <seconds> CPU usage averaging window in seconds, (0, 3600]
                           (default: 10.0)
      --no-adaptive        Disable thermal adaptive transmission for geared profile
  -q, --quiet              Disable live terminal status output
  -h, --help               Show this help message and exit
```

### Examples

```sh
# Default: gentle CPU fan sound at 5% volume, 10s CPU averaging window
./cpu-sound

# 5-speed automatic car + subtle fan layer
./cpu-sound -p car -v 0.15

# Fast-reacting 2-second window with geared engine (great for experimenting)
./cpu-sound -p geared -v 0.15 -i 2

# Continuous CVT engine at 20% volume
./cpu-sound -p cvt -v 20%

# Layer multiple profiles with separate volumes (up to 8 tracks)
./cpu-sound -p fan:0.05 -p geared:0.15
./cpu-sound -p fan=5%,geared=15%,cvt=5% -i 15
./cpu-sound -p fan -v 0.05 -p geared -v 0.15

# Silent status output (audio only)
./cpu-sound -p car -q
```

### Example Terminal Output

Single profile:

```text
CPU Sound (CPU Fan @ 5%) | Avg: 10.0s | Press Ctrl+C to stop
CPU: 18.4% | Avg(10s): 16.2% | [###-------------] | 1860 RPM | Therm:Nominal
```

Combined `car` / multi-profile:

```text
CPU Sound (Geared 5AT @ 15% + CPU Fan @ 8%) | Avg: 10.0s | Press Ctrl+C to stop
CPU: 42.0% | Avg(10s): 31.5% | [#####-----------] | Geared:G3/3140 | Fan:2620 | Therm:Nominal
```

## Project Structure

- `src/main.c` — Event loop, signal handling, and live terminal HUD
- `src/cli.c` / `src/cli.h` — CLI flag parsing, multi-profile track specs, and `car` / `geared+fan` aliases
- `src/cpu_monitor.c` / `src/cpu_monitor.h` — Mach `host_processor_info` sampling and sliding-window average
- `src/engine_synth.c` / `src/engine_synth.h` — DSP synthesis (`fan`, `cvt`, `geared`), multi-track `EngineMixer`, and thermal beep overlay
- `src/audio_output.c` / `src/audio_output.h` — Lock-free CoreAudio `AudioQueue` output wrapper
- `src/thermal_monitor.c` / `src/thermal_monitor.h` — macOS thermal pressure monitoring and 10-second alarm scheduler
- `tests/test_cpu_sound.c` — Unit tests for CPU averaging, synthesis, 5-speed shifting, CLI parsing, mixer, and thermal alarm

## Tests & Cleanup

```sh
make test
make clean
```
