<p align="center"><img src="assets/icon.svg" width="96" height="96" alt=""></p>
<h1 align="center">bloodrgb</h1>
<p align="center">Free RGB lighting for Windows. One app for all your lights, no account, nothing in the cloud.</p>
<p align="center">
  <a href="https://github.com/dvaJi/bloodrgb/releases/latest"><b>Download for Windows</b></a> ·
  <a href="#does-it-work-with-my-lights">Supported lights</a> ·
  <a href="#questions">Questions</a>
</p>

![The Lighting page playing a rainbow on two devices](docs/images/lighting.png)

## What it does

- **One effect across everything.** Your keyboard, mouse, motherboard and lamps share one picture that you arrange
  yourself.
- **13 effects included**, from a plain color to rainbows. Three of them follow your music, and one copies your screen.
- **Playlists and presets** to keep what you like and let it change by itself.
- **Stays out of the way** in the tray, and can start with Windows.
- **Coming from SignalRGB?** It can bring your setup over.

| Library | Devices |
| --- | --- |
| ![The Library page with the built-in effects](docs/images/library.png) | ![The Devices page with a mouse and a keyboard](docs/images/devices.png) |

## Get started

1. **[Download the installer](https://github.com/dvaJi/bloodrgb/releases/latest)** (`bloodrgb-…-setup.exe`) and run it.
   It does not need an administrator.
2. **Close other RGB programs**, like SignalRGB, iCUE or Logitech G HUB. Two programs on the same lights make them
   flicker.
3. Open bloodrgb, pick an effect in **Lighting** and press **play**.

Windows may say it "protected your PC", because bloodrgb is not code signed. Choose **More info**, then **Run anyway**.

You need Windows 11 (64-bit). Windows 10 should work too, but was not tried. If you would rather not install anything,
the same page has a zip: unpack it and open `bloodrgb.exe`.

## Small and fast

Playing the same effect on the same PC:

| | bloodrgb | SignalRGB |
| --- | --- | --- |
| Opens in | **about 1 second** | 5 to 8 seconds |
| Memory, window open | **82 MB** | 447 to 526 MB |
| Memory, in the tray | **45 MB** or less | 439 MB or more |
| Processor, in the tray | **about 0.5%** | about 2% |
| Size on disk | **7 MB** | 746 MB |

SignalRGB also does more, and comes with plugins for many more devices. [How we measured, and all the numbers](docs/benchmark.md).

## Does it work with my lights?

bloodrgb is new, and most lights were never tried with it. If yours is missing from the first two rows, it may still
work.

| Lights | How well tried |
| --- | --- |
| Ajazz AK820 keyboard | We use it |
| Logitech G502 X PLUS mouse | Takes every picture by cable; nobody confirmed its colors yet, and wireless was not tried |
| Gigabyte motherboards with RGB Fusion 2 | Not tried on real lights |
| WLED, LIFX, Yeelight, DDP and E1.31 lamps and strips | Not tried on real lights |
| Windows Dynamic Lighting devices | Not tried on real lights |
| Everything else | Needs a plugin (see below) |

**Tell us how yours does**, working or not: [send a hardware report](https://github.com/dvaJi/bloodrgb/issues/new?template=hardware-report.yml).
It takes a minute and is the best way to help.

**Plugins** teach bloodrgb about more lights. It runs the JavaScript plugins made for SignalRGB, but does not include
any. Add your folder in Settings > Folders.

## Coming from SignalRGB

If SignalRGB is installed, bloodrgb offers to bring over your plugins, effects, device positions, LED counts and
brightness. It makes its own copies, so you can uninstall SignalRGB afterwards. To do it later, use "Import from
SignalRGB" in Settings > Folders.

## Is it safe?

- bloodrgb only writes to devices it recognizes. It never updates firmware and does not control fans.
- JavaScript plugins cannot make the riskiest writes we know of: to a memory stick's stored data, write protection or
  power control, or to a monitor's identity.
- If it fails to start properly twice in a row, it leaves your lights alone until you allow it again.
- Plugins are programs. Only add ones you trust, above all `.dll` plugins, which can do anything you can.

It is still new and comes without a warranty, so you use it at your own risk.

## Questions

**My lights do nothing.** Look in **Devices**: the light must be listed and switched on. Then close other RGB programs.

**The lights flicker or change by themselves.** Another RGB program is running. Check the tray for it.

**I closed the window and it is still running.** That keeps your lights on. Exit it from its tray icon, or turn off
"keep running when closed" in Settings.

**Does it send anything about me?** No. There is no account and no tracking. It only uses the network for lamps you add,
and for network plugins.

**How do I remove it?** In Windows Settings > Apps, like any other program. It asks whether to delete your settings too.

**Something else is wrong.** [Open an issue](https://github.com/dvaJi/bloodrgb/issues/new/choose).

## For developers

bloodrgb is written in [Blood](https://github.com/anomalyco/blood). New devices and fixes are welcome, also when you
do not own the hardware.

- [Contributing](CONTRIBUTING.md): what a pull request needs
- [Development](docs/development.md): building it, writing native plugins, how the code is organized
- [Speed and memory](docs/benchmark.md): how it was measured
- [Commands](docs/commands.md): using it from a terminal
- [What works and what is missing](docs/parity.md), in detail

## License

[MIT](LICENSE). The fonts, QuickJS-ng and Blood have their own licenses, in `THIRD-PARTY-NOTICES.txt` beside the program.

bloodrgb is an independent project. It is not connected to or endorsed by SignalRGB, Logitech, Ajazz, Gigabyte or any
other company named here; their names only say what works with it.
