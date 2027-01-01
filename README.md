<img src="assets/icon.svg" width="112" height="112" alt="bloodrgb icon">

# bloodrgb

A SignalRGB alternative written in **Blood** (https://github.com/anomalyco/blood, v0.0.28).

- **SignalRGB JS plugin compatibility** — loads plugins from
  [`signalrgb/signal-plugins`](https://gitlab.com/signalrgb/signal-plugins) and any other SignalRGB plugin folder
  (`.js` with `export function Name()/VendorId()/ProductId()/Validate()/...`) on **QuickJS-ng 0.19**, with a
  SignalRGB-shaped `device` host object.
- **Native Blood plugin system** — plugins written in Blood, built as `.dll` with `blood build --emit cdylib`,
  loaded through a C ABI (`bloodrgb_native_*`). Native plugins skip the JS layer and are faster by default.
- **Native effects** — solid/rainbow/wave/breathing/gradient/ambience/audio canvases rendered in Blood,
  plus freeRGB-style `colorcycle`, `radial`, `scanner`, `twinkle` and `audio_spectrum` (live 8-band
  Goertzel spectrum bars) — sampled by `device.color(x, y)`.
- **Network LEDs** — native LIFX, Yeelight, E1.31 (sACN), DDP and WLED controllers driven directly from
  Blood (Devices page or `netleds` CLI; `%LOCALAPPDATA%/bloodrgb/network.json`; explicit private/loopback addresses only).
- **Native Gigabyte RGB Fusion 2 USB** — motherboard ARGB headers for `048d:5711` (IT5711, 6 channels,
  the controller on this PC's X870 board), `048d:5702/8297/8950` and `0414:a100` via HID feature reports
  (`fusion2-info` / `fusion2-run`).
- **Windows HID backend** — SetupAPI enumeration + HidD/WriteFile I/O. Plus serial COM ports, system info
  and process helpers, and an SMBus API surface (unavailable without a kernel driver).
- **Layouts, settings, playlists** — SignalRGB-style device layout over a global canvas, a settings store
  (`%LOCALAPPDATA%/bloodrgb/settings.json`), playlist helpers, `set-effect`.
- **Macros** — SignalRGB Macroscripts Actions/Inputs evaluated on QuickJS (`system.action` URL routing,
  foreground/idle probes).
- **Native UI** — open `bloodrgb.exe` for a `pkg/ui` window laid out like SignalRGB: Library, Lighting,
  Devices, Macros, Monitoring, LCD and Settings, with a player bar along the bottom. It plays on every matched
  device at once, plus the network lights, Fusion 2 headers and Windows Dynamic Lighting devices you switch on.
- **Runs in the background** — closing the window keeps the lighting going from the tray icon (Show / Exit),
  and Settings has a "start with Windows" switch.

Feature coverage and gaps: see [PARITY.md](./PARITY.md).

## Device support

| Status | Devices |
| --- | --- |
| Tested on real hardware, with a video | none yet |
| Simulated tests only | everything else: SignalRGB plugins, network lights, Fusion 2 headers, Dynamic Lighting, memory and graphics cards |

The Devices page says "tested" or "not tested yet" for each device. If you own one, please
[tell us how it does](https://github.com/dvaJi/bloodrgb/issues/new?template=hardware-report.yml), working or not.

## Safety

- **At your own risk.** bloodrgb comes without any warranty and most of it was never tried on real hardware.
- Close other RGB programs first. bloodrgb warns about the ones it knows but does not close them.
- A device without a matching plugin is never written to. There are no firmware updates and no fan control.
- Writes to memory data, memory write protection, DDR5 power controllers and monitor identity are blocked for
  every JavaScript plugin.
- If bloodrgb does not get through its first three minutes twice in a row, it starts without touching any
  hardware until you allow it again.
- Plugins are programs. JavaScript plugins only reach what bloodrgb gives them; native (`.dll`) plugins can do
  anything you can, and none of these limits hold for them. Only add plugins you trust.

## Contributing

See [CONTRIBUTING.md](./CONTRIBUTING.md), including how to prove a hardware test.

## Build & test

```bat
blood check
blood test
blood build bloodrgb.main -o bloodrgb.exe
```

(`blood` here is Blood 0.0.28; requires clang 19+ / lld-link / MSVC Build Tools on Windows.)

GitHub runs the same check, tests and build for every pull request and every push to `main`
(`.github/workflows/ci.yml`), and keeps the packed zip for 14 days.

To release: raise the version in `package.blood` and `mcp.blood`, add `changelog/<version>.md`, merge to `main`,
then run the **Release** workflow. `check` tries everything without publishing; `stable` publishes `v<version>`.

## Usage

**Coming from SignalRGB?** When it is installed, bloodrgb offers to bring your setup over: its plugins, its effects
with their settings, where your devices are on the canvas, the LEDs on each motherboard header, and the brightness.
Plugins and effects are used from SignalRGB's folder, so keep it installed, but close it while bloodrgb plays. Effects
that react to sound hear what the PC is playing, not the microphone. Effects that need SignalRGB's screen or sensor
data are left out. "Import from SignalRGB" in Settings > Folders asks again.

Open `bloodrgb.exe`. Plugins are not included: choose the folder that holds yours in Settings > Folders >
"Add folder", or put them in a `plugins` folder next to the program or in `%LOCALAPPDATA%\bloodrgb\plugins`.

- **Devices** lists what was found, with a switch for each one. Network lights are added there by name and
  address, and tried again by themselves when they stop answering. Fusion 2 headers and Dynamic Lighting devices
  stay untouched until you set them up or switch them on. Memory with several sticks gets a switch for each.
- **Lighting** changes the colors of an effect, or the settings an `.html` effect brings, and places devices on
  the canvas. Layouts can be saved by name.
- **LCD** chooses what a device's screen shows: the lighting, a clock, the GPU temperature (NVIDIA only)
  or an `.html` page.
  This was only tried on simulated screens so far.
- **Library** has the built-in effects, your presets, SignalRGB `.html` effects ("Add effect") and the playlist.
- **Macros** joins a trigger script to an action script, with their options. Bindings run while bloodrgb is open
  or in the tray. Actions can also switch playlists, saved layouts, pages and LCD profiles.
- Closing the window hides it to the tray. Exit from the tray icon's menu, or turn "keep running when closed"
  off in Settings. Opening the program again shows the running window.
- "Start with Windows" (off by default) starts it in the tray and resumes the lighting if it was playing.

Everything is also available as commands. `bloodrgb.exe` is a windowed program, so a terminal does not wait for
it: pipe the output (`bloodrgb devices | more`) or, in `cmd`, use `start /wait bloodrgb devices` when that matters.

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
bloodrgb run --plugin "SteelSeries Rival 650" --dir <plugins dir> --effect "solid:#00ff00" --frames 30 --fps 30 --sim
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

## SignalRGB JS host (QuickJS)

`vendor/quickjs/` holds QuickJS-ng (MIT). `vendor/rjs_host.c` + `qjs.blood` provide:

- ES-module evaluation (`export function ...`), descriptor (`describe`), `Validate`, `Initialize`/`Render`/`Shutdown`.
- `@SignalRGB/*` C-module imports: `Errors`, `DeviceDiscovery`, `lcd`, `permissions`, `systeminfo`, `serial`
  (minimal implementations bound as `default` + named exports; unknown `@SignalRGB/*` gets an empty module).
- `ControllableParameters()` defaults applied as globals with type coercion (number/hue → Number, boolean → bool);
  `rjs_set_param` also calls the export `on<property>Changed(value)` when present (e.g. `ondpi1Changed`).
- `device` host API: color, write, send_report, read, get_report, pause, set_endpoint, getLastReadSize,
  productId, vendorId, createColorArray, clearReadBuffer; channels (`addChannel`, `channel(id)` with
  `ledCount`/`getColors`/`getComponentNames`/`SetLedLimit`…), subdevices (`createSubdevice`, `setSubdevice*`,
  `subdeviceColor`, `removeSubdevice`), fan control (`createFanControl`, `setRPM`, `getNormalizedFanlevel`),
  `addFeature`, `notify`/`denotify`, `addMessage`/`removeMessage`, `addProperty`/`getProperty`,
  `getHidInfo` (64/64/64), `device.__state()` introspection; `hexToRgb`, `console`, `battery`, `service`, `bus`.

Verified: 355 of 475 plugins from `signalrgb/signal-plugins` load in a full scan (<1 s); a few are refused by
QuickJS for their own syntax errors (top-level `return`, invalid UTF-8). `testdata/` has one sample plugin.

## Native Blood plugin ABI (cdylib)

```c
uint32_t bloodrgb_native_abi(void);                              // must return 1
int32_t  bloodrgb_native_info(char *out, size_t cap);            // JSON descriptor, returns length
int32_t  bloodrgb_native_validate(int32_t iface, int32_t usage, int32_t usage_page);
uint64_t bloodrgb_native_open(const uint8_t *path, size_t len);  // device path bytes → handle
int32_t  bloodrgb_native_render(uint64_t handle, const uint8_t *rgb, size_t len, int32_t w, int32_t h);
int32_t  bloodrgb_native_shutdown(uint64_t handle);
```

In Blood: `@export("bloodrgb_native_info") pub fn info(mut out: [u8]) -> i32`, state in `std.hot` box handles,
device I/O via its own `hid_*` extern service. Host side: `vendor/native_host.c` + `native.blood`.
Native plugin DLLs are kept loaded for the process lifetime (FreeLibrary after hot-box use crashes the
Blood cdylib teardown); the OS unloads them at exit.

## Layout

| File | Role |
|---|---|
| `main.blood` | CLI (`devices`, `usb-devices`, `tray`, `plugins`, `scan`, `mcp`, `mcp-config`, `mcp-install`, `html-effect`, `service-discover`, `service-run`, `mdns-browse`, `nvbus-devices`, `bus`, `bus-read`, `bus-quick`, `smbus-scan`, `smbus-run`, `gpu-bus-scan`, `gpu-bus-run`, `dl-devices`, `dl-run`, `dl-set`, `dl-enable`, `inspect`, `sysinfo`, `sysinfo-json`, `sensors`, `screens`, `audio`, `components`, `presets`, `lcd-profiles`, `playlist-tick`, `playlist-run`, `powerplan`, `serial`, `serial-devices`, `set-effect`, `macros`, `macro-run`, `macro-apply`, `macro-bind` (INPUT ACTION [OPTIONS_JSON]), `macro-unbind`, `macro-bindings`, `macro-daemon`, `macro-event`, `macro-event-json`, `macro-key`, `macro-keys`, `macro-pressed`, `macro-title`, `macro-mouse`, `macro-lcd-button`, `macro-lcd-dial`, `audio-probe`, `audio-watch`, `power-probe`, `power-watch`, `input-state`, `input-poll`, `ui`, `run` with `--effect ambience[:monitor]` / `html:<path>` and `--kill-conflicts`, `run-all` multi-device) |
| `types.blood` | JSON structs (`PluginInfo`, `HidDevice`, `PluginEntry`, `Effect`, `Canvas`) |
| `qjs.blood` | QuickJS host FFI service (`Qjs`) + wrappers, incl. serial port-matching hooks `qjs_serial_choose`/`qjs_serial_set_ports_json`/`qjs_serial_state_json` |
| `hid.blood` | Windows HID FFI service (`Hid`) + `list_devices()` |
| `native.blood` | Native Blood plugin loader (`Native` service) |
| `plugins.blood` | Plugin directory scanning (`.js` + `.dll`) |
| `engine.blood` | VID/PID matching, `run_js`, `run_native`, `run_js_layout`, `run_native_layout`, `qjs_bind_device` (`usb:` raw / `both:<hid>\|<raw>` hybrid binding), `audio_scale_canvas`, `audio_spectrum_canvas` (8-band bars) |
| `effects.blood` | Effect parsing + canvas rendering (solid, rainbow, wave, breathing, gradient, ambience, audio, colorcycle, radial, scanner, twinkle, audio_spectrum) |
| `netleds.blood` | Network LED protocols: LIFX SetColor/SetPower, Yeelight JSON lines, DDP packets, E1.31 universe packets, WLED info fetch/parse; `NetLedDevice`/`NetLedStore` (`network.json`) validation + `netled_run` |
| `gigabyte.blood` | Native Gigabyte RGB Fusion 2 USB: channel tables, 0x60/0x61 calibration parsing, 19-LED direct packets, length classes, mode mask, `fusion2_probe_all`, `fusion2_run` |
| `layout.blood` | `LayoutEntry`/`Layout`, `transform_canvas`, `global_canvas`, `default_entry` |
| `config.blood` | `Settings` (`%LOCALAPPDATA%/bloodrgb/settings.json`, incl. `brightness`, `onboarding_done`), `load/save_settings_at`, `config_dir` |
| `playlist.blood` | `Playlist`/`PlayItem`, `next_item`/`prev_item`/`item_at`, playback state (`PlaybackState`, `start_playback`, `advance_playback`, `next_playback`/`prev_playback`, `current_playback`), `shuffle_order` |
| `presets.blood` | Named effect presets + 32-entry history ring (`PresetStore`, `load/save_presets_at`, `upsert_preset`, `find_preset`, `remove_preset`, `history_push/prev/next/current`) |
| `app.blood` | `Desktop` service: console output for commands, start with Windows (`autostart_*`), one running window (`app_claim`), default plugin folders |
| `tray.blood` | Windows tray icon (`Tray`): `tray_start`, `tray_set_tip`, `tray_poll_event`, `tray_hint`, `tray_stop`, event constants |
| `rawusb.blood` | WinUSB raw-USB transport (`RawUsb`): `usb_list`, `usb_open`/`usb_close`, `usb_control_transfer`, `usb_bulk_transfer`; `UsbDevice` |
| `serial.blood` | COM port list, `serial_open_ex` framing, `serial_port_info` (`SerialPortInfo`, SetupAPI VID/PID), read/write/close (`Serial`) |
| `sysinfo.blood` | `SysInfo`, `process_names`, `process_running`, `kill_processes` (`Sys`) |
| `bus.blood` | SMBus API surface (reported unavailable in user mode) |
| `macros.blood` | Macroscripts `list_actions`/`list_inputs`/`execute_action`, `parse_action_url`, probes (`Macro`) |
| `ui.blood` | Window state, messages and playback of `bloodrgb ui`: effects and colors, brightness, presets, playlist, layout, params, macros, LCD profiles and their persistence; playback keeps one plugin open per device (`ui_live_frame`), "send one frame" is a one-shot (`ui_dispatch`, `ui_apply`, `ui_send_once`, `ui_main`) |
| `hardware.blood` | Tested devices, the proof colours of a hardware test, known RGB programs, starting without hardware after failed starts |
| `outputs.blood` | Background thread of the window (`outputs_work`; `outputs_retry` watches for lost network lights) that sends the canvas to network lights, Fusion 2 headers and Dynamic Lighting devices, and samples audio for the effects that need it |
| `ui_view.blood` | Window drawing (`ui_draw`), laid out like SignalRGB and styled like blood-lang.org (OpenMono, red ink stamps, underlined tabs, hatched bars): sidebar (Library, Lighting, Devices, Macros, Monitoring, LCD, Settings), bottom player bar with brightness, effect cards, live canvas with draggable devices, color cards, Settings and first-run dialogs |
| `providers.blood` | Hardware providers (`Providers`): `gpu_names`, `temperatures`, `fan_rpms`, `motherboard` (DXGI/NVAPI/SMBIOS) |
| `macro_daemon.blood` | Macro bindings store (`macros.json`) + bounded daemon: `load/save_bindings_at`, `upsert_binding`, `upsert_binding_opts`, `remove_binding`, `binding_matches`, `apply_events`, `partition_bindings`, `daemon_tick`, `run_daemon` (poll inputs + key stream + synthesized app events + audio/ resume probes), `persist_effect_if_changed` |
| `macro_events.blood` | Event-driven macro inputs: event JSON builders (Effect/Layout/LCD/Audio/Process/Foreground/Idle/Lock/Sleep/Resume/Logoff, mouse click + LCD button/dial), `KeyStream`/`key_events_diff`, `resolve_input_path`, `fire_application_event`, `fire_key_events`, `fire_mouse_events`, `fire_lcd_events`, `mouse_clicked_json` (display name + buttonCode)/`mouse_button_name`/`mouse_json_from_spec`/`mouse_code_for_poll`/`input_event_to_mouse_json`, `word_typed_binding_fires` |
| `os_events.blood` | OS probes (`OsEvents`): WASAPI `audio_playing` + 1 s `AudioDebounce`, wall/unbiased clocks + `PowerTracker` resume-jump, `fire_audio_event`/`fire_resume_event`; real hooks (`hooks_start/running/stop`, `os_hook_event`, `hook_test_post`, `fire_os_hook_event`) |
| `html_effect.blood` | HTML effect format: `parse_html_effect`, props JSON, `HtmlFx` host (`html_effect_open/frame/set_prop/error`; canvas-2D depth: gradients, GDI+ text, paths/stroke, drawImage, getImageData), `run_js_html` |
| `fonts.blood` | `Fonts` service wrapper: OpenMono and Anton, compiled into the program and written to `%LOCALAPPDATA%\bloodrgb\fonts` at start for the UI host (`font_file`) |
| `splash.blood` | `Splash` service wrapper: animated Win32 GDI splash before the main window (`splash_show`, `splash_enabled`) |
| `dynamic_lighting.blood` | Windows Dynamic Lighting LampArray backend (`WinRtLights`, `LampDevice`, `wdl_devices/set_colors/set_color/enabled/set_enabled/set_canvas`) |
| `services_net.blood` | Network service plugins: `ServiceController`, `discover_service_controllers`, `discover_network_mdns`, `run_network_plugin` (WLED/WLC over UDP) |
| `signalrgb.blood` | Reads an installed SignalRGB: `signal_home`, `signal_setup` (registry), `signal_effects`, `signal_follow_settings` (new folder after an update) |
| `smbus.blood` | SMBus plugin host integration: `is_smbus_plugin`, `plugin_scan_addresses[_raw]` (calls plugin `Scan(bus)`), `run_js_smbus` (bound-address canvas render), `smbus_identity_label` |
| `gpubus.blood` | GPU FreeAddressBus plugin host: `is_gpu_plugin`, `plugin_scan_addresses_gpu`, `plugin_scan_gpu_bindings`, `plugin_first_gpu_binding`, `run_js_gpubus` (NVIDIA GPU port via private NvAPI I2CReadEx/WriteEx), `GpuBusBinding` |
| `nvbus.blood` | NVIDIA NVAPI transport (`NvBus`: identities, `nvbus_gpus`, `nvbus_read/write` GPU-port via private `NvAPI_I2CReadEx/WriteEx`, `nvbus_read_gpu/write_gpu` explicit port/speed, `_ex` DDC variants, `nvbus_selftest`; dynamic nvapi64.dll) |
| `mdns.blood` | mDNS/DNS-SD: `Mdns` service (`mdns_parse_response`/`mdns_browse`/`mdns_resolve`), `MdnsRecord`/`MdnsService`/`MdnsResult`, `mdns_parse`, `mdns_browse`, `mdns_discover_wled`, `mdns_resolve_ip` |
| `lcd_faces.blood` | What an LCD shows: `lcd_face_open`/`lcd_face_frame` (clock, GPU temperature, `.html` page), sizes and turns |
| `lcd_profiles.blood` | LCD profile store (`lcd_profiles.json`): `LcdProfile`, `load/save_lcd_profiles_at`, `upsert_lcd_profile`, `find_lcd_profile`, `remove_lcd_profile`, `set_active_lcd_profile` |
| `capture.blood` | screen capture (GDI sample) + audio level and 8-band Goertzel spectrum probes (`Capture`); ambience effect helpers |
| `macro_runtime.blood` | input runtime (snapshot/diff events, key/mouse/idle/lock probes) + `ActionState`/`apply_route`/`run_macro_action` |
| `components.blood` | `Components/**/*.json` loader (`ComponentDef`, `ComponentEntry`, `load_components`) |
| `mcp.blood` | Streamable-HTTP MCP server on `/mcp` (default port 16037): tools `devices`/`plugins`/`effect`/`app`/`read`/`sensors`/`presets`, SSE GET pull pump (keepalives + `notifications/message` pushes), `run_mcp`, `claude_desktop_config_json`, `merge_mcp_config`/`install_mcp_config` |
| `tests.blood`, `io_tests.blood`, `layout_tests.blood`, `macros_tests.blood`, `host_ext_tests.blood`, `ui_tests.blood`, `hid_device_tests.blood`, `effect_sound_tests.blood`, `signalrgb_tests.blood`, `lcd_faces_tests.blood`, `capture_tests.blood`, `services_tests.blood`, `macro_runtime_tests.blood`, `mcp_tests.blood`, `components_tests.blood`, `engine_ext_tests.blood`, `playlist_presets_tests.blood`, `providers_tests.blood`, `macro_daemon_tests.blood`, `lcd_profiles_tests.blood`, `macro_events_tests.blood`, `audio_effect_tests.blood`, `serial_tests.blood`, `os_events_tests.blood`, `rawusb_tests.blood`, `tray_tests.blood`, `html_effect_tests.blood`, `hybrid_tests.blood`, `splash_tests.blood`, `dynamic_lighting_tests.blood`, `services_net_tests.blood`, `serial_match_tests.blood`, `mdns_tests.blood`, `pawnio_bus_tests.blood`, `nvbus_tests.blood`, `smbus_tests.blood`, `gpubus_tests.blood`, `fonts_tests.blood`, `effects_free_tests.blood`, `gigabyte_tests.blood`, `netleds_tests.blood`, `app_tests.blood`, `ui_lights_tests.blood`, `hardware_tests.blood` | 435 tests |
| `assets/` | The icon: `icon.svg` / `icon.png`, `icon-small.svg` (20-32 px) and `icon-16.svg` without the tile, and `bloodrgb.ico` made from the three (exe, window and tray icon) |
| `vendor/*.c` | `rjs_host.c` (QuickJS host + service/UDP/WinHTTP XHR + real HID info/endpoints + `@SignalRGB/*` modules with real SMBIOS data + relative `./x.js` module loading), `hid_win.c` (enumeration, I/O, caps), `native_host.c`, `image_enc.c` (JPEG/BMP for LCDs), `serial_win.c` (COM open_ex framing + port info) / `serial_win.h`, `rawusb_win.c`/`rawusb_win.h` (WinUSB enumeration + control/bulk transfers), `tray_win.c` (Shell_NotifyIcon tray), `app_win.c` (console, autostart, single window), `html_effect_win.c` (QuickJS HTML-effect canvas host), `splash_win.c` (animated GDI splash window), `fonts_win.c` (embeds `vendor/fonts/*.ttf`, both under the SIL Open Font License, see `vendor/fonts/*-OFL.txt`), `winrt_lights_win.c` (WinRT Dynamic Lighting LampArray), `mdns_win.c` (mDNS browse + DNS response parser), `nvbus_win.c` (NVAPI GPU PCI identity + public DDC I2C + private `NvAPI_I2CReadEx`/`I2CWriteEx` GPU-port transport with port/speed control), `bus_win.c` (PawnIO-backed SMBus backend), `sys_win.c`, `bus_win.c`, `macro_win.c` (Action/Input metadata + onApplication/onKey/onMouse/onLcdInput host + key names/send), `os_events_win.c` (WASAPI peak meter + interrupt clocks + OS notification hook window), `capture_win.c`, `providers_win.c` (DXGI/NVAPI/SMBIOS motherboard/BIOS/RAM) |
| `testdata/` | Sample SignalRGB plugins + macroscripts + `gpubus/` synthetic GPU-bus plugins for tests |

Dependencies: `ui` + `ui.app` (FFI allowed), `mcp`, `mcp.http`, `http` (capability-gated via grants) — all `source: .Blood`, locked in `package.lock` (20 deps).
