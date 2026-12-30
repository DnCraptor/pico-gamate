# pico-gamate 3.2.5 --- Release Notes

First release since v.3.1.2, for wide testing: there is a build for every supported board, video and sound output, now for RP2040 too. Most of them have not been on real hardware yet, so a report "works" helps as much as a bug.

**По-русски — ниже.**

## What is new since v.3.1.2

- **RP2040** (Pico): builds for Murmulator 1.x, Murmulator 2.0 and Olimex RP2040-PICO-PC.
- **File browser of pico-launcher** is inside the firmware: another `.uf2` can be flashed from the SD card by it. Murmulator OS / MOS2 in the top of the flash is kept.
- **Input**: USB gamepads (XInput, DualShock 4, DualSense, HID) and murmulator I2C joysticks (Wii, PCF8574 / PCF8575 and MCP23017 button boards, NES and SEGA pads through them).
- **Menu**: the order of the other murmHandheld emulators. `F10` goes game / cartridge browser / settings. "Start recording game" / "Play recording game", quick save / load from the gamepad (`START+DOWN` / `START+UP`), "Unlink all", "Hard Reset".
- **Palette**: `F1`..`F4` give a new random colour to one shade, `F6` to all four, `F7` saves them for the game. A palette saved for one game no longer sticks to the next one.
- **Overclocking**: the flash clock is set and shown; `Ctrl+Home` restores the clock settings of the firmware.
- **TV-SOFT on RP2040**: there is a picture, and PAL is stable.
- **Activity LED**: on only while the SD card is accessed or the flash is written.
- **Waveshare RP2350-PiZero**: flashing the `.uf2` no longer touches the end of the flash, where the launcher or Murmulator OS lives.
- Fixes: Demo hung at its first cartridge; START+SELECT closed the menu it opened; a ROM written to the flash never reaches its last 260 KB, whatever the size of the chip.

All changes by version: [CHANGELOG](https://github.com/DnCraptor/pico-gamate/blob/v.3.2.5/CHANGELOG.md). Keys and menu: [README](https://github.com/DnCraptor/pico-gamate/blob/v.3.2.5/README.md).

## Which file

| Prefix | Board and chip |
|---|---|
| `m1p1` | Murmulator 1.x, RP2040 (Pico) |
| `m1p2` | Murmulator 1.x, RP2350 (Pico 2) |
| `m2p1` | Murmulator 2.0, RP2040 (Pico) |
| `m2p2` | Murmulator 2.0, RP2350 (Pico 2) |
| `PCp1` | Olimex RP2040-PICO-PC, RP2040 |
| `PCp2` | Olimex RP2040-PICO-PC, RP2350 |
| `z0p2` | Waveshare RP2350-PiZero |

The name of a file is `<board>-gamate-<video>-<sound>-3.2.5.uf2`:

- **video**: `HDMI`, `VGA`, `TV-SOFT` (composite);
- **sound**: `I2S` for TDA1387 (PCM5102 on the PiZero), `PWM` without a DAC, `AY-3-8910` for a hardware AY-3-8910 / TurboSound.

The Olimex board has HDMI with PWM, the PiZero has HDMI with I2S or PWM.

## In a report, please give

1. The full name of the file.
2. The board, the chip, the DAC, the monitor or TV, and whether there is a PSRAM.
3. The game and what happens; a photo or a video helps.

## По-русски

Первый релиз после v.3.1.2, для широкого тестирования: собраны все поддерживаемые платы, видео- и звуковые выходы, теперь и для RP2040. Большинство сборок ещё не запускали на железе, поэтому отзыв «работает» полезен не меньше, чем найденная ошибка.

**Что нового**

- **RP2040** (Pico): сборки для Murmulator 1.x, Murmulator 2.0 и Olimex RP2040-PICO-PC.
- **Файловый браузер pico-launcher** внутри прошивки: из него можно прошить другой `.uf2` с SD-карты. Murmulator OS / MOS2 в конце флеша не затирается.
- **Управление**: USB-геймпады (XInput, DualShock 4, DualSense, HID) и I2C-джойстики murmulator (Wii, платы кнопок на PCF8574 / PCF8575 и MCP23017, через них джойстики NES и SEGA).
- **Меню**: порядок пунктов как в остальных эмуляторах murmHandheld. `F10` переключает игру, браузер картриджей и настройки. «Start recording game» / «Play recording game», быстрые сохранение и загрузка с геймпада (`START+DOWN` / `START+UP`), «Unlink all», «Hard Reset».
- **Палитра**: `F1`..`F4` дают новый случайный цвет одному оттенку, `F6` — всем четырём, `F7` сохраняет их для игры. Палитра, сохранённая для одной игры, больше не переходит на следующую.
- **Разгон**: частота флеша настраивается и показывается; `Ctrl+Home` возвращает настройки частот прошивки.
- **TV-SOFT на RP2040**: картинка есть, PAL стабилен.
- **Индикатор активности**: светится только при обращении к SD-карте и записи во флеш.
- **Waveshare RP2350-PiZero**: прошивка `.uf2` больше не задевает конец флеша, где стоит лаунчер или Murmulator OS.
- Исправления: демо зависало на первом картридже; START+SELECT закрывал меню, которое сам открыл; ROM, записываемый во флеш, не доходит до его последних 260 КБ при любом размере микросхемы.

**Какой файл брать**: префикс платы — в таблице выше, дальше видео и звук. `I2S` — для TDA1387 (на PiZero — PCM5102), `PWM` — без ЦАП, `AY-3-8910` — для аппаратного AY-3-8910 / TurboSound. Для платы Olimex — HDMI с PWM, для PiZero — HDMI с I2S или PWM.

**В отзыве укажите**

1. Полное имя файла.
2. Плату, чип, ЦАП, монитор или телевизор, есть ли PSRAM.
3. Игру и что происходит; фото или видео очень помогут.
