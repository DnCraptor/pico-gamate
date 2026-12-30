# v3.2.5

First release since v3.1.2, for wide testing: builds for every supported board, video and sound output, RP2040 too (README, "Builds").

- Waveshare RP2350-PiZero (`z0p2`): the `.uf2` no longer writes a block to the last sector of the flash. Flashed by BOOTSEL it made the top flash "unknown data" for the launcher, and a launcher or Murmulator OS standing there lost that sector

# v3.2.4

- The launcher is no longer written to the top flash when the emulator starts: it stays inside the firmware and is copied there only to flash another `.uf2` chosen in the browser (as pico-nes; pico-launcher ce9395a)
- The top flash is checked first: Murmulator OS / MOS2 is kept, unknown data is overwritten only after a "Yes"
- "Return to launcher" only when a launcher started the firmware (a `/.firmware` left on the card is ignored after flashing by BOOTSEL)
- ROMs in flash: the size of the chip is read from its JEDEC ID and the last 260 KB are never written (before: no limit by the real size)
- RP2040, TV-SOFT: a stable PAL picture (the line loop was at the edge of the 64 us line); the Demo bar (title, countdown) is no longer shown twice
- fix: START+SELECT closed the menu it opened
- The Olimex PICO-PC build is named "Gamate" in its binary info (it said "Watara Supervision")

# v3.2.3

- RP2040: the launcher inside the firmware, as on RP2350
- fix: no TV-SOFT picture on RP2040 (the line handler was too slow for the 64 us line and the TV lost sync)

# v3.2.2

- USB gamepads (XInput, DualShock 4 / DualSense, HID pads) act as an SNES pad
- Murmulator I2C joysticks on the NES connector: Wii, PCF8574 / PCF8575 and MCP23017 button boards, NES and SEGA pads through them
- fix: Demo hung the Pico at its first cartridge (the core 0 stack ran into the HDMI pointers)

# v3.2.1

- Activity LED: on only while the SD card is accessed or the flash is erased or programmed

# v3.2.0

- pico-launcher inside the firmware: its file browser and its SD, keyboard and gamepad services (the `launcher` submodule)
- The settings menu in the order of the other murmHandheld emulators: "Start recording game" / "Play recording game", quick save / load, "Unlink all", "Hard Reset"; `F1`..`F4`, `F6`, `F7`
- The palette saved for one game no longer sticks to the next one

# v3.1.3 .. v3.1.5

- `F10`: game / cartridge browser / settings; `Ctrl+Home`: reset and restore the clock settings of the firmware
- Overclocking improved; the flash clock is set and shown; RXDELAY adjusted

# v3.1.2

- Added per-ROM `.gmr` input recording (`R`) and playback (`P`) in the file browser while preserving the regular Demo command and in-game key mappings.
- Added frame-indexed capture of keyboard, first gamepad and second gamepad events, with live game input bypassed during replay.
- Added the `REC HH:MM:SS` recording indicator using the existing title OSD; playback has no additional overlay.
- Added periodic replay-header checkpoints and SD-card synchronization every 60 emulated frames to reduce loss after reset.
- Extended quick-save states with replay session, frame and file position information; matching quick-load truncates the abandoned branch and continues recording.
- Moved save-state files to `/.config/gamate/` and replay files to `/.config/gamate/replay/`; existing states in `/GAMATE/` require manual relocation.
- Removed repeated FatFs remounts from quick save/load to preserve open replay files and recording continuity.
- Added an optional Demo title OSD, a Demo countdown, and settings-format version 5 with migration of version-4 settings.
- Improved PSRAM/QMI startup and reset handling and fixed PIO TX-FIFO backpressure for hardware AY audio.
- Documented palette shortcuts (F6-F9), F10 browser access, replay controls, save paths and the 3.1.2 release matrix.

# v1.0.0

- Everything is working
