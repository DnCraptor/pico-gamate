# pico-gamate

**Bit Corporation Gamate emulator for RP2040 / RP2350 MURMULATOR systems
and compatible boards.**

`pico-gamate` runs Gamate software directly on Raspberry Pi Pico / Pico 2
(RP2040 / RP2350) hardware and provides several video and audio backends
intended for MURMULATOR-style retro-computer hardware.

Current version: **3.2.5**

## Builds

A release has a file for every line of this table and every video and sound
output in it: `<prefix>-gamate-<video>-<sound>-<version>.uf2`.

| Prefix | Board | Chip | Video | Sound |
| --- | --- | --- | --- | --- |
| `m1p1` | MURMULATOR 1.x | RP2040 | HDMI, VGA, TV-SOFT | I2S, PWM, AY-3-8910 |
| `m1p2` | MURMULATOR 1.x | RP2350 | the same | the same |
| `m2p1` | MURMULATOR 2.0 | RP2040 | the same | the same |
| `m2p2` | MURMULATOR 2.0 | RP2350 | the same | the same |
| `PCp1` | Olimex RP2040-PICO-PC | RP2040 | HDMI | PWM |
| `PCp2` | Olimex RP2040-PICO-PC | RP2350 | HDMI | PWM |
| `z0p2` | Waveshare RP2350-PiZero | RP2350B | HDMI | I2S, PWM |

- Video: `HDMI`, `VGA`, `TV-SOFT` (software-generated composite TV output).
- Sound: `I2S` - TDA1387 (PCM5102A on the PiZero); `PWM` - no DAC;
  `AY-3-8910` - HWAY, a hardware AY-3-8910 / TurboSound.
- The build type is `Release`.
- Releases use the recorded launcher revision (`-DLAUNCHER_FOLLOW_MAIN=OFF`).
- Obsolete and not built any more: `I2S_CS4334` and `m1p2launcher`.

MURMULATOR Ultimate v2.x uses the MURMULATOR 1.x pinout and therefore
uses the `m1` firmware prefix.

## TODO:

Not in the releases:

- [ ] TV (`-DTV=ON`: R, G, B and sync at the line rate of a TV, for an RGB
  input; the composite output is TV-SOFT): the game is drawn in one tint.
  `drivers/tv/tv.c:496` takes `pixel >> 6`, and a pixel is a shade (2 bits)
  with a ghosting level (5 bits) under it. The picture is drawn without
  `shift_y` and the height of the buffer (`drivers/tv/tv.c:490`), so the lines
  below 150 come from the memory behind the frame. On MURMULATOR 2.0 the
  output is on GP6..13 (`drivers/tv/tv.h:8`), the pins of the SD card, the
  PSRAM and the sound; the connector is on GP12..19. NTSC only.
- [ ] TFT (`-DTFT=ON`, ST7789 and ILI9341): wrong colours of every built-in
  palette. `RGB888()` gives RGB565 in this build
  (`drivers/st7789/st7789.h:34`), and `apply_rgb()` takes the value of
  `src/main.cpp:1911` apart as 24 bits. `lcd_set_window()` never writes the
  high bytes of the columns (`drivers/st7789/st7789.c:105`). The SPI clock is
  clk_sys / 6 (`drivers/st7789/st7789.c:32`), 63 MHz at 378 MHz.
- [ ] TV and TFT have no scaling (160x150, 1:1), no gray lines, no backplane
  and no Demo title, countdown and REC timer.
- [ ] Olimex PICO-PC with VGA and TV-SOFT: they do not build, pico-launcher
  has only HDMI for this board. Its audio jack is PWM.
- [ ] Waveshare RP2350-PiZero with VGA and TV-SOFT: the board has only an
  HDMI connector. Waveshare RP2040-PiZero (`z0p1`): pico-launcher has no
  profile for it.
