# Parity checklist — bloodrgb vs SignalRGB 2.5.86

Reference: SignalRGB public plugin API and plugin corpus (https://gitlab.com/signalrgb/signal-plugins), plus live hardware verification.
Status: `[x]` done · `[~]` partial/stub · `[ ]` missing.
Workstreams round 1 (done): **WS-A** host API · **WS-B** IO/system · **WS-C** canvas/layout/config/effects ·
**WS-D** macros · **WS-E** UI.
Round 2 (done): **WS-F** components/multi-device/param overrides/scan cache · **WS-G** macro input
runtime + action application · **WS-H** MCP server · **WS-I** screen ambience/audio level ·
**WS-J** service registry/UDP/XMLHttpRequest shims · **WS-L** GPU/temp/fan/motherboard providers ·
**WS-M** UI depth (brightness/preview/device render/refresh/persist) · **WS-N** macro bindings + daemon ·
**WS-O** UI settings/layout-editor pages + brightness persistence · **WS-P** MCP SSE/install/sensors/presets ·
**WS-Q** event-driven macro inputs (onApplication/onKey/block.trigger + key stream) · **WS-V** WinUSB
raw-USB transport (rawusb/hybrid plugins) · **WS-W** native HTML effect renderer (done) ·
**WS-Y** OS notification hooks + hybrid dual-handle binding (done) · **WS-Z** Windows Dynamic
Lighting LampArray backend (done) · **WS-AA** network service plugins WLED/WLC (done) ·
**WS-AB** HTML canvas-2D depth: gradients/text/paths (done) · **WS-AC** serial plugin VID/PID port
matching (done) · **WS-AD** mDNS browse/parse for network discovery (done) · **WS-AE** PawnIO SMBus
bus backend + JS `bus` shim (done) · **WS-AF** NVAPI GPU I2C/identity transport (done) · **WS-AG** host
SMBus plugin `Scan(bus)` discovery + bound-bus render in CLI/UI (done) · **WS-AH** NVIDIA GPU
FreeAddressBus host (private NvAPI Ex transport + GPU bus shim/CLI/UI) (done).
Round 3 (done, OpenRGB/freeRGB cross-app review): **WS-AI** OpenRGB SDK interop (dropped) ·
**WS-AJ** native network LEDs LIFX/Yeelight/E1.31/DDP/WLED · **WS-AK** native Gigabyte RGB Fusion 2 USB
mainboard controller · **WS-AL** freeRGB-style effects (colorcycle/radial/scanner/twinkle + 8-band
audio_spectrum).
Cloud features are intentionally out of scope (bloodrgb is 100% free and local-only — see §6).
Everything else is listed for later waves.

## 1. Plugin host (SignalRGB JS compatibility) — WS-A
- [x] ES-module plugins: Name/VendorId/ProductId/Type/Size/LedNames/LedPositions/DefaultPosition/
      DefaultScale/Documentation/ImageUrl/DeviceType/ControllableParameters/has_* flags
- [x] `Validate(endpoint)`, `Initialize()`, `Render()`, `Shutdown()`
- [x] ControllableParameters defaults applied as globals with number/boolean coercion
- [x] `device` core: color, write, send_report, read, get_report, pause, set_endpoint,
      getLastReadSize, productId, vendorId, createColorArray (basic), clearReadBuffer (drains stale input),
      flush, getMotherboardName (SMBIOS product via providers)
- [x] corpus audit: `scan` on ref/signal-plugins loads 466 plugins (0 skip errors, 28 HID devices, 13 matches);
      plugin corpus loads 473/473 `.js` (0 skips, 24 matches); every `device.*` method
      called by shipped plugins resolves (flush was the last missing one)
- [x] globals: hexToRgb, console, battery (setBatteryLevel/setBatteryState recorded on host), bus (stub; PawnIO backend in flight — WS-AE)
- [x] service registry (real controllers list + get/save/removeSetting), `udp.send` (Winsock),
      `XMLHttpRequest` (synchronous WinHTTP shim) — WLED / SRGBmods-WLC service plugins now load
      (`io_type: network`) and are driven by `services_net.blood` (see below)
- [x] network service plugins WLED/SRGBmods-WLC (WS-AA): `services_net.blood` + rjs host extensions —
      `service.updateController`/`announceController`/`suppressController`/`png` shims, host `XmlHttp`
      global shim, `discovery` instance (`DiscoveryService.call(obj)`), forced-IP discovery
      (`rjs_service_force_discover`), controller registry JSON (`service.controllers`), `controller`
      global injection, per-controller rendering (`run_network_plugin`: `ledcount x 1` canvas → Render over
      `udp.send` DDP, UDP send counter `qjs_udp_count`); CLI `service-discover PATH [IP]`,
      `service-run PATH CONTROLLER_JSON [--effect SPEC] [--frames N] [--fps N]`. Live: WLED offline
      discovery graceful (0 controllers), WLED 16-LED solid 1 frame → 2 UDP sends (Render + Shutdown black),
      gradient 2 frames → 3 sends; WLC same
- [x] mDNS / DNS-SD discovery (WS-AD): `vendor/mdns_win.c` (Winsock browse to 224.0.0.251:5353 + pure
      DNS response parser: PTR/SRV/TXT/A, 0xC0 compression with loop guard, service join, JSON escaping)
      + `mdns.blood` (`Mdns` service: `mdns_parse`, `mdns_browse`, `mdns_discover_wled`, `mdns_resolve_ip`);
      `mdns-browse SERVICE [TIMEOUT_MS]` CLI; `service-discover PATH` with no IP now browses
      `_wled._tcp.local` then forced-IP discovers each found service IP; 11 tests (packet builders,
      compression pointers, multi-instance join, malformed/loop packets, TXT/escaping); live browse 200 ms
      → records=0 services=0 on this LAN (no WLED responder), graceful
- [~] mDNS gaps: browse uses an ephemeral source port — RFC 6762 compliant responders answer with legacy unicast replies
      to that source port, but multicast-only responders / firewall / AP isolation can be missed; AAAA/NSEC skipped; no
      cache/cache-flush/known-answer suppression/retries; no `_srgbmods` wrapper; real WLED/WLC device still
      absent; `forcedDiscovery` settings are in-memory per host; audio effects render black on network path
- [x] `@SignalRGB/*` modules via QuickJS C-module loader: `Errors`, `DeviceDiscovery`, `lcd`, `permissions`,
      `systeminfo`, `serial` (default + named exports as plugins import them; `systeminfo` reads real
      SMBIOS motherboard/BIOS/RAM + GPU names + CPU/host; unknown `@SignalRGB/*` gets an empty module)
- [x] `@SignalRGB/serial` is a real COM backend: `availablePorts()` returns port-info objects
      (`portName`, `vendorId`, `productId`, `manufacturer`, `product`, `serialNumber`, `deviceId`),
      `connect(options)` maps baudRate/dataBits/stopBits/parity → `serial_open_ex` (auto-picks first port
      when none named), `write`/`read`/`disconnect`/`isConnected` over live handles, `getDeviceInfo(port)`
      best-effort SetupAPI/registry (VID/PID, strings); 0 COM ports on this machine so hardware paths are
      compile/unit verified only
- [x] serial plugin VID/PID port matching (WS-AC): `@SignalRGB/serial` shim reads plugin exports
      `VendorId()`/`ProductId()` (number, string, array, object; hex strings normalized), picks the first
      port whose vendorId/productId match, falls back to the first port; no-arg `getDeviceInfo()` uses the
      connected/matched port; test hooks `qjs_serial_choose`, `qjs_serial_set_ports_json` (synthetic port
      list override), `qjs_serial_state_json`; 9 tests incl. shipped Nollie1 (0x16D5:0x2A01) and Turzx
      (0x1A86:0x5722 via Object.keys) fixtures
- [~] serial matching gaps: 0 COM ports on this machine — synthetic port lists and shipped export values
      verified; real Nollie/Turzx/Hyte COM devices unverified
- [x] relative `./x.js` imports resolved from disk (QuickJS module loader reads sibling files)
- [x] channels: `device.channel(id)`, `addChannel`, `setControllableLeds`, `getChannelPulseColor`,
      channel `ledCount`/`getColors`/`getComponentNames`/`shouldPulseColors`/`getPulse`/`SetLedLimit`
      (colors sampled row-major from the device canvas)
- [x] subdevices: `createSubdevice`, `setSubdeviceName/Size/Leds/Image/ImageUrl/LedMap`, `subdeviceColor`, `removeSubdevice`
- [x] fan control: `createFanControl`, `setRPM`, `getNormalizedFanlevel()` (0..1), `getFanlevel()`
- [x] `getHidInfo()` real caps of the bound device (readLength/writeLength/featureLength from HidP_GetCaps;
      64/64/64 sim fallback), `getHidEndpoints()` one endpoint `{collection:0, interface, usage, usage_page}`;
      [x] `control_transfer`/`bulk_transfer` bridged to WinUSB when a `usb:` raw device is bound ([] on
      HID/sim hosts); [x] `addProperty()`, `notify()`/`denotify`, `addMessage`/
      `removeMessage`, `addFeature()` flags
- [x] live parameter changes call `on<property>Changed(value)` exports (e.g. `ondpi1Changed`)
- [x] battery reporting: plugin calls `battery.setBatteryLevel`/`setBatteryState` recorded on the host
      (`rjs_battery_level`/`rjs_battery_state`), state constants 0..5 (unknown/draining/charging/…) exposed;
      device battery values come from plugins' own device reads (no host polling)
- [x] per-device param overrides: `Settings.params` → `params_for` → `run_js_with_params` /
      `run_js_layout_params` (wired into `run`)
- [x] plugin scan cache: `load_plugins_cached` + `%LOCALAPPDATA%/bloodrgb/plugins.cache.json`
      (path + size + mtime key, replayed without QuickJS/DLL)

## 2. IO backends and system — WS-B
- [x] HID: SetupAPI enumeration, ReadFile/WriteFile, HidD_Get/SetFeature, HidD_SetOutputReport
- [x] serial (COM): enumerate ports, `serial_open_ex` (baud + dataBits 5–8 + stop bits + parity, DTR/RTS,
      no flow control, PurgeComm), read/write with timeout, port info JSON via SetupAPI (`serial_win.c`,
      `serial.blood`, `serial_port_info`) — wired into the JS `@SignalRGB/serial` module via rjs_host.c;
      `bloodrgb serial-devices` lists COM ports with VID/PID/product/manufacturer
- [x] SMBus / `bus` host global (WS-AE): `vendor/bus_win.c` PawnIO backend (dynamic ntdll NtOpenFile on
      `\Device\PawnIO` + `CreateFileW \\.\PawnIO` fallback, LOAD_BINARY 0xA1B22084 / EXECUTE_FN 0xA1B22104,
      sync IOCTL via NtCreateEvent/NtWaitForSingleObject, auto-adopts signed `SmbusPIIX4.bin`/`SmbusI801.bin`/
      `SmbusNCT6793.bin` from `%LOCALAPPDATA%\bloodrgb\pawnio\` by identity tag, SMBus QUICK/BYTE/BYTE_DATA/
      WORD_DATA/IBLOCK/block ops, piix4 port select, named mutex `Access_SMBUS.HTP.Method` best-effort);
      `bus.blood` expanded API + full JS `bus` shim in `rjs_host.c` covering all 36 audited methods/overloads
      (free vs bound-address forms, `[code, bytes]` block reads, identity probes, log/pause/TransactionLock,
      FetchRamInfo stub); CLI `bus`/`bus-read ADDR REG`/`bus-quick ADDR`. Live (elevated, PawnIO installed +
      official modules placed): `smbus: available=true kind=1 controller=PIIX4 base=2816 (0xB00)
      vendor=4130 (0x1022) product=30987 (0x790B) subvendor=5208 (0x1458) subdevice=20481 (0x5001)`,
      `bus-quick 0x51 → rc=0`, `bus-read 0x51 0 → 0x51`, `bus-quick 0x50 → -1073741810 (NO_SUCH_DEVICE)`,
      `bus-read 0x53 0 → 0x51`; ACL granted live via `SetKernelObjectSecurity`
      (D:P(A;;GA;;;SY)(A;;GA;;;BA)(A;;GA;;;BU)) after removing the Enum `Security` value; non-elevated `bus` CLI
      and full 322-test suite run with PawnIO available on this machine
- [x] SMBus plugin host integration (WS-AG): `smbus.blood` (`is_smbus_plugin`, `parse_smbus_addresses_json`,
      `plugin_scan_addresses[_raw]`, `plugin_scan_addr`, `run_js_smbus` bound-address canvas render,
      `smbus_identity_label`); C `rjs_scan_bus_json` (calls export `Scan(global bus)`) / `rjs_bus_bind` /
      `rjs_bus_state_json`; CLI `smbus-scan`, `smbus-run PATH ADDR`, `run --address N`, plus SMBus branches in
      `scan`/`inspect`/`plugins`/`run`/`run-all`; UI SMBus branch (scan cached per selection/Refresh; real bound
      render when PawnIO available + address found, else simulated; `SMBus:` info line); 14 tests. Live: synthetic
      `Syn Scan` → 0x42,0x43; PIIX4 detected; shipped `Asus ENE_RAM` intermittently reports address 0x73 on this
      board; `run --plugin "Syn Scan"` → smbus address 0x42 rendered (simulated) with `--sim`
- [~] SMBus/bus gaps: GPU-bus plugins are handled by WS-AH below (AMD GPU bus still unsupported); `run`
      selects the first address unless `--address N`; the window lights every address a plugin finds, one switch
      each on the Devices page, but ignores the layout; `--sim` still routes bus ops to real
      PawnIO when available (address 0); full-dir Scan reloads QuickJS per plugin and runs official probes;
      `FetchRamInfo()` stubbed "";
      block transfers 1..32 bytes; i801/Nuvoton untested hardware; ReadBlockWithoutRegister/WriteBlockWithoutRegister
      map to I2C_BLOCK_DATA (i801 only)
- [x] NVIDIA GPU NVAPI transport (WS-AF): `vendor/nvbus_win.c` + `nvbus.blood` — dynamic `nvapi64.dll`
      (`NvAPI_QueryInterface` ids: Initialize 0x0150e828, EnumPhysicalGPUs 0xe5ac921f, GetFullName 0xceee8e9f,
      GetPCIIdentifiers 0x2ddfb66e, GetBusId 0x1be0b8e5, I2CRead 0x2fde12c5, I2CWrite 0xe812eb07, ...;
      NV_I2C_INFO_V3 64-byte layout verified); `nvbus_gpus`/`nvbus_read`/`nvbus_write`/`nvbus_read_ex`/
      `nvbus_write_ex`/`nvbus_selftest`; CLI `nvbus-devices`. Live on this PC: RTX 5080 identity decoded
      `10DE:2C02` sub `1569:F338` busId 1; DDC reads (bIsDDCPort=1, single output mask 0x100/0x800) return real
      EDID bytes (`00 FF FF ...`)
- [x] GPU FreeAddressBus host support (WS-AH): `vendor/nvbus_win.c` resolves the private
      `NvAPI_I2CReadEx` (0x4d7b0709) / `NvAPI_I2CWriteEx` (0x283ac65a) entry points (3rd arg reserved uint32*)
      and calls NV_I2C_INFO_V3 with `bIsDDCPort=0`, `i2cDevAddress = addr7 << 1`, `i2cSpeed=0xFFFF`,
      `i2cSpeedKhz=0`, `portId=1`, `bIsPortIdSet=1` matching third-party NVAPI GPU I2C tooling (public
      `NvAPI_I2CRead/Write` only accept DDC); exports `nvbus_i2c_read_gpu`/`nvbus_i2c_write_gpu` (explicit
      port/speed), `nvbus_gpu_identity`, and default non-DDC `nvbus_read/write` now route through the GPU
      port; Blood wrappers `nvbus_read_gpu`/`nvbus_write_gpu`. JS `bus` shim gains per-host GPU mode via
      `rjs_bus_set_gpu`/`qjs_bus_set_gpu` (NVAPI PCI identity/name; `IsGpuBus()`/`IsNvidiaBus()` true,
      `IsSystemBus()`/Intel/AMD/Nuvoton false; Vendor/SubVendor/Product/SubDevice/Port from GPU; byte/word/
      block/no-register reads+writes route through NVAPI; quick writes rejected like SignalRGB). New
      `gpubus.blood` (`is_gpu_plugin`, `plugin_scan_addresses_gpu`, `plugin_scan_gpu_bindings`,
      `plugin_first_gpu_binding`, `run_js_gpubus`) + CLI `gpu-bus-scan`, `gpu-bus-run PATH GPU ADDR`, GPU
      branches in `plugins`/`scan`/`inspect`/`run`/`run-all`; UI GPU branch caches the first binding per
      selection and renders via `run_js_gpubus` with a `GPU: gpuN 0x..` status line. Live on this RTX 5080
      (`10DE:2C02` sub `1569:F338`): Ex read on GPU I2C 0x25 port 2 returns real data (reg 0x00 `00 cb`,
      reg 0x80 `00 c0`; ports 0/2 see sensor 0x25, port 3 sees display DDC 0x37/0x3A/0x50, default port 1
      empty); synthetic GPU plugin scans `gpu=0 0x42`, writes to absent 0x42 fail cleanly with NVAPI -1;
      GPU plugin corpus classifies 19/19 and `gpu-bus-scan` reports 0 bindings (no plugin table
      lists F338). 10 new tests (`gpubus_tests.blood` 8 + `nvbus_tests` 2) → 322 total
- [~] GPU-bus gaps: this machine's card is a Palit RTX 5080 Infinity 3 (`1569:F338`, TechPowerUp VBIOS
      283359 labels "Palit, Infinity 3") which has no RGB lighting controller and no local GPU plugin
      entry, so no live RGB controller exists for write-path/visual confirmation (candidate controller
      addresses 0x49/0x60/0x61/0x67/0x68/0x71/0x75/0x2D/0x0B all NACK reads and writes on this card; only
      sensor 0x25 and display DDC devices answer); GPU writes/Scan/render semantics are covered by synthetic
      plugins and need a supported RGB card for hardware confirmation. AMD GPU bus (ADLX) unimplemented
      (`IsAMDGpuBus=false`); GPU render/UI binds a single first discovered GPU/address (no GPU/address
      selector) and `gpu-bus-run`/host use SignalRGB's fixed port 1 (no CLI port override); SMBus/GPU UI
      render still ignores layout/param overrides/brightness<100; quick writes unsupported (same as SignalRGB's GPU bus)
- [~] rawusb/hybrid transport (WS-V): WinUSB backend `vendor/rawusb_win.c` (SetupAPI USB interface
      enumeration with VID/PID + WinUSB probe, open/close, overlapped `rusb_control_transfer`/
      `rusb_bulk_transfer` via dynamically loaded winusb.dll), `rawusb.blood` (`usb_list`, `usb_open`/`close`,
      `usb_control_transfer`, `usb_bulk_transfer`), host bridge for `device.control_transfer`/`bulk_transfer`,
      engine `usb:` dev-path binding (`qjs_bind_rawusb`), `bloodrgb usb-devices`, `run` matches rawusb plugins
      against WinUSB USB devices ("no WinUSB raw device matched …" when none); HID plugins verified rendering
      in sim: Asus Aura Terminal 57 writes, Corsair Bragi 20, Razer 13, Rival 32, ASUS MB 4, Arctic 1
- [x] hybrid dual-handle binding (WS-Y): `RjsHost` keeps HID + rawusb handles independently
      (`rjs_bind_device`/`rjs_bind_rawusb` no longer close each other), `rjs_bind_both` +
      `qjs_bind_both`, engine `both:<hid>|<raw>` dev_path binding; `run` builds a `both:` path when a HID
      device matches and a WinUSB `usb_list()` entry shares its vid/pid (HID writes + WinUSB bulk/control)
- [~] no WinUSB-bound device on this machine (7 USB interfaces, all winusb=false): enumeration, probe,
      rejection and sim stubs verified; happy-path transfers (incl. hybrid) not hardware-verified
- [x] conflicting-process kill: `ConflictingProcesses()` evaluated by `js_plugin_conflicts` (`inspect` lists
      them), `run --kill-conflicts` kills running entries via `kill_processes`; 50 shipped plugins export it
- [x] system info: OS/CPU/RAM/computer name/user (`sysinfo.blood`) + hardware providers (`providers.blood`,
      `providers_win.c`): GPU names (DXGI, registry fallback), NVIDIA GPU temps via NVAPI, SMBIOS motherboard;
      `sys_report_json` / `bloodrgb sensors` / `sysinfo-json` (live: RTX 5080 + AMD iGPU, 38 C, Gigabyte X870)
- [~] fan RPM: no generic provider (empty list); AMD/Intel GPU temps not available; non-core GPU sensors omitted

## 3. Canvas, layouts, config, effects — WS-C
- [x] native effects: `solid:#rrggbb`, `#rrggbb`, `rrggbb`, `rainbow`, `wave`, `breathing:#rrggbb`,
      `gradient:#rrggbb:#rrggbb`
- [x] per-plugin canvas at `Size()` sampled by `device.color(x, y)`
- [x] global layout canvas: `LayoutEntry` (x, y, scale, rotation, flip_h/v), `transform_canvas`,
      `global_canvas`, `default_entry`; `run_js_layout`/`run_native_layout` wired into `run`
- [x] multi-device composition: `run_multi_js`/`run_multi_native` (global canvas + per-device layout entries)
      wired as `bloodrgb run-all` (sim verified: 7 bindings, 32 writes)
- [x] config store: `Settings` JSON in `%LOCALAPPDATA%/bloodrgb/settings.json` (effect, layout, params list),
      `load_settings_at`/`save_settings_at`; `set-effect` CLI; `run` uses saved effect + layout entry
- [x] playlists: `Playlist`/`PlayItem`, `next_item`/`prev_item`/`item_at`; timed playback
      (`PlaybackState`, `start_playback`, `advance_playback` carries remainder + wraps, `next/prev_playback`,
      `current_playback`), Fisher-Yates `shuffle_order` (deterministic seed), `bloodrgb playlist-tick FILE SECONDS`
- [x] presets + effect history (`presets.blood`, `%LOCALAPPDATA%/bloodrgb/presets.json`): named effect
      presets (upsert/find/remove, `bloodrgb presets save|apply|remove|list`), 32-entry history ring
      (prev/next, redo-tail drop on push, consecutive dedupe, cap)
- [x] playlist timer run: `bloodrgb playlist-run FILE [INTERVAL_SEC] [STEPS]` advances timed playback and
      persists each changed effect to settings.json (live: wave→rainbow→wave at 5 s steps); [x] UI playback
      controls (WS-U: Prev/Next/Restart + preset buttons); [x] UI timed auto-advance on `.Tick`
      (`ui_playlist_tick`), following the real clock; [x] playlist editor in the Library (add, remove, seconds, open file)
- [x] Components JSON loader (`components.blood`: `ComponentDef`/`load_components`, 112 shipped
      components via `bloodrgb components [DIR]`); component channels not yet fed into plugins
- [x] HTML effects (SignalRGB `Effects/*.html` format, WS-W): `vendor/html_effect_win.c` (dedicated
      QuickJS host + C RGBA canvas: `fillStyle` CSS parsing hex/rgb/hsl/named, `fillRect`,
      `beginPath/rect/fill`, `save/restore`, `translate/scale/rotate/transform`, `putImageData`/`ImageData`,
      `requestAnimationFrame` queue, `<meta property>` globals + `on<prop>Changed`); `html_effect.blood`
      parser (`parse_html_effect`, `html_effect_props_dict`/`html_effect_props_json`, `html_effect_open/frame/
      set_prop/error`, `run_js_html`); `bloodrgb run --effect html:<path>` + `bloodrgb html-effect FILE`.
      Live: Rainbow 64x36 → 4608/4608 non-black bytes; run Solid Color → 32 writes; Side To Side 2 frames → 48
- [x] HTML canvas-2D depth (WS-AB): linear/radial gradients with `addColorStop` (per-pixel fill), text
      (`font` CSS shorthand, `textAlign`/`textBaseline`, `fillText`/`strokeText`/`measureText` via dynamic
      GDI+ rasterization), full paths (`moveTo`/`lineTo`/`arc`/`arcTo`/`quadraticCurveTo`/`bezierCurveTo`/
      `closePath`, `fill` winding scanline, `stroke` with `lineWidth`), `drawImage` (ImageData/canvas-like),
      real `getImageData`/`putImageData`; 12 new tests (24 html_effect tests total)
- [~] HTML subset gaps: single `<canvas>` only (no CSS layout/DOM; `canvas.style.filter` ignored), no image
      loading (`new Image()` stub), no anti-aliased path strokes/radial gradient approximation, text ignores
      rotation, no shadows/blend modes; Screen Ambience HTML (`engine.zone.imagedata`) unsupported → native
      Ambience covers it
- [~] Screen Ambience: GDI capture sampling (`capture.blood`, `EffectKind.Ambience`, `ambience[:monitor]`,
      `run_js_ambience`/`run_native_ambience`, `bloodrgb screens`); nearest-neighbour sampling, no layout transform
- [x] native sound effects: `audio[:#rrggbb]`, `audio_spectrum[:#low[:#high]]` and `beats`. They draw what the PC is
      playing (loopback in `vendor/audio_win.c`, no microphone); loudness, FFT, bands and beats are found in
      `sound.blood`, relative to the loudest of the last seconds, so the volume does not matter
- [~] LCD profiles: config store (`lcd_profiles.blood` → `%LOCALAPPDATA%/bloodrgb/lcd_profiles.json`,
      name/face/device/effect/orientation/brightness + active profile; `bloodrgb lcd-profiles
      save|apply|remove|list`); [x] LCD Button/Dial macro triggers (see §4); [x] faces (`lcd_faces.blood`): the lighting, a
      clock, the GPU temperature or a local `.html` page, drawn at the shape the plugin asks for, turned and
      dimmed per profile; [~] SignalRGB's own face builder is a web service and stays out of scope per §6
- [~] LCD plugins: `@SignalRGB/lcd` (`initialize`/`getFrame`) drives LCD plugins in sim — ASRock LCD
      4 writes, Corsair XC7 5, Lian Li Galahad II 8, ID-Cooling FX-LCD 4, CoolerMaster Atmos II 56;
      [x] `device.getImageBuffer`, `ConvertColorToImageBuffer` and `LCD.getFrame` return the face (else the
      lighting) as JPEG (`vendor/image_enc.c`), BMP or raw pixels: Corsair Elite Capellix LCD 23 writes for 2
      frames (5 before), Stream Deck 361 for 20 (1 before); [~] simulated only, never seen on a real screen; no PNG

## 4. Macros — WS-D
- [x] Macroscripts Actions loader: QuickJS host evaluates `Action()` with fresh `this`, applies option
      defaults, lists {name, description, options}; shipped corpus 35/35 actions list, 34/35 execute
- [x] `system.action(url)` recording + `signalrgb` shim URLs; `parse_action_url` maps
      `effect/apply/<n>`, `effect/next|previous`, `brightness/set/<n>`, `layout/apply/...`,
      `lcdprofile/...`, `view/<page>`, `app/raiseWindow`, canvas/playlist/device/shuffle URLs → `ActionRoute`
- [x] routes applied to engine state (`ActionState`: effect/brightness/paused/shuffle/playlist/layout/device/LCD)
      by `apply_route`; `run_macro_action` executes shipped actions (`bloodrgb macro-apply`)
- [x] Macroscripts Inputs loader: list metadata for shipped corpus 19/19
- [x] input runtime (`macro_runtime.blood`): snapshot/diff events — foreground, idle threshold/return,
      keys (GetAsyncKeyState), mouse buttons, app start/end, screensaver, session lock/unlock; `input_step`,
      `match_input_event`/`match_input_info`, `bloodrgb input-poll`
- [x] event-driven inputs (`macro_events.blood` + `macro_win.c`): real `onApplication(event)` /
      `onKey(event)` / `block.trigger()` / `keys.press()` JS sessions (persistent per file+options, option
      overrides), event JSON builders for all shipped event types (Effect/Layout/LCD Profile Changed,
      Audio Capture, Process Started/Ended, Foreground App Changed, System Idle Time, Session Lock,
      Logoff/Resume/Sleep incl. shipped typo), key stream (`key_events_diff`, VK→SignalRGB key names,
      `pressed_keys`, `window_title`, `send_key`), `fire_application_event` / `fire_key_events`;
      CLI `macro-event`, `macro-event-json`, `macro-key`, `macro-keys`, `macro-pressed`, `macro-title`
- [x] Effect Applied event fires on `set-effect`, `presets apply`, `playlist-run` (display-name mapping)
- [x] onMouse / onLcdInput dispatch (`macro_win.c` + `macro_events.blood`): `mouse_clicked_json` (SignalRGB-compatible
      mouse event shape: `EventType:"Mouse"`,
      `Sender/SenderType:"System"`, `data.button`/`data.name` = display name, `data.buttonCode` = WM
      mouse code, `released`, `wheelDelta`, `shif`/`control`/`alt`/`win`), `mouse_button_name`,
      `mouse_json_from_spec`,
      `lcd_button_json`, `lcd_dial_json`, `fire_mouse_events`, `fire_lcd_events` (persistent sessions,
      option overrides, dedupe); CLI `macro-mouse`, `macro-lcd-button`, `macro-lcd-dial`
      (live: LCD button → wave; LCD dial ticks=1 → wave, ticks=0 no fire)
- [x] audio activity + resume OS probes (`vendor/os_events_win.c`, `os_events.blood`): WASAPI peak-meter
      `osev_audio_playing` (live = 1) with 1 s `AudioDebounce`, `osev_wall_ms`/`osev_unbiased_ms` resume-jump
      `PowerTracker` (threshold 5 s); CLI `audio-probe`, `power-probe`, `audio-watch`, `power-watch`;
      daemon integrates `audio_step` + `power_step` each tick
- [x] per-binding options: `MacroBinding.options` (flat JSON, e.g. `{"TargetButton":"Left Click"}` or
      `{"TargetButton":"Mouse Button 4"}`) honored by
      `fire_application_event`/`fire_key_events`/`fire_mouse_events`/`fire_lcd_events` via the
      `input_*_event_opts` session path; `upsert_binding_opts` + `macro-bind INPUT ACTION [OPTIONS_JSON]`
      (live: Mouse Clicked TargetButton "Left Click" fires on name-matching left events, not right/release)
- [x] polled mouse clicks: `mouse_code_for_poll` + `input_event_to_mouse_json` translate MouseDown/MouseUp
      to SignalRGB mouse events (left 513/514, right 516/517, middle 519/520, X1/X2 523/524 as
      "Mouse Button 4"/"Mouse Button 5" from VK_XBUTTON1/2); `mouse_button_code` maps display names and
      codes 513..524; daemon fires Mouse Clicked
      bindings from real clicks; `is_event_driven_input` now classifies onMouse/onLcdInput scripts too
- [x] real OS notification hooks (WS-Y, `vendor/os_events_win.c` + `os_events.blood`): hidden message-window
      thread — `WM_POWERBROADCAST` (suspend / resume), `WTSRegisterSessionNotification` via dynamic wtsapi32
      (lock / unlock / logoff), `WM_ENDSESSION` (logoff); `hooks_start/running/stop`, `os_hook_event()`,
      `hook_test_post(code)` (live round-trip of all 5 codes via real Win32 messages), `fire_os_hook_event`;
      daemon starts hooks and drains events each tick (snapshot lock synthesis + power-jump heuristic
      suppressed while hooks run)
- [x] X1/X2 mouse buttons + display names: WM mouse codes mapped as "Left Click" (513/514),
      "Right Click" (516/517), "Middle Click" (519/520), "Mouse Button 4"/"Mouse Button 5" (523/524,
      XButton flag), "Scroll" (522), "HScroll" (526)

- [~] gaps: no local touch-LCD builder/editor (face/builder content is web/marketplace-hosted, out of scope per §6); logoff and shutdown both map to Logoff
- [x] binding store + daemon (`macro_daemon.blood`): `macros.json` (`macro-bind INPUT ACTION`,
      `macro-unbind INPUT`, `macro-bindings`), option-aware matching (`binding_matches`, `apply_events`,
      event dedupe), `partition_bindings` splits event-driven vs polling inputs, `MacroBinding.options`
      (per-binding Input option JSON, `upsert_binding_opts`), `run_daemon` ticks poll
      inputs + key stream + synthesized app events, persists effect to settings.json
      (`bloodrgb macro-daemon`); [x] `ticks = 0` runs continuously until Ctrl+C (foreground process, not a Windows service); only effect persisted;
      [x] the window runs the bindings itself, open or in the tray, and edits trigger and action options
      (`action_options`); [x] every route works there: playlists by name (the one in
      use, or `NAME.json` in the settings folder or its `playlists`), shuffle (playlists only), saved layouts,
      pages, presets, LCD profiles; [x] `LastEffectName`, `EffectShuffle` and `GetDeviceEnabled` answer truthfully
- [x] Word Typed / Key Pressed via real onKey sessions (live: `macro-keys RGB` fires, `XYZ` doesn't);
      window title polling; Foreground App Match title + TriggerOnLeave via persistent JS state

## 5. UI — WS-E
- [x] SignalRGB-style shell (`ui_view.blood`): collapsible sidebar, player bar (prev / play / next, brightness),
      Library (presets, effects, playlist, search), Lighting (live canvas, Effect | Layout panel, hue dial +
      saturation/brightness + hex per color, save/delete presets, drag devices on the canvas), Devices (HID
      interfaces merged per device), Macros (enable/remove bindings), Monitoring (GPU temperature, fans, system),
      LCD, Settings dialog. Not offered because bloodrgb has no such feature: Discover, Cooling, accounts, Pro
- [x] playback keeps the plugin open between frames (one `Initialize`, `Shutdown` on pause) and advances the
      effect's tick; [x] every matched device plays at once and JS plugins render on their own threads, so
      `device.pause` no longer blocks the window; [x] native (DLL) plugins have a thread each too
- [x] native `pkg/ui` window (`bloodrgb ui`): HID device list, plugin list, effect choice for all native kinds,
      Start/Stop toggle with `.Tick` timer, Render-frame button, Quit, status line; headless tests cover draw
- [x] real device binding: renders to the matched HID device with saved layout/params, sim fallback
      (status `(device)`/`(simulated)`); Refresh re-lists devices + rescans plugins; settings.json effect
      restore/persist on select/start
- [x] brightness slider (0..=100, canvas scaling) + live canvas preview
- [x] `Settings.brightness` persisted (default 100; legacy files decode to 100); Settings dialog
      (read-only overview: effect, brightness, layout entries, param overrides, plugin dirs)
- [x] layout editor (Lighting → Layout): select entry / "Add <plugin>" (creates from descriptor defaults),
      X/Y ±5, scale ±0.1 (clamp 0.25..4.0), rotate 90°, flip H/V, auto-persist to settings.json
- [x] editable settings: param overrides add (plugin/property/value text fields) + Remove per row, persisted;
      layout global size W/H ±8/±4 (clamp 8..1024 / 4..1024) persisted; layouts saved by name and switched
- [x] presets on Lighting and in Library (click applies + persists; non-menu specs kept in
      `custom_effect`); playlist controls Prev/Next/Restart with `name pos/n` display applying item effects
- [x] playlist timed auto-advance on `.Tick`: `ui_playlist_tick` accumulates frame ms while running and
      advances playback in whole seconds (`advance_playback`, remainder carried), applying + persisting the
      new item's effect when it changes
- [x] inline param edit: per-row `Edit` button loads the row into the plugin/property/value text
      fields; Save replaces the matching plugin+property entry in place and persists
- [x] LCD page (`UiPage.Lcd`): makes profiles (face, screen, name), shows the active one, and
      applies, stops, turns, dims and removes the rows of `lcd_profiles.json`
- [x] built-in keyboard driver (`drivers.blood`, `sonix.blood`): Ajazz AK820, AK820 Max over USB cable, one color per
      key, about 21 frames a second; it goes before a plugin for the same keyboard and takes over its place and switch.
      `run` and `prove` know it as "Ajazz AK820". [~] not in `run-all` or the MCP server, no wireless, and other
      keyboards with this controller still need a plugin
- [x] built-in mouse driver (`g502.blood`): Logitech G502 X PLUS, 8 lights, by cable or behind its receiver (c547), made
      to follow when the cable is pulled or put back while playing. Lights only: speed and buttons stay as they are.
      Other Logitech mice, also behind the same receiver, still need a plugin. [~] the receiver and the change between them are untested
- [x] import from an installed SignalRGB (`signalrgb.blood`): offered once, and again from Settings > Folders; plugins
      and effects are copied to `%LOCALAPPDATA%/bloodrgb/imported`, so it can be uninstalled; positions, header LED counts (`channel:NAME` parameter),
      effect settings and brightness are copied; [~] not taken: memory (left off), playlists, macros, LCD faces,
      cooling, separate positions of headers and zones, and effects that use `engine.*` other than `engine.audio` (screen, sensors)
- [x] `engine.audio` for HTML effects (`level`, `density`, `freq`): the same sound as the native effects (`sound.blood`),
      listening only while an effect asks; `freq` is linear, 47 Hz per value, at most 127, a scale
      worked out from SignalRGB's own effects; with it `Path2D`, `DOMMatrix`, `getTransform` and `clip` (to the path's
      bounding box) in the canvas
- [x] one copy of a plugin drives a whole HID device: `device.set_endpoint` switches between its collections,
      `getHidEndpoints` lists them, `getDeviceInfo().product` is the real name, `send_report`/`get_report` are feature
      reports (output ones where a collection has none); accepted in full by an Ajazz AK820, a wired Logitech
      G502 X PLUS and a Gigabyte X870 EAGLE WIFI7; the window says when a device refuses everything
- [x] a plugin that calls `device.setSize` after meeting its device gets a canvas of that size
- [x] first-run Welcome dialog (`UiState.welcome`; `ui_main` opens with it while
      `Settings.onboarding_done` is false; "Get started" sets the flag, closes it, persists)
- [x] tray icon (`vendor/tray_win.c` + `tray.blood`, dyn Win32 hidden message window + Shell_NotifyIconW):
      tooltip (`tray_set_tip`), right-click menu Show/Exit, left-click Show, polled events; `bloodrgb tray
      [SECONDS]` (live: started/stopped); `ui_main` starts the tray and quits on Exit
- [x] animated splash: `vendor/splash_win.c` + `splash.blood` — borderless topmost GDI window (420x220, Blood wordmark + hatched progress bar) shown for 1.2 s before the main window; skip with `BLOODRGB_NO_SPLASH=1`

## 6. Cloud, accounts, store, updates — out of scope (100% free, local-only)
bloodrgb intentionally ships no cloud features: no accounts/Firebase auth, no Pro gating, no marketplace
or purchases, no cloud effect/interaction catalogs, no mobile remote, no addon repositories, no
auto-updater. (The cloud-catalog fetch experiment was removed.)
- [x] power-plan logging/flag (`power_plan`, `power_saver_active` by GUID, `bloodrgb powerplan`) — local only

## 7. Integrations — after the swarm
- [x] MCP server `localhost:16037/mcp` (Streamable HTTP via `mcp`/`mcp.http`/`http` Blood deps):
      tools `devices`, `plugins`, `effect`, `app`, `read`, `sensors`, `presets`; `bloodrgb mcp [--port N]`;
      `bloodrgb mcp-config` prints the Claude Desktop/Code `mcpServers` snippet;
      `bloodrgb mcp-install [PORT] [PATH]` merges `mcpServers.bloodrgb` into `~/.claude.json`
      (preserves other keys/servers, idempotent)
- [x] SSE GET `/mcp` held stream (pkg/http `Outcome.Sse`, 15 s `: keepalive`, session correlation,
      `on_close` cleanup)
- [x] MCP server→client notifications: held GET /mcp now returns `http.Outcome.Pull` (SSE head + FlightId);
      `McpExchange.pull` drains `Server.take_stream_frames` + queued `notifications/message` frames
      (effect/plugins tool calls queue log notifications per legacy session), emits 15 s `: keepalive`,
      returns `Wait` otherwise (reactor tick retries). Live: held GET stream received `event: message`
      with `notifications/message` {"event":"effect","detail":"solid:#445566"} after an effect tool call
- [x] MCP session TTL eviction: `evict_sessions` runs `Server.evict_expired` on each request and pull step (30 min default TTL), removes evicted listen streams and drops their queued notifications; idle sessions/streams close on the next reactor turn (test: early vs expired eviction)
- [x] Windows Dynamic Lighting (WS-Z, `vendor/winrt_lights_win.c` + `dynamic_lighting.blood`): raw WinRT-ABI
      LampArray backend via dynamic combase.dll (`ILampArrayStatics.GetDeviceSelector` →
      `DeviceInformation.FindAllAsyncAqsFilter` → `FromIdAsync` → `LampCount`/`LampArrayKind`/`IsEnabled`,
      `SetColor`/`SetColorsForIndices` with per-call RoInitialize and bounded 3 s async waits);
      `wdl_devices`, `wdl_set_colors`, `wdl_set_color`, `wdl_enabled`, `wdl_set_enabled` (`put_IsEnabled`),
      `wdl_set_canvas`; CLI `dl-devices`, `dl-run [--frames N] [--effect SPEC]`, `dl-set ID R G B`,
      `dl-enable ID 0|1`. Live on this PC: 2 LampArrays found (`GIGABYTE Device` 1 LED chassis,
      `G502 X PLUS` 8 LEDs mouse), colour writes returned lamp counts, `dl-enable` ok=true on the G502
- [~] Dynamic Lighting gaps: only LampArray modelled (no `Lamp`, effect playlists, `DeviceWatcher` hotplug,
      `GetLampInfo`/`GetIndicesForKey`, brightness, priority/watchdog settings); physical LED colour
      not visually confirmed (API returns only; reset to black); invalid ids hang `FromIdAsync` until the 3 s
      timeout
- [~] Philips Hue / Nanoleaf style service plugins: transport exists (service registry, `udp.send`, XHR);
      cloud-hosted integrations are out of scope (100% free/local); no local discovery driver exists
- [x] GPU / temperature / motherboard providers (WS-L, see §2); fan RPM remains empty best-effort
- [~] translations / localization — out of scope; app strings are English-only

## 8. Cross-platform — out of scope (Windows-only per user decision)
- [ ] Linux/macOS HID, serial, bus backends and UI backends — deferred; Windows is the only target for now
- [ ] native plugin loading on Linux/macOS (current cdylib loading is Win32-only)

## 9. OpenRGB / freeRGB cross-app features — WS-AI..AL
Reference: OpenRGB master (Documentation/OpenRGBSDK.md, Controllers/) and freeRGB main (`crates/freergb-net`,
`gigabyte_fusion2.rs`, effects); live local verification.

- **WS-AI** OpenRGB SDK server/client: dropped. It needs OpenRGB running next to bloodrgb and nothing else used it.
- [x] **WS-AJ** native network LEDs (`netleds.blood`, `netleds_tests.blood`, 19 tests): LIFX LAN (36-byte
      header, SetColor 49 B with HSBK + K 3500, SetLightPower 42 B, one power-on + changed-colour / 5 s repeat),
      Yeelight JSON lines over TCP 55443 (`set_scene` colour + brightness CRLF, about one a second), DDP UDP 4048
      (RGB/RGBW channel packing w=min, 1440-byte chunks, seq 1..15, PUSH on last, BE offset/len), E1.31 UDP
      5568 (170 RGB / 128 RGBW pixels per 512-channel universe, pixels never span universes, 0x7000 length
      fields, CID/source/priority 100/options/sequence, 3 terminated black rounds on release), WLED HTTP
      `GET /json/info` parse (count/rgbw/ver) then DDP; `network.json` store (`NetLedDevice`, max 32, local
      private/loopback/link-local IPv4 not .255, protocol/leds/universe/rgbw rules, overlap detection,
      atomic save, invalid store refused and left unchanged) seeded in `config_dir()`; CLI `netleds list|add|remove|probe|run`;
      live loopback (`NETLEDS_RECV_OK`, independent Node receivers on all five protocols): probe WLED
      count=6 rgbw=false v0.15.0, `run --all --frames 2` -> 5 devices/13 packets, receiver validated
      ddp=4, e131=2 data + e131term=3, lifxPower=1/lifxColor=1, yeelight=2, wledInfo=2/wledDdp=4
- [x] the window plays network lights, Fusion 2 headers and Dynamic Lighting devices from a background thread
      (`outputs.blood`), off until added or switched on; [x] a network light that stops answering is asked again
      every 5 s on another thread (`outputs_retry`); [~] Fusion 2 and Dynamic Lighting ones on Refresh only
- [~] network LED gaps: no real strip/lamp hardware — loopback receivers only; explicit addresses (no mDNS/SSDP);
      WLED run path fetches info from fixed port 80 (probe allows a port); Yeelight replies not drained;
      no IPv6 targets; fixed "bloodrgb" E1.31 CID; LIFX unchanged colour repeats after a 5 s wall-clock check
- [x] **WS-AK** native Gigabyte RGB Fusion 2 USB (`gigabyte.blood`, `gigabyte_tests.blood`, 14 tests):
      variants `048d:5711` (6 channels/256 LEDs), `048d:5702/8297/8950` (2/1024), `0414:a100` (1/1024);
      64-byte feature reports with ID 0xCC (`0x60` info, `0x61` extended calibration for 5711, `0x34` length
      classes preserving untouched nibbles, `0x32` ownership mask, `0x58/59/62/63/64/65` 19-LED direct
      packets with LE byte offset + calibrated colour order), volatile mode-0 restore, Windows GetFeature
      buffer seeded with report ID 0xCC; CLI `fusion2-info`, `fusion2-run --leds ... [--write-lengths]
      [--no-restore]`; live on this machine's 048d:5711 (Gigabyte X870): `fusion2-info` ->
      `IT5711-GIGABYTE V1.0.29.6`, 6 channels, orders h0/1/2/4/5 = 1,0,2 and h3 = 0,1,2;
      `fusion2-run --leds 1 --effect solid:#000000 --frames 1` -> sent=5 ok=true (info, ext calib, mask 0x01,
      1 direct packet, mode-0 restore) and a follow-up `fusion2-info` still decodes. SignalRGB's shipped
      `Gigabyte_Motherboard_Controller.js` only lists 0x5702/0x8297, so 0x5711 is new coverage
- [~] Fusion 2 gaps: colour changes not visually confirmed (only protocol success + health re-probe); only
      ARGB headers 0..5 driven (onboard/12V fixed zones and firmware effects remain); ASUS Aura USB /
      ASRock Polychrome USB adapters and SMBus DRAM/GPU families from OpenRGB not implemented yet
- [x] **WS-AL** freeRGB-style native effects (`effects.blood`, `types.blood`, `engine.blood`,
      `vendor/capture_win.c`, `capture.blood`, tests in `effects_free_tests.blood` + `audio_effect_tests.blood`):
      `colorcycle`/`color_cycle` (uniform 300-tick hue cycle), `radial`/`radial_rainbow` (canvas-centre rings
      via f32 sqrt), `scanner[#color[#bg]]` (3-column fading head on 36-column span), `twinkle[#color[#bg]]`
      (hashed 48-tick phases, 12-tick fade, deterministic u64 hash), `audio_spectrum`/`spectrum[#low[#high]]`
      (eight bands from `sound.blood`, bottom-up bars coloured low->high, injected
      band canvas unit-tested), labels/wire names in UI/MCP/CLI display, CLI smoke all 5 specs via `run --sim`
      (32 writes each); full suite 382 tests
- [~] effect gaps: all 13 kinds are in the window; HTML effects are added in the Library and their properties edited on
      Lighting (sliders, switches, choices, colors; saved per effect); no timeline/layers effects

## Beyond SignalRGB (ours)
- [x] native Blood plugin system: compiled `bloodrgb_native_*` cdylib ABI (no JS engine, faster default)
- [x] native Blood effects/canvas (no Ultralight dependency)
