# Speed and memory

How bloodrgb compares with SignalRGB on one PC, and how it was measured. Measured by the makers of bloodrgb, so try it
on yours before you take our word for it.

| Playing the same effect | bloodrgb 0.1.1 | SignalRGB 2.5.86 |
| --- | --- | --- |
| Start, until the window appears | 0.8 to 1.1 s | 5.4 to 7.5 s |
| Memory, window open | 82 MB | 447 to 526 MB |
| Memory, in the tray | 4 MB | 439 to 515 MB |
| Committed memory, window open | 193 to 194 MB | 960 to 1,321 MB |
| Committed memory, in the tray | 44 to 45 MB | 941 to 1,278 MB |
| Processor, window open | 0.4 to 0.8% | 2.6 to 5.2% |
| Processor, in the tray | 0.4 to 0.5% | 1.6 to 2.0% |
| Program files | 7 MB | 746 MB |

Lowest and highest of three runs.

## How

- January 2027, Windows 11, Ryzen 7 9800X3D, 32 GB, Radeon graphics in the processor and a GeForce RTX 5080.
- Both played the effect Pump Up Beats, one program at a time, taking turns. bloodrgb lit three devices. Which ones
  SignalRGB lit was not recorded.
- Both had been started before, so this is not a first start after installing. bloodrgb had already read its plugins.
- Each showed the page it opens with: Lighting with a moving preview in bloodrgb, Discover in SignalRGB. The window was
  in front in some runs and behind another one in others.
- **Start:** from starting the program until a window wider than 900 pixels is visible, without the loading screen.
- **Memory:** the private working set, which is what Task Manager shows, of the program and the processes it started. In
  the tray bloodrgb hands idle memory back to Windows, which makes this number very low. **Committed memory** does not
  change with that, so it is the fairer one in the tray.
- **Processor:** share of the whole processor over about 10 seconds, 12 seconds after pressing play or opening, and 10
  seconds after closing to the tray.
- SignalRGB's background service was not counted.

## What this does not say

- SignalRGB does a lot more: it comes with plugins for many more devices, has an online library and controls fans. Part
  of the difference is that.
- **Graphics card:** not in the table, because the two used different ones. With the window in front, bloodrgb used about
  7% of the small Radeon and SignalRGB about 1% of the RTX 5080. In the tray both used none.
- It is one PC. Other devices, plugins and effects give other numbers.