- [ ] `build-all-rp2350.bat` is older than the launcher inside the firmware:
  it asks for the PICO-PC and the PiZero with VGA and TV-SOFT and for
  `I2S_CS4334`, and knows nothing of RP2040.

## Features

-   Bit Corporation Gamate emulation
-   SD-card cartridge browser
-   PS/2 keyboard support
-   NES gamepad support
-   VGA output
-   HDMI output
-   software-generated PAL/NTSC composite output (**TV-SOFT**)
-   PWM audio
-   I2S audio
-   hardware AY-3-8910 / TurboSound output
-   QSPI PSRAM support on supported RP2350 boards
-   Demo mode with automatic cartridge switching
-   photographic Gamate backplane in native-scale display modes
-   configurable display scaling and gray-line effects on supported
    digital/RGB modes
-   persistent emulator settings
-   per-game palette presets and random custom palettes
-   input recording and playback by emulated frame (`.gmr`)
-   save-state-linked recording timelines with rewind and branching

## Video output

### VGA

VGA is the standard RGB output for MURMULATOR hardware.

The emulator provides several presentation modes, including a
native-scale Gamate framebuffer inside a photographic console backplane.
Gray-line simulation is available in the applicable scaled modes.

### HDMI

HDMI output is supported through the RP2350 video implementation.

The current renderer includes native/aspect presentation using the
Gamate backplane as well as a full-screen 4:3 presentation. Gray-line
simulation is available in the applicable mode.

### TV-SOFT

`TV-SOFT` generates composite PAL/NTSC video in software and is distinct
from the old `TV` backend.

Two display modes are available:

-   **4:3** --- the 160×150 Gamate image is expanded to the full logical
    320×240 picture.
-   **1:1** --- the original 160×150 framebuffer is displayed without
    geometric scaling inside the Gamate backplane.

The selected PAL/NTSC standard and the TV-SOFT `Colors` option are stored in the emulator settings.

## Audio

The release is built with three audio configurations:

-   **PWM** --- direct PWM audio; no external I2S DAC is required.
-   **I2S** --- external I2S DAC output (TDA1387).
-   **AY-3-8910** --- hardware AY-3-8910 / TurboSound output.

The I2S implementation includes underrun handling intended to keep the
audio stream stable even under the relatively high interrupt load of
TV-SOFT.

On MURMULATOR 2, PWM stereo uses GP10/GP11. This avoids GP8, which is the
RP2350A QSPI PSRAM CS1 pin. The PWM backend now derives its output pins
from `AUDIO_PWM_PIN`, while I2S continues to use the board-specific
`AUDIO_DATA_PIN` / `AUDIO_CLOCK_PIN` pair.

Hardware AY-3-8910 / TurboSound output now derives the 74xx595 data and
clock/latch wiring from the board audio-pin definitions instead of fixed
MURMULATOR 1 GPIO numbers, so the same code follows the MURMULATOR 2
pinout correctly.

## Cartridge storage

Cartridges are selected from the SD-card browser.

On supported RP2350 boards with QSPI PSRAM, cartridge ROM data can be
placed in PSRAM. The firmware detects and initializes the external PSRAM
where the board configuration provides it.

Flash programming avoids erase/program operations for sectors whose
contents are already unchanged, reducing unnecessary flash writes. Changed
sectors are verified after programming. A missing, empty, incomplete, too
large, or unsuccessfully verified cartridge is reported as a load failure
instead of being accepted as the current ROM.

## Demo mode

Demo mode automatically loads cartridges in sequence and advances to the
next game after a configurable interval. The selected duration is stored
in the emulator settings.

Available game durations:

-   15 seconds
-   30 seconds
-   45 seconds
-   1 minute
-   2 minutes
-   3 minutes
-   5 minutes
-   10 minutes

Demo mode shows a countdown of the remaining time for the current game.
The cartridge name can also appear in the bottom title strip; the **Demo
name OSD** setting controls whether that name is shown, independently of
the countdown.

