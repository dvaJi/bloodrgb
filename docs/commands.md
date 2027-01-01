# Commands

Everything the window does is also available as commands. `bloodrgb.exe` is a windowed program, so a terminal does not
wait for it: pipe the output (`bloodrgb devices | more`) or, in `cmd`, use `start /wait bloodrgb devices` when that matters.

```bat
bloodrgb devices
bloodrgb plugins --dir <path-to-signal-plugins\Plugins>
bloodrgb scan --dir <path-to-signal-plugins\Plugins>
bloodrgb inspect <plugin.js | plugin.dll>
bloodrgb sysinfo
bloodrgb serial
bloodrgb set-effect "solid:#112233"
bloodrgb macros <Macroscripts dir>
bloodrgb macro-run "<Macroscripts>\Actions\Activate Effect.js"
bloodrgb input-state
bloodrgb ui --dir <plugins dir>
bloodrgb run --plugin "Sample Mouse" --dir testdata --effect "solid:#00ff00" --frames 30 --fps 30 --sim
bloodrgb run --plugin "Bloodrgb Native Demo" --dir <native plugin dir> --effect rainbow --frames 30 --fps 30 --sim
bloodrgb gpu-bus-scan --dir <plugins dir>
bloodrgb gpu-bus-run <gpu plugin.js> 0 0x42 --effect "solid:#112233" --frames 30 --fps 30
bloodrgb netleds add Desk 192.168.1.50 ddp --leds 120
bloodrgb netleds add Lamp 192.168.1.60 lifx
bloodrgb netleds list
bloodrgb netleds probe 192.168.1.50 80
bloodrgb netleds run Desk --effect rainbow --frames 30 --fps 10
bloodrgb fusion2-info
bloodrgb fusion2-run --leds 1 --effect "solid:#000000" --frames 1 --fps 30
```

- `devices` — enumerate HID interfaces (VID:PID, interface, usage_page, usage, product).
- `plugins` — scan dirs for `.js` SignalRGB plugins and `.dll` native Blood plugins, print descriptors.
- `scan` — match plugins to present HID devices by vendor/product id.
- `inspect PATH` — load one plugin and print its descriptor.
- `sysinfo` / `serial` — machine facts (OS/CPU/RAM/host) and COM port enumeration.
- `set-effect SPEC` — saves the default effect in `settings.json`; `run` without `--effect` uses it.
- `macros DIR` / `macro-run FILE` / `input-state` — Macroscripts Actions/Inputs, `system.action` URLs,
  foreground process and idle time.
- `ui [--dir DIR]... [--background]` — opens the window, like starting without a command. `--dir` folders are
  remembered; `--background` starts in the tray and resumes the lighting that was playing.
- `run --plugin NAME ...` — bind the matched HID device (or `--sim` to count writes without hardware),
  call `Initialize`, then `Render` per frame with a canvas effect and the saved layout entry, then `Shutdown`.
  On a real device the plugin writes real HID reports.
- `prove --plugin NAME --code COMMIT` / `proof-code COMMIT` — play or print the colours that prove a hardware test.
- `netleds list|add|remove|probe|run` — manage network LED targets in `network.json`; `run NAME|--all` sends
  DDP/E1.31/LIFX/Yeelight frames (WLED reads `/json/info` then sends DDP).
- `fusion2-info` / `fusion2-run --leds C1,C2,...` — probe Fusion 2 controllers read-only (product, channels,
  calibrated colour orders) or stream frames to the chosen headers (19-LED feature reports, volatile mode
  restore; `--write-lengths` also updates strip length classes).

