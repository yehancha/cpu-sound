# cpu-sound

A lightweight, zero-dependency macOS terminal app written in C11 that turns your Mac's CPU usage and temperature into real-time synthesized audio — from a subtle CPU cooling fan to a continuous CVT engine or a 5-speed automatic car.

## Features

- **Real-time audio synthesis (no audio files required)**: Synthesizes sound on the fly at 44.1 kHz via macOS `AudioToolbox` (`AudioQueue`).
- **Multiple sound profiles** (playable solo or layered together with independent volumes):
  - `ev` *(default)*: Continuous CPU cooling fan airflow whoosh with subtle 7-blade passing hum (`1200–5600 RPM`, starts at `20%` CPU by default).
  - `cvt`: Continuous CVT-style 4-cylinder engine purr with no gear shifts (`800–7000 RPM`, starts at `0%` CPU by default).
  - `geared`: 5-speed automatic transmission (`G1`–`G5`, `800–7000 RPM`, starts at `0%` CPU by default). Gradual CPU increases produce relaxed, early upshifts, while sudden CPU spikes trigger kickdown downshifts and high-RPM shifts.
  - `fan`: Same airflow sound as `ev`, but driven by **CPU temperature** instead of usage. Silent at or below `50°C` by default, ramping to full speed (`5600 RPM`) at `100°C`. Temperature uses the same averaged CPU die reading shown in `Therm` (10x the `-i` window). If no sensor reading is available, it falls back to an estimate from averaged CPU load (`38°C` idle → `103°C` at 100%, ~22 s to heat / ~35 s to cool), raised to a floor when macOS reports thermal pressure (`Moderate` 70°C, `Heavy` 85°C, `Trapping`/`Sleeping` 95°C, other elevated 65°C). Estimated readings are marked with `~` in the HUD.
  - `car` *(alias for `geared+ev` / `geared-ev`)*: Layers `geared` at your chosen/default volume with `ev` at 0.25x that volume.
  - `hybrid`: Mimics a hybrid vehicle by layering `ev` at your chosen/default volume with `cvt` at 0.5x that volume. `ev` follows your CPU threshold (default `20%`), while `cvt` starts at `1500 RPM` and kicks in at high CPU demand (`ev_thresh + (100 - ev_thresh) / 2`, default `60%`, up to `7000 RPM` at `100%` CPU) **or** when CPU temperature rises above `50°C` (ramping up to a `3500 RPM` cap at `80°C`, using `max(cpu_rpm, temp_rpm)`).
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
  -p, --profile <spec>     Sound profile: cvt, ev, geared, fan, car, geared+ev, hybrid (default: ev)
                           fan sounds like ev but follows CPU temperature instead of usage
                           car / geared+ev / geared-ev plays geared at vol and ev at 0.25x vol
                           hybrid plays ev at vol and cvt at 0.5x vol (higher CPU or 50-80C)
                           Repeat -p or use commas / :vol to layer sounds,
                           e.g. -p ev:0.1 -p geared:0.2 or -p ev -v 0.1 -p geared -v 0.2
  -v, --volume <level>     Volume from 0.0 to 1.0, or 0% to 100% (default: 0.05)
                           Applies to the preceding -p profile or as default
  -t, --threshold <pct>    Lower CPU % acting as 0% (scales [pct, 100%] -> [0, 100%])
                           (default: 20% for ev, 0% for others)
                           For fan: lower CPU temp in C, e.g. 60 or 60C (scales [t, 100C] -> [0, 100%])
                           (default: 50C)
                           Applies to the preceding -p profile, or as default for CPU profiles
  -i, --interval <seconds> CPU usage averaging window in seconds, (0, 3600]
                           (default: 10.0)
      --no-adaptive        Disable thermal adaptive transmission for geared profile
  -q, --quiet              Disable live terminal status output
  -h, --help               Show this help message and exit
```

### Examples

```sh
# Default: gentle EV sound at 5% volume, 10s CPU averaging window
./cpu-sound

# 5-speed automatic car + subtle EV layer
./cpu-sound -p car -v 0.15

# Fast-reacting 2-second window with geared engine (great for experimenting)
./cpu-sound -p geared -v 0.15 -i 2

# Continuous CVT engine at 20% volume
./cpu-sound -p cvt -v 20%

# Layer multiple profiles with separate volumes (up to 8 tracks)
./cpu-sound -p ev:0.05 -p geared:0.15
./cpu-sound -p ev=5%,geared=15%,cvt=5% -i 15
./cpu-sound -p ev -v 0.05 -p geared -v 0.15

# Temperature-driven fan (starts at 50C by default, or at 60C here)
./cpu-sound -p fan
./cpu-sound -p fan -t 60C

# Fan on CPU temperature layered with the CPU-usage geared engine
./cpu-sound -p fan:0.05 -p geared:0.15

# Silent status output (audio only)
./cpu-sound -p car -q
```

### Threshold units

`-t` means CPU % for `ev`, `cvt` and `geared`, and °C for `fan`. A bare number is read in the profile's own unit; a `%` suffix is only accepted for CPU profiles and a `C` suffix only for `fan`. A `-t` given before any `-p` sets the default for CPU profiles only — `fan` keeps its `50°C` default unless it has its own `-t`.

### Example Terminal Output

Single profile:

```text
CPU Sound (EV @ 5%) | Avg: 10.0s | Press Ctrl+C to stop
CPU: 18.4% | Avg(10s): 16.2% | [###-------------] | 1860 RPM | Therm:Nominal
```

Fan profile (`~` before the temperature means it is estimated because no sensor reading was available):

```text
CPU Sound (CPU Fan @ 5% [50-100C]) | Avg: 10.0s (Therm: 100.0s) | Press Ctrl+C to stop
CPU: 64.2% | Avg(10s): 58.9% | [#########-------] | 2630 RPM @ 63.4C | Therm:64.1C(avg 63.4C)/Nominal
```

Combined `car` / multi-profile:

```text
CPU Sound (Geared 5AT @ 15% + EV @ 8%) | Avg: 10.0s | Press Ctrl+C to stop
CPU: 42.0% | Avg(10s): 31.5% | [#####-----------] | Geared:G3/3140 | EV:2620 | Therm:Nominal
```

## Project Structure

- `src/main.c` — Event loop, signal handling, and live terminal HUD
- `src/cli.c` / `src/cli.h` — CLI flag parsing, multi-profile track specs, and `car` / `geared+ev` aliases
- `src/cpu_monitor.c` / `src/cpu_monitor.h` — Mach `host_processor_info` sampling and sliding-window average
- `src/engine_synth.c` / `src/engine_synth.h` — DSP synthesis (`ev`, `cvt`, `geared`, `fan`), multi-track `EngineMixer`, and thermal beep overlay
- `src/audio_output.c` / `src/audio_output.h` — Lock-free CoreAudio `AudioQueue` output wrapper
- `src/thermal_monitor.c` / `src/thermal_monitor.h` — macOS thermal pressure monitoring, CPU die temperature sensors, and 10-second alarm scheduler
- `src/fan_temp.c` / `src/fan_temp.h` — Temperature source for the `fan` profile (uses the `ThermalMonitor` average, with CPU-load / thermal-pressure fallback)
- `tests/test_cpu_sound.c` — Unit tests for CPU averaging, synthesis, 5-speed shifting, CLI parsing, mixer, thermal alarm, and fan temperature

## Tests & Cleanup

```sh
make test
make clean
```