If a cartridge cannot be loaded, Demo mode briefly shows the error, skips
that cartridge, and continues with the next one. Entering the cartridge
browser clears the active Demo state so a non-Demo return to the browser
cannot leave Demo mode latched.

Demo mode can be started from the emulator menu (it plays the directory of
the running cartridge, or the one the browser shows) or with **B** in the
browser (the directory shown).

## Cartridge browser controls

The file browser and the SD, keyboard and gamepad services come from the
`launcher` submodule (pico-launcher Common), as in the Game Boy and
WonderSwan emulators. USB gamepads (XInput, DualShock 4 / DualSense, HID pads) are read by Common too and act as an SNES pad on port 1.
Murmulator I2C joysticks on the NES connector (Wii, PCF8574/PCF8575 and MCP23017 button boards, NES and SEGA pads through them) are found at power-on and read the same way.
Select a `.bin` cartridge and use:

-   **Enter / Start:** load and run the selected cartridge normally.
-   **R:** load the selected cartridge and start a new recording.
-   **P:** load the selected cartridge and play its saved recording.
-   **B / X** (A / Z with Swap AB): Demo mode of this directory.
-   **Select / Backspace / Esc:** back to the loaded cartridge.
-   **F10 / Start+Select:** settings (over a running game: then the game).
-   **PageUp / PageDown, Home / End, F1 help, F3 / F4 view / edit, F8 delete.**
-   **A `.uf2` file:** flashed by the launcher. When the launcher started
    this firmware, it gets control at once (settings saved, SD unmounted,
    reset). Otherwise (flashed by BOOTSEL) the copy of the launcher inside
    this firmware (RP2040 and RP2350) is used: it stays in the lower flash and
    is copied to the top 256 KB only when a `.uf2` is chosen, where it flashes
    the file; starting the emulator writes nothing there (as pico-nes). The
    top flash is identified first: Murmulator OS / MOS2 is kept (run the
    `.uf2` from the OS or by BOOTSEL), unknown data is overwritten only after
    a "Yes". A cartridge in flash never reaches the last 260 KB of the chip;
    its size is read from the JEDEC ID.

The normal in-game mapping of keyboard `P` to button `B` remains in effect
outside the browser.

## Input recording and playback

The **R** and **P** commands operate on recordings stored in:

```text
/.config/gamate/replay/<rom-filename>.gmr
```

A new recording replaces the previous `.gmr` for that cartridge. Playback
checks the ROM name and size against the recording header. The current
recording format is **version 2**; older version-1 recordings do not have
all three input sources and are not accepted by this version.

Recording stores changes in the keyboard, first-controller and
second-controller input masks, each indexed by **emulated frame** rather
than wall-clock time. During playback, the saved events drive the emulated
Gamate input instead of live gameplay input. After the recorded end, live
input resumes. Menu and emulator keyboard shortcuts remain available.

The existing title OSD displays `REC HH:MM:SS` only while recording. The
timer uses emulated frames at 60 frames per displayed second. Playback does
not add a `PLAY` label; Demo mode keeps its countdown and optional title.

Every 60 emulated frames, the recording header is checkpointed and the
file synchronized to the SD card. A normal recording stop also finalizes
the file. An abrupt reset or loss of power may still lose events since the
last successful checkpoint.

## Save states and replay timeline

From the keyboard, use **Ctrl+F1** through **Ctrl+F8** to quick-save and
**Alt+F1** through **Alt+F8** to quick-load the corresponding slot.
The menu also provides save-state operations.

Save states are stored in `/.config/gamate/` rather than the cartridge
folder `/GAMATE/`. Slot zero uses `<rom-filename>.save`; numbered slots use
`<rom-filename>_<slot>.save`. Previously saved states in `/GAMATE/` must
be moved manually to the new directory if they are still needed.

During recording, a save state also stores the recording session ID,
emulated frame, file offset and source input state. Loading a state from
**the same recording session** restores the recording position and
truncates the abandoned future of the `.gmr` file so play can continue
along a new branch. Quick-save does not stop recording or clear `REC`.
Older save-state files without a matching replay trailer can still hold
normal emulation state, but cannot resume the current recording timeline.
Quick-save/load does not remount FatFs while a movie file is open.

## Emulator keyboard shortcuts

-   **F1 … F4:** a new random colour of one shade (RGB0 … RGB3); nothing is
    saved or linked, the Palette setting stays as it is.
-   **F6:** new random colours of all four shades on the fly; the Palette
    setting stays as it is, nothing is saved.
-   **F7:** new random colours as Palette: CUSTOM, saved for this game.
-   **F8:** save the current game's palette as its `.ini` preset.
-   **F9:** restore the default palette.
-   **F10:** cycle game, cartridge browser and settings.
-   **Ctrl+Home:** reset the system and restore the firmware's clock settings.
-   **Ctrl+Alt+Delete:** reset the system.

These F1-F10 actions use the keys without Ctrl or Alt. The quick-state
shortcuts above use Ctrl or Alt together with an F1-F8 key.

Gamepad **Start+Down** saves, **Start+Up** loads the current slot (as in
pico-nes). Hold the direction first, then press Start; Start, Up and Down
are hidden from the game until released.

A game's `.ini` palette applies to that cartridge only: the next one (in
Demo mode too) starts from the Palette setting again, and the settings
never take a game's colours.

## Settings menu

The same order as the other murmHandheld emulators: Return to game, Save
state / Load state, Reset to ROM select, Start recording game / Play
recording game (as R / P in the browser: the cartridge under the browser
cursor when the menu was opened from the browser, otherwise the running one), Demo game time, Demo name OSD, Start Demo, the
settings, Clocks, **Unlink all sticky game palettes** (every
`/.config/gamate/<game>.ini` is moved to `/.config/gamate/unlinked/`, kept on
the card) and **Hard Reset** last (Return to launcher with `/.firmware`).

## Activity LED

The built-in LED is on only while the SD card is accessed or the flash is
erased or programmed (a cartridge written to the flash, the settings and
saves on the card); XIP reads of the flash and the PSRAM do not light it.

## SD-card layout

```text
/GAMATE/<game>.bin                            Cartridge ROM
/.config/gamate/<game>.bin.save               Save state (slot 0)
/.config/gamate/<game>.bin_1.save             Save state (slot 1)
/.config/gamate/replay/<game>.bin.gmr          Input recording
/.config/gamate/<game>.ini                    Per-game palette preset
/.config/gamate/unlinked/<game>.ini           Unlinked by the menu
/.config/gamate/<platform>/<video>/emulator.cfg   Emulator settings
```

The program creates the necessary configuration and recording directories
when writing data. The ROM browser still reads `/GAMATE/`.

## Configuration format

The current settings format is **version 5**. It includes Demo duration,
TV-SOFT `Colors`, custom palette presets, and the optional Demo title OSD.
Version-4 settings are migrated on load with the new Demo-name option
enabled by default. Older formats and invalid or unexpectedly sized
settings files fall back to defaults. Settings are stored separately for
each platform and video backend; a complete write and successful file close
are required when saving them.

## Clocks

The Clocks screen selects the CPU clock, RP2350 core voltage (Auto or
1.30 to 1.80 V), flash clock limit (RP2350) or divider (RP2040), and
PSRAM clock limit when PSRAM is present. The actual memory clock rates
are displayed below the settings. A/Start applies the selection while
running; B returns and saves successfully applied clocks. These values
are stored separately from emulator.cfg, in clocks.cfg in the same
platform/video directory. Firmware defaults are used before loading
this file. Ctrl+Home or holding Select at startup restores and saves
the defaults. Overclocking and overvoltage are outside rated operating
conditions and may cause instability or damage.

F10 stops any active recording/playback before the ROM browser remounts
the SD card, as in pico-gameboy. Demo timers are paused across the
browser/settings visit when the same game is resumed.

## Building

The project uses the Raspberry Pi Pico SDK 2.2.0 and CMake. Initialize the
pinned `launcher` submodule first:

```sh
git submodule update --init --recursive
```

Configure then checks out the current pico-launcher `main` in `launcher/`
(CMake option `LAUNCHER_FOLLOW_MAIN`, ON by default), so a launcher change
needs no new submodule revision here. Without network or with local changes
in `launcher/` the build uses what is checked out; `-DLAUNCHER_FOLLOW_MAIN=OFF`
builds the recorded revision (release builds).

`CMakeLists.txt` provides these build options:

``` text
PICO_PLATFORM   rp2040 | rp2350
PICO_BOARD      murmulator | murmulator2 | olimex-pico-pc | waveshare_rp2350_pizero
VGA
HDMI
SOFTTV
I2S
HWAY
```

Only one video backend and one audio configuration should be selected
for a release build; PWM is selected when I2S and HWAY are off.

Example configuration:

``` bat
cmake -S . -B build\m1-vga-pwm -G Ninja ^
  -DPICO_PLATFORM=rp2350 ^
  -DPICO_BOARD=murmulator ^
  -DLAUNCHER_FOLLOW_MAIN=OFF ^
  -DVGA=ON ^
  -DHDMI=OFF ^
  -DSOFTTV=OFF ^
  -DI2S=OFF ^
  -DHWAY=OFF
cmake --build build\m1-vga-pwm
```

Generated binaries are placed under:

``` text
bin/Release/
```

## Firmware file names

`<prefix>-gamate-<video>-<sound>-<version>.uf2`; the prefixes, the video and
the sound outputs are listed in "Builds". Examples:

``` text
m1p1-gamate-TV-SOFT-PWM-3.2.5.uf2
m1p2-gamate-VGA-AY-3-8910-3.2.5.uf2
m2p2-gamate-HDMI-I2S-3.2.5.uf2
z0p2-gamate-HDMI-PWM-3.2.5.uf2
```

## Installing firmware

Put the board into its USB bootloader mode (BOOTSEL), connect it to the
computer, and copy the appropriate `.uf2` file to the exposed mass-storage
device.

Choose the firmware whose board, video, and audio suffixes match the
hardware configuration.

## Default hardware pin assignments

The current top-level build defines:

  Function                     GPIO
  -------------------------- ------
  SD SPI0 CS                      5
  SD SPI0 SCK                     2
  SD SPI0 MOSI                    3
  SD SPI0 MISO                    4
  PS/2 keyboard first GPIO        0
  NES CLK                        14
  NES DATA                       16
  NES LAT                        15
  VGA base GPIO                   6
  HDMI base GPIO                  6

Board-specific definitions may add or override hardware details,
including RP2350 QSPI PSRAM configuration.

## Source tree

``` text
boards/                 board definitions
drivers/audio/          audio backend
drivers/fatfs/          FAT filesystem support
drivers/graphics/       common graphics interface
drivers/hdmi/           HDMI output
drivers/nespad/         NES controller
drivers/ps2kbd/         PS/2 keyboard
drivers/sdcard/         SD-card interface
drivers/tv-software/    PAL/NTSC TV-SOFT output
drivers/vga-nextgen/    VGA output
src/                    emulator and UI
```

Some legacy backends remain in the source tree but are not part of the
current release matrix.

## Release notes

See [`release-notes.md`](release-notes.md) for the changes in the
current release.

## Notes

This project is aimed at physical RP2040 / RP2350 MURMULATOR hardware. Select the
firmware variant that matches the actual board pinout and installed
video/audio hardware.

The `m1` prefix is also used for **MURMULATOR Ultimate v2.x**, because
that hardware follows the MURMULATOR 1.x pinout.
