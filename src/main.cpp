#pragma GCC optimize("Ofast")

#ifdef PICO_RP2350
#include <hardware/regs/qmi.h>
#include <hardware/structs/qmi.h>
#endif

#include <cstdio>
#include <cstring>
#include <strings.h>
#include <pico.h>
#include <pico/stdlib.h>
#include <pico/multicore.h>
#include <hardware/clocks.h>
#include <hardware/vreg.h>
#include <hardware/flash.h>
#include <hardware/watchdog.h>

#include <graphics.h>
#include "audio.h"
#include "main.h"
#include "psram.h"
#include "activity_led.h"
#include "clocks.h"

#include "nespad.h"
#include "ff.h"
#include "browser_api.h"
#include "resident_services.h"
#include "resident_keyboard.h"
#include "launcher_client.h"
#include "resident_high.h"
#if CH_EMBEDDED_RESIDENT
#include <pico/runtime_init.h>
#include "resident_activate_hw.h"
#include "resident_direct_boot.h"
#endif
#include "ui/ui_input.h"
#include "ui/ui_widgets.h"

#include "m6502/m6502.h"
#include "gamate/vdp.h"
#include "gamate/bios.h"
#include "emu2149/emu2149.h"
#include "hway/AY_PIO_595.h"

#define HOME_DIR "\\GAMATE"
extern "C" const uint8_t __flash_binary_end[];
extern "C" char __flash_binary_start;
#define FLASH_TARGET_OFFSET (((((uintptr_t)__flash_binary_end - XIP_BASE) / FLASH_SECTOR_SIZE) + 4) * FLASH_SECTOR_SIZE)

/* pico-launcher: the Resident that started this image (if any) owns the
   firmware flash; a .uf2 chosen in the browser is handed over to it. */
static ch_launcher_owner_t launcher_owner;
#if CH_EMBEDDED_RESIDENT
extern "C" const uint32_t __vectors[];
extern "C" void ch_application_menu_entry(void);
static ch_install_result_t launcher_install_result = CH_INSTALL_DENIED;
static bool launcher_install_failed; // reported by the browser
#if PICO_RP2040
/* RP2040 has no ROM boot record: direct is this image's own SDK BOOT2 in
   sector zero (an installed Resident's BOOT2 vectors to 0x10FC0100). */
static bool gamate_direct_boot() {
    return ch_direct_boot_matches_p1((uintptr_t)&__flash_binary_start, (uintptr_t)__vectors,
        (const uint8_t *)XIP_BASE, (uintptr_t)__ch_resident_bundle_start__,
        (uintptr_t)&ch_application_menu_entry);
}
#else
static boot_info_t launcher_boot_info;
static bool launcher_boot_info_valid;

// Capture the ROM's original boot route before SDK bootrom reset or any
// emulator initialization. No flash write or high-XIP probe at this stage.
static void gamate_capture_boot_info() {
    launcher_boot_info_valid = rom_get_boot_info(&launcher_boot_info);
}
PICO_RUNTIME_INIT_FUNC_RUNTIME(gamate_capture_boot_info, "00040");

static bool gamate_direct_boot() {
    return ch_direct_boot_matches(launcher_boot_info_valid, launcher_boot_info.boot_type,
        launcher_boot_info.partition, launcher_boot_info.tbyb_and_update_info,
        launcher_boot_info.reboot_params[0], (uintptr_t)&__flash_binary_start,
        (uintptr_t)__vectors, (const uint8_t *)__vectors,
        (uintptr_t)__ch_resident_bundle_start__, (uintptr_t)&ch_application_menu_entry);
}
#endif

/* The Resident stays in this image. When another firmware is chosen in the
   browser, it leaves an order and resets; here, before anything else uses the
   flash, the Resident is copied to the top and gets control to flash the UF2.
   What is already there is identified first (gamate_browser_firmware() asks).
   An ordinary start writes nothing to the top flash (as pico-nes). */
static void __noinline gamate_run_install_order() { // not inlined: main() keeps no frame of it
    const ch_install_order_t order = ch_launcher_take_install();
    if (!order.pending) return;
    launcher_install_failed = true; // success never returns
    if (launcher_owner.command || !gamate_direct_boot()) return;
    // One temporary internal SRAM sector, not the core0 stack.
    auto *sector = (uint32_t *)malloc(CH_BUNDLE_SECTOR_SIZE);
    if (!sector) {
        launcher_install_result = CH_INSTALL_INVALID;
        return;
    }
    launcher_install_result = ch_resident_activate_request(CH_INSTALL_DIRECT,
        __vectors[1], CH_EMBEDDED_PROFILE, CH_EMBEDDED_VIDEO, CH_EMBEDDED_FLAGS, sector,
        order.overwrite_unknown, &order.hash);
    free(sector);
}
#endif
static const uintptr_t rom = XIP_BASE + FLASH_TARGET_OFFSET;


uint8_t * ROM = (uint8_t *) rom;

alignas(4) uint8_t RAM[1024] = { 0xFF };
extern uint8_t VRAM[16384];

static M6502 cpu;
static PSG psg;

static int bank0_offset = 0;
static int bank1_offset = 0x4000;
static uint8_t protection = 0;

char __uninitialized_ram(filename[256]);
static uint32_t __uninitialized_ram(rom_size) = 0;
static bool game_loaded = false;
static bool game_ini_linked = false;
static uint32_t game_load_generation = 0;
static bool rom_image_damaged = false;
static volatile bool render_ready = false;
#define CLOCKS_RESET_MAGIC 0x4B4C4352u
static volatile uint32_t __uninitialized_ram(clocks_reset_magic);

/* Common owns the one FATFS volume and keeps it mounted */
static inline FRESULT sd_mount() { return ch_services_sd_mount() ? FR_OK : FR_NOT_READY; }
bool reboot = false;
bool limit_fps = true;
semaphore vga_start_semaphore;

uint8_t SCREEN[150][160];

uint32_t rgb0;
uint32_t rgb1;
uint32_t rgb2;
uint32_t rgb3;

SETTINGS settings = {
    .version = 5,
    .swap_ab = false,
    .aspect_ratio = false,
    .gray_lines = 0,
    .ghosting = 4,
    .palette = 0,
    .save_slot = 0,
    .tba = 0,
    .rgb0 = 0xCCFFFF,
    .rgb1 = 0xFFB266,
    .rgb2 = 0xCC0066,
    .rgb3 = 0x663300,
    .instant_ignition = false,
    .gray_level = 1,
    .tv_system = 0,
    .demo_duration = 0,
    .color_mode = true,
    .preset_rgb0 = 0,
    .preset_rgb1 = 0,
    .preset_rgb2 = 0,
    .preset_rgb3 = 0,
    .demo_name = true
};

typedef struct input_bits_s {
    bool a: true;
    bool b: true;
    bool select: true;
    bool start: true;
    bool right: true;
    bool left: true;
    bool up: true;
    bool down: true;
} input_bits_t;

typedef struct kbd_s {
    input_bits_t bits;
    int8_t h_code;
} kbd_t;

static kbd_t keyboard = {
    .bits = { false, false, false, false, false, false, false, false },
    .h_code = -1
};
input_bits_t gamepad1_bits = { false, false, false, false, false, false, false, false };
static input_bits_t gamepad2_bits = { false, false, false, false, false, false, false, false };

bool swap_ab = false;

void nespad_tick() {
    ch_services_gamepad_poll();
    if (((nespad_state & DPAD_LEFT) && (nespad_state & DPAD_RIGHT)) ||
        ((nespad_state & DPAD_DOWN) && (nespad_state & DPAD_UP))
    ) {
        nespad_state = 0;
    }

    uint8_t controls_state = 0;

    if (settings.swap_ab) {
        gamepad1_bits.b = keyboard.bits.a || (nespad_state & DPAD_A) != 0;
        gamepad1_bits.a = keyboard.bits.b || (nespad_state & DPAD_B) != 0;
    } else {
        gamepad1_bits.a = keyboard.bits.a || (nespad_state & DPAD_A) != 0;
        gamepad1_bits.b = keyboard.bits.b || (nespad_state & DPAD_B) != 0;

    }

    gamepad1_bits.select = keyboard.bits.select || (nespad_state & DPAD_SELECT) != 0;
    gamepad1_bits.start = keyboard.bits.start || (nespad_state & DPAD_START) != 0;
    gamepad1_bits.up = keyboard.bits.up || (nespad_state & DPAD_UP) != 0;
    gamepad1_bits.down = keyboard.bits.down || (nespad_state & DPAD_DOWN) != 0;
    gamepad1_bits.left = keyboard.bits.left || (nespad_state & DPAD_LEFT) != 0;
    gamepad1_bits.right = keyboard.bits.right || (nespad_state & DPAD_RIGHT) != 0;


    if (gamepad1_bits.up) controls_state|=0x08;
    if (gamepad1_bits.down) controls_state|=0x04;
    if (gamepad1_bits.left) controls_state|=0x02;
    if (gamepad1_bits.right) controls_state|=0x01;
    if (gamepad1_bits.a) controls_state|=0x20;
    if (gamepad1_bits.b) controls_state|=0x10;
    if (gamepad1_bits.start) controls_state|=0x80;
    if (gamepad1_bits.select) controls_state|=0x40;
    // if (gamepad1_bits.down) smsSystem|=INPUT_SOFT_RESET;
    // if (gamepad1_bits.down) smsSystem|=INPUT_HARD_RESET;
}

static bool isInReport(hid_keyboard_report_t const* report, const unsigned char keycode) {
    for (unsigned char i: report->keycode) {
        if (i == keycode) {
            return true;
        }
    }
    return false;
}

static volatile bool altPressed = false;
static volatile bool ctrlPressed = false;
static volatile uint8_t fxPressedV = 0;
static volatile uint8_t palette_shade_random_requested = 0; // F1..F4: one shade
static volatile bool palette_random_requested = false;
static volatile bool palette_random_persist_requested = false;
static volatile bool palette_save_requested = false;
static volatile bool palette_default_requested = false;
static volatile bool filebrowser_toggle_requested = false;
static bool browser_f10_menu = false;
static volatile bool browser_active = false;

enum replay_start_mode_t : uint8_t {
    REPLAY_START_NONE = 0,
    REPLAY_START_RECORD,
    REPLAY_START_PLAYBACK
};
static replay_start_mode_t replay_start_mode = REPLAY_START_NONE;

/* Ctrl+Alt+Del, Ctrl+Home, Hard Reset and the UF2 handoff: release QMI CS1,
   lower clk_sys and VREG, then the watchdog resets the board */
static void __no_inline_not_in_flash_func(gamate_safe_reset)() {
    watchdog_enable(100, true); // failsafe while releasing QMI and lowering clk_sys
#if PICO_RP2350
    /* From this point until reset nothing may start another PSRAM access. */
    save_and_disable_interrupts();
    gamate_psram_prepare_reset();

    /* Lower clk_sys only after CS1 has been released.  The existing M0
     * timing becomes more conservative when clk_sys is reduced. */
    set_sys_clock_khz(150000, false);
    vreg_set_voltage(VREG_VOLTAGE_1_10);
    sleep_ms(10);
#else
    set_sys_clock_khz(125000, false);
#endif
    watchdog_enable(10, true);
    while (true)
        tight_loop_contents();
}

void
__not_in_flash_func(process_kbd_report)(hid_keyboard_report_t const* report, hid_keyboard_report_t const* prev_report) {
    /* printf("HID key report modifiers %2.2X report ", report->modifier);
    for (unsigned char i: report->keycode)
        printf("%2.2X", i);
    printf("\r\n");
     */
    uint8_t h_code = -1;
    if ( isInReport(report, HID_KEY_0) || isInReport(report, HID_KEY_KEYPAD_0)) h_code = 0;
    else if ( isInReport(report, HID_KEY_1) || isInReport(report, HID_KEY_KEYPAD_1)) h_code = 1;
    else if ( isInReport(report, HID_KEY_2) || isInReport(report, HID_KEY_KEYPAD_2)) h_code = 2;
    else if ( isInReport(report, HID_KEY_3) || isInReport(report, HID_KEY_KEYPAD_3)) h_code = 3;
    else if ( isInReport(report, HID_KEY_4) || isInReport(report, HID_KEY_KEYPAD_4)) h_code = 4;
    else if ( isInReport(report, HID_KEY_5) || isInReport(report, HID_KEY_KEYPAD_5)) h_code = 5;
    else if ( isInReport(report, HID_KEY_6) || isInReport(report, HID_KEY_KEYPAD_6)) h_code = 6;
    else if ( isInReport(report, HID_KEY_7) || isInReport(report, HID_KEY_KEYPAD_7)) h_code = 7;
    else if ( isInReport(report, HID_KEY_8) || isInReport(report, HID_KEY_KEYPAD_8)) h_code = 8;
    else if ( isInReport(report, HID_KEY_9) || isInReport(report, HID_KEY_KEYPAD_9)) h_code = 9;
    else if ( isInReport(report, HID_KEY_A)) h_code = 10;
    else if ( isInReport(report, HID_KEY_B)) h_code = 11;
    else if ( isInReport(report, HID_KEY_C)) h_code = 12;
    else if ( isInReport(report, HID_KEY_D)) h_code = 13;
    else if ( isInReport(report, HID_KEY_E)) h_code = 14;
    else if ( isInReport(report, HID_KEY_F)) h_code = 15;
    keyboard.h_code = h_code;
    keyboard.bits.start = isInReport(report, HID_KEY_ENTER) || isInReport(report, HID_KEY_KEYPAD_ENTER);
    keyboard.bits.select = isInReport(report, HID_KEY_BACKSPACE) || isInReport(report, HID_KEY_ESCAPE) || isInReport(report, HID_KEY_KEYPAD_ADD);

    keyboard.bits.a = isInReport(report, HID_KEY_Z) || isInReport(report, HID_KEY_O) || isInReport(report, HID_KEY_KEYPAD_0);
    keyboard.bits.b = isInReport(report, HID_KEY_X) || (!browser_active && isInReport(report, HID_KEY_P)) ||
                      isInReport(report, HID_KEY_KEYPAD_DECIMAL);

    bool b7 = isInReport(report, HID_KEY_KEYPAD_7);
    bool b9 = isInReport(report, HID_KEY_KEYPAD_9);
    bool b1 = isInReport(report, HID_KEY_KEYPAD_1);
    bool b3 = isInReport(report, HID_KEY_KEYPAD_3);

    keyboard.bits.up = b7 || b9 || isInReport(report, HID_KEY_ARROW_UP) || isInReport(report, HID_KEY_W) || isInReport(report, HID_KEY_KEYPAD_8);
    keyboard.bits.down = b1 || b3 || isInReport(report, HID_KEY_ARROW_DOWN) || isInReport(report, HID_KEY_S) || isInReport(report, HID_KEY_KEYPAD_2) || isInReport(report, HID_KEY_KEYPAD_5);
    keyboard.bits.left = b7 || b1 || isInReport(report, HID_KEY_ARROW_LEFT) || isInReport(report, HID_KEY_A) || isInReport(report, HID_KEY_KEYPAD_4);
    keyboard.bits.right = b9 || b3 || isInReport(report, HID_KEY_ARROW_RIGHT)  || isInReport(report, HID_KEY_D) || isInReport(report, HID_KEY_KEYPAD_6);

    altPressed = (report->modifier & (KEYBOARD_MODIFIER_LEFTALT | KEYBOARD_MODIFIER_RIGHTALT)) != 0;
    ctrlPressed = (report->modifier & (KEYBOARD_MODIFIER_LEFTCTRL | KEYBOARD_MODIFIER_RIGHTCTRL)) != 0;

    const bool reset_clocks = ctrlPressed && !altPressed && isInReport(report, HID_KEY_HOME);
    if (reset_clocks || (altPressed && ctrlPressed && isInReport(report, HID_KEY_DELETE))) {
        if (reset_clocks) {
            clocks_reset_magic = CLOCKS_RESET_MAGIC;
            __dmb();
        }
        gamate_safe_reset();
    }
    if (browser_active) { // the browser of Common has its own keys
        fxPressedV = 0;
        return;
    }
    if (ctrlPressed || altPressed) {
        uint8_t fxPressed = 0;
        if (isInReport(report, HID_KEY_F1)) fxPressed = 1;
        else if (isInReport(report, HID_KEY_F2)) fxPressed = 2;
        else if (isInReport(report, HID_KEY_F3)) fxPressed = 3;
        else if (isInReport(report, HID_KEY_F4)) fxPressed = 4;
        else if (isInReport(report, HID_KEY_F5)) fxPressed = 5;
        else if (isInReport(report, HID_KEY_F6)) fxPressed = 6;
        else if (isInReport(report, HID_KEY_F7)) fxPressed = 7;
        else if (isInReport(report, HID_KEY_F8)) fxPressed = 8;
        fxPressedV = fxPressed;
    } else {
        static const uint8_t shade_keys[4] = { HID_KEY_F1, HID_KEY_F2, HID_KEY_F3, HID_KEY_F4 };
        for (uint8_t k = 0; k < 4; ++k)
            if (isInReport(report, shade_keys[k]) && !isInReport(prev_report, shade_keys[k]))
                palette_shade_random_requested = (uint8_t)(k + 1);
        if (isInReport(report, HID_KEY_F6) && !isInReport(prev_report, HID_KEY_F6))
            palette_random_requested = true;
        if (isInReport(report, HID_KEY_F7) && !isInReport(prev_report, HID_KEY_F7))
            palette_random_persist_requested = true;
        if (isInReport(report, HID_KEY_F8) && !isInReport(prev_report, HID_KEY_F8))
            palette_save_requested = true;
        if (isInReport(report, HID_KEY_F9) && !isInReport(prev_report, HID_KEY_F9))
            palette_default_requested = true;
        if (isInReport(report, HID_KEY_F10) && !isInReport(prev_report, HID_KEY_F10))
            filebrowser_toggle_requested = true;
    }
}



uint_fast32_t frames = 0;
uint64_t start_time;


i2s_config_t i2s_config;
#define AUDIO_FREQ 44100


static bool is_rom_filename(const char *name) {
    const char *dot = name ? strrchr(name, '.') : nullptr;
    return dot && !strcasecmp(dot, ".bin");
}

static bool demo_active = false;
/* The directory Demo plays: the browser's one, or the running cartridge's */
static char demo_dir[256] = HOME_DIR;
static char rom_dir[256] = HOME_DIR; // the directory of the loaded cartridge

static inline void update_palette();
static void randomize_custom_palette();
static void apply_game_palette_on_load();
static bool load_game_palette_ini();
static bool game_palette_ini_exists();

/* The ROM writer must restore XIP from SRAM after each SDK flash operation. */
static void __no_inline_not_in_flash_func(flash_write_sector)(uint32_t offset, const uint8_t* data) {
#if PICO_RP2350
    const uint32_t timing = qmi_hw->m[0].timing;
    const uint32_t rfmt = qmi_hw->m[0].rfmt;
    const uint32_t rcmd = qmi_hw->m[0].rcmd;
#endif
    flash_range_erase(offset, FLASH_SECTOR_SIZE);
#if PICO_RP2350
    qmi_hw->m[0].timing = timing;
    qmi_hw->m[0].rfmt = rfmt;
    qmi_hw->m[0].rcmd = rcmd;
    __asm volatile ("dsb; isb" ::: "memory");
#else
    clocks_flash_restore();
#endif
    flash_range_program(offset, data, FLASH_SECTOR_SIZE);
#if PICO_RP2350
    qmi_hw->m[0].timing = timing;
    qmi_hw->m[0].rfmt = rfmt;
    qmi_hw->m[0].rcmd = rcmd;
    __asm volatile ("dsb; isb" ::: "memory");
#else
    clocks_flash_restore();
#endif
}

/* The flash is an external chip: its size does not depend on the board
 * header, and PICO_FLASH_SIZE_BYTES is 16 MiB (the SDK write ceiling) once a
 * Resident is embedded.  Read it from the JEDEC ID (9Fh), as pico-nes and
 * pico-gameboy: the third ID byte is log2(capacity).  Called once in main(),
 * before the clocks change and core 1 starts.  An unknown ID counts as
 * 2 MiB, the smallest chip of these boards, so a cartridge is never written
 * past the real end of the chip. */
static size_t flash_bytes = 2u << 20;

static void __no_inline_not_in_flash_func(detect_flash_size)() {
    uint8_t tx[4] = { 0x9f, 0, 0, 0 };
    uint8_t rx[4] = { 0 };
    const uint32_t ints = save_and_disable_interrupts();
#if PICO_RP2350
    /* the SDK re-enters XIP with the boot-time QMI window-0 setup */
    const uint32_t timing = qmi_hw->m[0].timing;
    const uint32_t rfmt = qmi_hw->m[0].rfmt;
    const uint32_t rcmd = qmi_hw->m[0].rcmd;
#endif
    flash_do_cmd(tx, rx, sizeof tx);
#if PICO_RP2350
    qmi_hw->m[0].timing = timing;
    qmi_hw->m[0].rfmt = rfmt;
    qmi_hw->m[0].rcmd = rcmd;
    __asm volatile ("dsb; isb" ::: "memory");
#endif
    restore_interrupts(ints);
    /* 16 MiB is the XIP window of one chip select */
    if (rx[1] && rx[1] != 0xff && rx[3] >= 21 && rx[3] <= 24)
        flash_bytes = (size_t)1 << rx[3];
}

/* The top 260 KiB of the flash belong to the launcher or Murmulator OS: 256
 * KiB of code and, below it, the sector with the original start of this
 * firmware.  A cartridge never reaches them. */
static size_t flash_rom_capacity() {
    const size_t reserved = 260u * 1024u + FLASH_TARGET_OFFSET;
    return flash_bytes > reserved ? flash_bytes - reserved : 0;
}

/* FatFs objects of the loaders are static: core0 runs them from main's
   Demo path too (main + demo_load_next_rom + this), and their stack frames
   ran past the 4 KB SCRATCH_Y stack into the HDMI DMA pointers there. */
bool filebrowser_loadfile(const char pathname[256]) {
    UINT bytes_read = 0;
    static FIL file;

    constexpr int window_y = (TEXTMODE_ROWS - 5) / 2;
    constexpr int window_x = (TEXTMODE_COLS - 43) / 2;
    const auto show_load_error = [&](const char *message) {
        draw_text(message, window_x + 1, window_y + 2, 13, 1);
        sleep_ms(demo_active ? 1500 : 5000);
    };

    draw_window("Loading ROM", window_x, window_y, 43, 5);

    static FILINFO fileinfo;
    if (FR_OK != f_stat(pathname, &fileinfo) || fileinfo.fsize == 0) {
        show_load_error("ERROR: ROM not found or empty!");
        return false;
    }
    const uint32_t load_size = fileinfo.fsize;
    if (16384 - 64 << 10 < fileinfo.fsize) {
        show_load_error("ERROR: ROM too large! Canceled!!");
        return false;
    }

    draw_text("Loading...", window_x + 1, window_y + 2, 10, 1);
    sleep_ms(500);

    uint32_t total_read = 0;
    bool load_ok = false;

    if (gamate_psram_available() && gamate_psram_size() != 0) {
        if (fileinfo.fsize > gamate_psram_size()) {
            show_load_error("ERROR: ROM too large for PSRAM!");
            return false;
        }

        if (FR_OK == f_open(&file, pathname, FA_READ)) {
            rom_image_damaged = true; // a failed read can overwrite the running ROM
            uint8_t *dst = (uint8_t *)GAMATE_PSRAM_BASE;
            FRESULT read_result;
            do {
                read_result = f_read(&file, dst, 4096, &bytes_read);
                dst += bytes_read;
                total_read += bytes_read;
            }
            while (read_result == FR_OK && bytes_read != 0);
            load_ok = read_result == FR_OK && total_read == load_size;
            f_close(&file);
        }
    } else {
        // whole sectors are written; the top of the chip is not ours
        if (((load_size + FLASH_SECTOR_SIZE - 1) & ~(FLASH_SECTOR_SIZE - 1)) > flash_rom_capacity()) {
            show_load_error("ERROR: ROM too large for Flash!");
            return false;
        }
        if (FR_OK == f_open(&file, pathname, FA_READ)) {
            multicore_lockout_start_blocking();
            auto flash_target_offset = FLASH_TARGET_OFFSET;
            static uint8_t buffer[FLASH_SECTOR_SIZE] __aligned(4);
            FRESULT read_result;
            bool flash_verify_failed = false;

            do {
                memset(buffer, 0xff, sizeof(buffer));
                read_result = f_read(&file, buffer, sizeof(buffer), &bytes_read);
                total_read += bytes_read;

                if (read_result == FR_OK && bytes_read) {
                    const uint8_t *flash_data =
                        (const uint8_t *)(XIP_BASE + flash_target_offset);
                    if (memcmp(flash_data, buffer, sizeof(buffer)) != 0) {
                        rom_image_damaged = true;
                        const uint32_t ints = save_and_disable_interrupts();
                        flash_write_sector(flash_target_offset, buffer);
                        restore_interrupts(ints);

                        if (memcmp(flash_data, buffer, sizeof(buffer)) != 0) {
                            flash_verify_failed = true;
                            break;
                        }
                    }
                    flash_target_offset += FLASH_SECTOR_SIZE;
                }
            }
            while (read_result == FR_OK && bytes_read != 0);

            multicore_lockout_end_blocking();
            load_ok = !flash_verify_failed && read_result == FR_OK && total_read == load_size;
            f_close(&file);

            if (flash_verify_failed) {
                show_load_error("ERROR: Flash verify failed!");
                return false;
            }
        }
    }

    if (!load_ok) {
        show_load_error("ERROR: ROM load failed!");
        return false;
    }

    rom_image_damaged = false;
    rom_size = load_size;
    strcpy(filename, fileinfo.fname);
    snprintf(rom_dir, sizeof(rom_dir), "%s", pathname);
    if (char *slash = strrchr(rom_dir, '\\')) *slash = '\0';
    else rom_dir[0] = '\0';
    game_loaded = true;
    ++game_load_generation;
    apply_game_palette_on_load();
    return true;
}


extern "C" {
volatile uint8_t gamate_gray_lines = 0;
volatile uint8_t gamate_gray_level = 1;
volatile bool gamate_demo_title_visible = false;
volatile uint16_t gamate_demo_title_width = 0;
uint8_t gamate_demo_title_bitmap[8][316] = { 0 };
volatile bool gamate_demo_countdown_visible = false;
volatile uint8_t gamate_demo_countdown_width = 0;
uint8_t gamate_demo_countdown_bitmap[8][18] = { 0 };
}

static bool demo_requested = false;
static bool demo_advance_pending = false;
static uint64_t demo_game_started_at = 0;
static uint64_t demo_title_until = 0;
static char demo_current_name[79] = { 0 };
static uint8_t gray_lines_menu = 0;
static const uint16_t demo_seconds[] = { 15, 30, 45, 60, 120, 180, 300, 600 };

static void demo_prepare_title_bitmap(void) {
    gamate_demo_title_visible = false;
    memset(gamate_demo_title_bitmap, 0, sizeof(gamate_demo_title_bitmap));

    /* Display name only: strip the final extension and make file-name
     * underscores readable without changing demo_current_name itself. */
    const char *dot = strrchr(demo_current_name, '.');
    size_t len = dot ? (size_t)(dot - demo_current_name) : strlen(demo_current_name);
    if (len > 52) len = 52;
    gamate_demo_title_width = (uint16_t)(len * 6);

    for (size_t c = 0; c < len; ++c) {
        const char ch = demo_current_name[c] == '_' ? ' ' : demo_current_name[c];
        const uint8_t *glyph = &font_6x8[(uint8_t)ch * 8];
        for (int gy = 0; gy < 8; ++gy) {
            uint8_t bits = glyph[gy];
            uint8_t *dst = &gamate_demo_title_bitmap[gy][c * 6];
            for (int gx = 0; gx < 6; ++gx) {
                dst[gx] = bits & 1;
                bits >>= 1;
            }
        }
    }
}

static void demo_update_countdown(void) {
    static unsigned last_seconds = 0xffffffffu;
    gamate_demo_countdown_visible = false;
    if (!demo_active || !demo_game_started_at) {
        last_seconds = 0xffffffffu;
        return;
    }

    const uint8_t duration_index = settings.demo_duration < count_of(demo_seconds)
                                 ? settings.demo_duration : 0;
    const uint64_t duration_us = (uint64_t)demo_seconds[duration_index] * 1000000ull;
    const uint64_t elapsed_us = time_us_64() - demo_game_started_at;
    const uint64_t remaining_us = elapsed_us < duration_us ? duration_us - elapsed_us : 0;
    const unsigned seconds = (unsigned)((remaining_us + 999999ull) / 1000000ull);

    if (seconds == last_seconds) {
        gamate_demo_countdown_visible = gamate_demo_countdown_width != 0;
        return;
    }
    last_seconds = seconds;

    char text[4];
    snprintf(text, sizeof(text), "%03u", seconds);
    const size_t len = strlen(text);
    gamate_demo_countdown_width = (uint8_t)(len * 6);
    memset(gamate_demo_countdown_bitmap, 0, sizeof(gamate_demo_countdown_bitmap));
    for (size_t c = 0; c < len; ++c) {
        const uint8_t *glyph = &font_6x8[(uint8_t)text[c] * 8];
        for (int gy = 0; gy < 8; ++gy) {
            uint8_t bits = glyph[gy];
            uint8_t *dst = &gamate_demo_countdown_bitmap[gy][c * 6];
            for (int gx = 0; gx < 6; ++gx) {
                dst[gx] = bits & 1;
                bits >>= 1;
            }
        }
    }
    gamate_demo_countdown_visible = gamate_demo_countdown_width != 0;
}

static bool demo_load_next_rom(const char *after_name) {
    if (FR_OK != sd_mount())
        return false;

    char after[79] = { 0 };
    if (after_name && after_name[0]) {
        strncpy(after, after_name, sizeof(after) - 1);
        after[sizeof(after) - 1] = '\0';
    }

    while (true) {
        static DIR dir; // static: see filebrowser_loadfile
        static FILINFO info;
        if (FR_OK != f_opendir(&dir, demo_dir))
            return false;

        char best[79] = { 0 };
        while (f_readdir(&dir, &info) == FR_OK && info.fname[0] != '\0') {
            if (info.fattrib & AM_DIR)
                continue;
            if (!is_rom_filename(info.fname))
                continue;
            if (after[0] && strcmp(info.fname, after) <= 0)
                continue;
            if (!best[0] || strcmp(info.fname, best) < 0) {
                strncpy(best, info.fname, sizeof(best) - 1);
                best[sizeof(best) - 1] = '\0';
            }
        }
        f_closedir(&dir);

        if (!best[0])
            return false;

        static char pathname[256];
        snprintf(pathname, sizeof(pathname), "%s\\%s", demo_dir, best);
        if (!filebrowser_loadfile(pathname)) {
            strncpy(after, best, sizeof(after) - 1);
            after[sizeof(after) - 1] = '\0';
            continue;
        }

        strncpy(demo_current_name, best, sizeof(demo_current_name) - 1);
        demo_current_name[sizeof(demo_current_name) - 1] = '\0';
        demo_prepare_title_bitmap();
        demo_game_started_at = time_us_64();
        demo_title_until = demo_game_started_at + 10000000ull;
        gamate_demo_title_visible = settings.demo_name && gamate_demo_title_width != 0;
        demo_update_countdown();
        return true;
    }
}

/* ------------------------------------------------------------------------
 * The file browser of pico-launcher Common: cartridges, R/P recording, the
 * settings, the previous cartridge, Demo and (from a Resident) firmware.
 * ---------------------------------------------------------------------- */
void save_config();
static ch_browser_location_t fb_location{HOME_DIR, ""};
enum fb_action_t : uint8_t { FB_NONE, FB_ROM, FB_SETTINGS, FB_DEMO, FB_PREVIOUS };
static fb_action_t fb_action = FB_NONE;

static bool gamate_browser_geometry(void *, ui_video_info_t *info) {
    info->cols = TEXTMODE_COLS;
    info->rows = TEXTMODE_ROWS;
    return true;
}

static void gamate_browser_draw(void *, const char *text, uint32_t length,
                                uint32_t x, uint32_t y, uint8_t fg, uint8_t bg) {
    // Common's clipped span is not necessarily NUL-terminated.
    char line[161];
    if (length >= sizeof line) length = sizeof line - 1;
    memcpy(line, text, length);
    line[length] = '\0';
    draw_text(line, x, y, fg, bg);
}

static bool gamate_browser_load(void *, const char *path) {
    if (!path || !filebrowser_loadfile(path)) return false;
    fb_action = FB_ROM;
    return true;
}

static bool gamate_browser_rom_selected(void *, const ch_browser_selection_t *sel) {
    return sel->path && !sel->is_directory && is_rom_filename(sel->filename);
}

static bool gamate_browser_record(void *, const ch_browser_selection_t *sel) {
    if (!gamate_browser_load(nullptr, sel->path)) return false;
    replay_start_mode = REPLAY_START_RECORD;
    return true;
}

static bool gamate_browser_play(void *, const ch_browser_selection_t *sel) {
    if (!gamate_browser_load(nullptr, sel->path)) return false;
    replay_start_mode = REPLAY_START_PLAYBACK;
    return true;
}

static bool gamate_browser_settings(void *, const ch_browser_selection_t *) {
    fb_action = FB_SETTINGS;
    return true;
}

static bool gamate_browser_demo(void *, const ch_browser_selection_t *sel) {
    snprintf(demo_dir, sizeof(demo_dir), "%s", sel->directory ? sel->directory : HOME_DIR);
    fb_action = FB_DEMO;
    return true;
}

/* SELECT / Backspace / Esc: back to the cartridge that is loaded */
static bool gamate_browser_previous(void *, const ch_browser_selection_t *) {
    if (!game_loaded || rom_image_damaged) {
        ui_message_box("Previous ROM", rom_image_damaged ? "Previous ROM incomplete"
                                                         : "No previous ROM",
                       "Select a cartridge", 38, 13, 1);
        sleep_ms(1200);
        return false;
    }
    fb_action = FB_PREVIOUS;
    return true;
}

static bool gamate_browser_disabled(void *, const ch_browser_selection_t *) {
    return false;
}

static bool firmware_message(const char *line1, const char *line2) {
    ui_message_box("Firmware", line1, line2, 38, 13, 1);
    sleep_ms(2500);
    return false;
}

#if CH_EMBEDDED_RESIDENT
/* The order of the last start was not done (see gamate_run_install_order()).  Not
   inlined: the browser below runs with the frame of its caller on the stack,
   which the core 0 stack has little room for (as pico-wonderswan showed). */
static void __noinline firmware_order_failed() {
    char detail[36];
    snprintf(detail, sizeof detail, "Status: %u", (unsigned)launcher_install_result);
    launcher_install_failed = false;
    firmware_message(launcher_install_result == CH_INSTALL_OCCUPIED
                         ? "The top flash is occupied" : "Cannot copy the launcher", detail);
}
#endif

/* Another firmware is flashed by the launcher's Resident from the top of the
   flash: the one that started this firmware, or the copy embedded in this
   image (copied there on demand, as pico-nes). */
static bool gamate_browser_firmware(void *, const char *path) {
    const uint32_t image_start = (uint32_t)(uintptr_t)&__flash_binary_start;
    const bool resident = ch_launcher_owner_valid(launcher_owner, image_start);
    uint32_t command = CH_HANDOFF_FLASH, hash;
    if (!resident) {
        const ch_high_kind_t high = ch_high_identify_flash();
#if CH_EMBEDDED_RESIDENT
        const bool direct = gamate_direct_boot();
        if (high == CH_HIGH_MOS)
            return firmware_message("Murmulator OS is in the top flash",
                                    direct ? "Kept. Flash this UF2 by BOOTSEL"
                                           : "Hard Reset, then run the UF2 there");
        if (!direct) {
            char detail[36];
#if PICO_RP2040
            // the BOOT2 in sector zero: valid CRC, vectoring to another owner
            const uint8_t *boot2 = (const uint8_t *)XIP_BASE;
            snprintf(detail, sizeof detail, "BOOT2 CRC:%d foreign:%d",
                ch_bundle_boot2_valid(boot2), ch_bundle_boot2_foreign(boot2));
#else
            snprintf(detail, sizeof detail, "ROM:%d T:%02x P:%d U:%08lx",
                launcher_boot_info_valid, (unsigned)launcher_boot_info.boot_type,
                (int)launcher_boot_info.partition, (unsigned long)launcher_boot_info.reboot_params[0]);
#endif
            return firmware_message("Started by another loader", detail);
        }
        command = CH_HANDOFF_INSTALL;
        if (high == CH_HIGH_UNKNOWN) {
            if (!ch_browser_confirm("Unknown data in the top flash",
                                    "Overwrite it with the launcher?",
                                    "Enter/START = Yes  Esc/SELECT = No"))
                return false;
            command = CH_HANDOFF_INSTALL_OVER;
        }
#else
        return firmware_message(high == CH_HIGH_MOS ? "Murmulator OS is in the top flash"
                                                    : "Resident launcher not confirmed",
                                high == CH_HIGH_MOS ? "Hard Reset, then run the UF2 there"
                                                    : "Start Gamate from updated launcher");
#endif
    }
    save_config();
    if (!(resident ? ch_launcher_prepare_flash(launcher_owner, image_start, path, &hash)
                   : ch_launcher_write_request(path, &hash)))
        return firmware_message("Cannot prepare UF2 request", "No flash changes made");
    if (!resident)
        ui_message_box("Firmware", "Copying the launcher...", "The screen goes dark meanwhile",
                       38, 15, 1);
    if (!ch_services_sd_unmount()) {
        f_unlink(CH_HANDOFF_REQUEST_FILE);
        return firmware_message("Cannot unmount SD", "No flash changes made");
    }
    if (!resident) sleep_ms(1000); // the message above
    ch_handoff_set(command, hash);
    gamate_safe_reset();
    return false; // reset never returns
}

static const char *const *gamate_browser_help(void *, size_t *count) {
    static const char *const lines[] = {
        "Gamate browser",
        "Enter/START  Open folder / run cartridge",
        "Arrows/WASD  Move; Home/End  First/last",
        "PgUp/PgDn    Move by half page",
        "R/P          Record/play selected ROM",
        "SELECT/Backspace/Esc  Previous ROM",
        "Pad B / X    Demo of this folder",
        "F10 or START+SELECT  Settings",
        "Tab          More footer shortcuts",
        "F3/F4        View/edit selected file",
        "F8/Delete    Delete",
        "UF2          Flash and start it (launcher)",
        "",
        "Esc/F1/F10/Enter closes Help"
    };
    *count = sizeof(lines) / sizeof(lines[0]);
    return lines;
}

/* The browser in text mode.  in_game: opened by F10 over a running game,
   closing it goes back there.  Results: fb_action FB_ROM (a cartridge is
   loaded), FB_DEMO (demo_requested), FB_SETTINGS (browser_f10_menu),
   FB_PREVIOUS or a closed browser (the loaded cartridge). */
void filebrowser(const bool in_game) {
    static const ch_browser_association_t files[] = {
        {"bin", gamate_browser_load, "Run "},
    };
    // The A/B swap of the emulator is kept: Demo is on the B button.
    const ch_browser_hotkey_t keys[] = {
        {0x13, 0, {"R", "Rec "}, gamate_browser_rom_selected, gamate_browser_record},
        {0x19, 0, {"P", "Play "}, gamate_browser_rom_selected, gamate_browser_play},
        {0x44, DPAD_START | DPAD_SELECT, {"F10", "Menu"}, nullptr, gamate_browser_settings},
        {0x0e, DPAD_SELECT, {"Sel", "Prev"}, nullptr, gamate_browser_previous},
        {0x01, 0, {}, nullptr, gamate_browser_previous},
        {0x4e, 0, {}, nullptr, gamate_browser_previous},
        {static_cast<uint16_t>(settings.swap_ab ? 0x2c : 0x2d),
         static_cast<uint32_t>(settings.swap_ab ? DPAD_A : DPAD_B),
         {settings.swap_ab ? "A/Z" : "B/X", "Demo "}, nullptr, gamate_browser_demo},
        {0, static_cast<uint32_t>(settings.swap_ab ? DPAD_B : DPAD_A), {}, gamate_browser_disabled,
         gamate_browser_demo},
    };
    const ch_browser_callbacks_t callbacks{nullptr, nullptr, nullptr,
                                           gamate_browser_firmware, gamate_browser_help};
    const ch_browser_options_t options{files, sizeof(files) / sizeof(files[0]),
                                       keys, sizeof(keys) / sizeof(keys[0]), &fb_location};
    static const ui_video_backend_t video{nullptr, gamate_browser_geometry, gamate_browser_draw};

    browser_f10_menu = false;
    for (;;) {
        fb_action = FB_NONE;
        replay_start_mode = REPLAY_START_NONE;
        graphics_set_mode(TEXTMODE_DEFAULT);
        browser_active = true;
        ui_input_flush();
        ch_services::input = 0;
        uint32_t storage = CH_UI_STORAGE_FLASH;
        if (gamate_psram_available() && gamate_psram_size() != 0) storage |= CH_UI_STORAGE_PSRAM;
        ui_browser_set_storage_services(storage);
        const bool bound = ui_video_bind(&video);
#if CH_EMBEDDED_RESIDENT
        if (bound && launcher_install_failed) firmware_order_failed();
#endif
        const auto result = bound ? ch_browser_run_ex(&callbacks, &options) : CH_BROWSER_ERROR;
        ui_video_unbind();
        ui_input_flush();
        browser_active = false;
        filebrowser_toggle_requested = false;
        if (result == CH_BROWSER_ERROR) {
            draw_text("Browser unavailable", 1, 1, 12, 0);
            sleep_ms(1000);
            fb_action = FB_SETTINGS; // the settings stay reachable
        }
        switch (fb_action) {
            case FB_ROM:
                return;
            case FB_DEMO:
                demo_requested = true;
                return;
            case FB_SETTINGS:
                browser_f10_menu = true;
                return;
            default: // FB_PREVIOUS or closed
                if (in_game || (game_loaded && !rom_image_damaged)) return;
                break;
        }
    }
}

// ABI menu entry belongs to the app's initialized CRT. The Resident
// transfers via the app reset vector; main opens the same browser.
extern "C" void ch_application_menu_entry(void) {
    filebrowser(false);
}

enum menu_type_e {
    NONE,
    HEX,
    INT,
    TEXT,
    ARRAY,

    SAVE,
    LOAD,
    START_DEMO,
    ROM_SELECT,
    GAME_INI,
    CLOCKS,
    RETURN,
    START_RECORD,
    PLAY_RECORD,
    UNLINK_ALL,
    HARD_RESET,
};
/* Start/Play recording in the menu: as R / P in the browser.  Opened from
   the browser (F10, START+SELECT) it is the cartridge under the cursor,
   opened in a game (START+SELECT) the running one. */
static bool menu_relaunch_rom = false;
static bool menu_from_browser = false;

typedef bool (*menu_callback_t)();

typedef struct __attribute__((__packed__)) {
    const char* text;
    menu_type_e type;
    const void* value;
    menu_callback_t callback;
    uint32_t max_value;
    char value_list[45][20];
} MenuItem;


static constexpr uint32_t REPLAY_MAGIC = 0x31524D47u; /* GMR1 */
static constexpr uint32_t REPLAY_STATE_MAGIC = 0x31534D47u; /* GMS1 */

typedef struct __attribute__((packed)) replay_header_s {
    uint32_t magic;
    uint16_t version;
    uint16_t header_size;
    uint32_t rom_size;
    uint64_t session_id;
    uint32_t total_frames;
    char rom_name[80];
} replay_header_t;

typedef struct __attribute__((packed)) replay_event_s {
    uint32_t frame;
    uint8_t keyboard;
    uint8_t gamepad1;
    uint8_t gamepad2;
} replay_event_t;

typedef struct __attribute__((packed)) replay_state_s {
    uint32_t magic;
    uint64_t session_id;
    uint32_t frame;
    uint32_t file_offset;
    uint8_t keyboard;
    uint8_t gamepad1;
    uint8_t gamepad2;
    uint8_t reserved;
} replay_state_t;

enum replay_mode_t : uint8_t { REPLAY_OFF = 0, REPLAY_RECORD, REPLAY_PLAYBACK };
static replay_mode_t replay_mode = REPLAY_OFF;
static FIL replay_file;
static bool replay_file_open = false;
static uint64_t replay_session_id = 0;
static uint32_t replay_frame = 0;
static uint32_t replay_total_frames = 0;
static uint8_t replay_input = 0;
static uint8_t replay_keyboard = 0;
static uint8_t replay_gamepad1 = 0;
static uint8_t replay_gamepad2 = 0;
static uint8_t replay_last_keyboard = 0xff;
static uint8_t replay_last_gamepad1 = 0xff;
static uint8_t replay_last_gamepad2 = 0xff;
static bool replay_ignore_launch_enter = false;
static replay_event_t replay_next_event = {};
static bool replay_have_next_event = false;

static uint8_t input_bits_mask(const input_bits_t &bits) {
    uint8_t input = 0;
    if (bits.up) input |= 0x01;
    if (bits.down) input |= 0x02;
    if (bits.left) input |= 0x04;
    if (bits.right) input |= 0x08;
    if (bits.a) input |= 0x10;
    if (bits.b) input |= 0x20;
    if (bits.start) input |= 0x40;
    if (bits.select) input |= 0x80;
    return input;
}

/* Quick save / load from the gamepad, as in pico-nes: START+DOWN saves,
   START+UP loads the current slot.  After the action START/UP/DOWN are hidden
   from the game until each of them is released. */
static uint8_t quick_mask = 0; // input_bits_mask() bits hidden from the game
bool save();
bool load();
static void quick_save_load() {
    const uint32_t pad = nespad_state;
    const bool start = (pad & DPAD_START) != 0, select = (pad & DPAD_SELECT) != 0;
    const bool up = (pad & DPAD_UP) != 0, down = (pad & DPAD_DOWN) != 0;
    if (!start) quick_mask &= (uint8_t)~0x40u;
    if (!up) quick_mask &= (uint8_t)~0x01u;
    if (!down) quick_mask &= (uint8_t)~0x02u;
    // START+SELECT is the menu, UP+DOWN together is ambiguous
    if (start && !select && !(quick_mask & 0x40u) && up != down) {
        if (down) save();
        else load();
        quick_mask = (uint8_t)(0x40u | (up ? 0x01u : 0) | (down ? 0x02u : 0));
    }
}

static void replay_sample_inputs(uint8_t &kbd, uint8_t &pad1, uint8_t &pad2) {
    kbd = input_bits_mask(keyboard.bits) & (uint8_t)~quick_mask;
    pad1 = input_bits_mask(gamepad1_bits) & (uint8_t)~quick_mask;
    pad2 = input_bits_mask(gamepad2_bits) & (uint8_t)~quick_mask;

    /* Alt+Enter is a file-browser command, not the first START press of the
     * movie. Suppress that held keyboard Enter until it is released. */
    if (replay_ignore_launch_enter) {
        if (keyboard.bits.start) {
            kbd &= (uint8_t)~0x40u;
            pad1 &= (uint8_t)~0x40u;
        } else {
            replay_ignore_launch_enter = false;
        }
    }
}

static uint8_t replay_combined_input() {
    return replay_keyboard | replay_gamepad1 | replay_gamepad2;
}

static void replay_update_rec_osd() {
    static uint32_t last_second = UINT32_MAX;
    if (replay_mode != REPLAY_RECORD) {
        last_second = UINT32_MAX;
        return;
    }
    const uint32_t second = replay_frame / 60u;
    if (second != last_second) {
        last_second = second;
        char label[32];
        snprintf(label, sizeof(label), "REC %02lu:%02lu:%02lu",
                 (unsigned long)(second / 3600u),
                 (unsigned long)((second / 60u) % 60u),
                 (unsigned long)(second % 60u));
        memset(gamate_demo_title_bitmap, 0, sizeof(gamate_demo_title_bitmap));
        const size_t len = strlen(label);
        gamate_demo_title_width = (uint16_t)(len * 6);
        for (size_t c = 0; c < len; ++c) {
            const uint8_t *glyph = &font_6x8[(uint8_t)label[c] * 8];
            for (int gy = 0; gy < 8; ++gy) {
                uint8_t bits = glyph[gy];
                uint8_t *dst = &gamate_demo_title_bitmap[gy][c * 6];
                for (int gx = 0; gx < 6; ++gx) {
                    dst[gx] = bits & 1u;
                    bits >>= 1;
                }
            }
        }
    }
    gamate_demo_title_visible = true;
}

static void replay_path(char *pathname, size_t size) {
    snprintf(pathname, size, "/.config/gamate/replay/%s.gmr", filename);
}

static void replay_mkdirs() {
    f_mkdir("/.config");
    f_mkdir("/.config/gamate");
    f_mkdir("/.config/gamate/replay");
}

static void replay_stop() {
    if (replay_file_open) {
        if (replay_mode == REPLAY_RECORD) {
            const FSIZE_t end = f_tell(&replay_file);
            UINT bytes_written = 0;
            f_lseek(&replay_file, 20);
            f_write(&replay_file, &replay_frame, sizeof(replay_frame), &bytes_written);
            f_lseek(&replay_file, end);
            f_sync(&replay_file);
        }
        f_close(&replay_file);
    }
    replay_file_open = false;
    replay_mode = REPLAY_OFF;
    replay_have_next_event = false;
    if (!demo_active) gamate_demo_title_visible = false;
}

static bool replay_read_next() {
    UINT bytes_read = 0;
    replay_have_next_event = false;
    if (!replay_file_open || replay_mode != REPLAY_PLAYBACK)
        return false;
    if (FR_OK == f_read(&replay_file, &replay_next_event, sizeof(replay_next_event), &bytes_read) &&
        bytes_read == sizeof(replay_next_event)) {
        replay_have_next_event = true;
        return true;
    }
    return false;
}

static bool replay_start_recording() {
    replay_stop();
    if (FR_OK != sd_mount())
        return false;
    replay_mkdirs();
    char pathname[256];
    replay_path(pathname, sizeof(pathname));
    if (FR_OK != f_open(&replay_file, pathname, FA_CREATE_ALWAYS | FA_WRITE))
        return false;

    replay_header_t header = {};
    header.magic = REPLAY_MAGIC;
    header.version = 2;
    header.header_size = sizeof(header);
    header.rom_size = rom_size;
    header.session_id = time_us_64();
    strncpy(header.rom_name, filename, sizeof(header.rom_name) - 1);
    UINT bytes_written = 0;
    if (FR_OK != f_write(&replay_file, &header, sizeof(header), &bytes_written) || bytes_written != sizeof(header)) {
        f_close(&replay_file);
        return false;
    }
    f_sync(&replay_file);
    replay_file_open = true;
    replay_mode = REPLAY_RECORD;
    replay_session_id = header.session_id;
    replay_frame = 0;
    replay_total_frames = 0;
    replay_input = 0;
    replay_keyboard = replay_gamepad1 = replay_gamepad2 = 0;
    replay_last_keyboard = replay_last_gamepad1 = replay_last_gamepad2 = 0xff;
    replay_ignore_launch_enter = keyboard.bits.start;
    return true;
}

static bool replay_start_playback() {
    replay_stop();
    if (FR_OK != sd_mount())
        return false;
    char pathname[256];
    replay_path(pathname, sizeof(pathname));
    if (FR_OK != f_open(&replay_file, pathname, FA_READ))
        return false;

    replay_header_t header = {};
    UINT bytes_read = 0;
    if (FR_OK != f_read(&replay_file, &header, sizeof(header), &bytes_read) ||
        bytes_read != sizeof(header) || header.magic != REPLAY_MAGIC || header.version != 2 ||
        header.header_size != sizeof(header) || header.rom_size != rom_size ||
        strncmp(header.rom_name, filename, sizeof(header.rom_name)) != 0) {
        f_close(&replay_file);
        return false;
    }
    replay_file_open = true;
    replay_mode = REPLAY_PLAYBACK;
    replay_session_id = header.session_id;
    replay_frame = 0;
    replay_total_frames = header.total_frames;
    replay_input = 0;
    replay_keyboard = replay_gamepad1 = replay_gamepad2 = 0;
    replay_ignore_launch_enter = false;
    replay_read_next();
    return true;
}

static void replay_begin_frame() {
    if (replay_mode == REPLAY_RECORD) {
        replay_sample_inputs(replay_keyboard, replay_gamepad1, replay_gamepad2);
        replay_input = replay_combined_input();
        if (replay_keyboard != replay_last_keyboard ||
            replay_gamepad1 != replay_last_gamepad1 ||
            replay_gamepad2 != replay_last_gamepad2) {
            replay_event_t event = { replay_frame, replay_keyboard, replay_gamepad1, replay_gamepad2 };
            UINT bytes_written = 0;
            if (FR_OK != f_write(&replay_file, &event, sizeof(event), &bytes_written) ||
                bytes_written != sizeof(event)) {
                replay_stop();
                return;
            }
            replay_last_keyboard = replay_keyboard;
            replay_last_gamepad1 = replay_gamepad1;
            replay_last_gamepad2 = replay_gamepad2;
        }
    } else if (replay_mode == REPLAY_PLAYBACK) {
        while (replay_have_next_event && replay_next_event.frame == replay_frame) {
            replay_keyboard = replay_next_event.keyboard;
            replay_gamepad1 = replay_next_event.gamepad1;
            replay_gamepad2 = replay_next_event.gamepad2;
            replay_input = replay_combined_input();
            replay_read_next();
        }
        if (replay_have_next_event && replay_next_event.frame < replay_frame)
            replay_stop();
    } else {
        uint8_t kbd, pad1, pad2;
        replay_sample_inputs(kbd, pad1, pad2);
        replay_input = kbd | pad1 | pad2;
    }
}

static void replay_checkpoint() {
    if (replay_mode != REPLAY_RECORD || !replay_file_open)
        return;

    const FSIZE_t end = f_tell(&replay_file);
    UINT bytes_written = 0;
    if (FR_OK != f_lseek(&replay_file, offsetof(replay_header_t, total_frames)) ||
        FR_OK != f_write(&replay_file, &replay_frame, sizeof(replay_frame), &bytes_written) ||
        bytes_written != sizeof(replay_frame) ||
        FR_OK != f_lseek(&replay_file, end) ||
        FR_OK != f_sync(&replay_file)) {
        replay_stop();
    }
}

static void replay_end_frame() {
    if (replay_mode == REPLAY_OFF)
        return;
    ++replay_frame;
    if (replay_mode == REPLAY_RECORD) {
        /* Keep a valid movie on disk even if the session ends with the emulator's
         * Ctrl+Alt+Del watchdog reset. FatFs runs on the emulation core, so do
         * this here rather than from the USB callback on the render core. */
        if ((replay_frame % 60u) == 0)
            replay_checkpoint();
    } else if (replay_total_frames != 0 && replay_frame >= replay_total_frames) {
        replay_stop();
    }
}

static replay_state_t replay_make_state() {
    replay_state_t state = {};
    if (replay_mode == REPLAY_RECORD && replay_file_open) {
        state.magic = REPLAY_STATE_MAGIC;
        state.session_id = replay_session_id;
        state.frame = replay_frame;
        state.file_offset = (uint32_t)f_tell(&replay_file);
        state.keyboard = replay_keyboard;
        state.gamepad1 = replay_gamepad1;
        state.gamepad2 = replay_gamepad2;
    }
    return state;
}

static void replay_restore_state(const replay_state_t &state) {
    if (replay_mode != REPLAY_RECORD || !replay_file_open)
        return;
    if (state.magic != REPLAY_STATE_MAGIC || state.session_id != replay_session_id ||
        state.file_offset < sizeof(replay_header_t)) {
        replay_stop();
        return;
    }
    if (FR_OK != f_lseek(&replay_file, state.file_offset) || FR_OK != f_truncate(&replay_file)) {
        replay_stop();
        return;
    }
    f_sync(&replay_file);
    replay_frame = state.frame;
    replay_keyboard = state.keyboard;
    replay_gamepad1 = state.gamepad1;
    replay_gamepad2 = state.gamepad2;
    replay_input = replay_combined_input();
    replay_last_keyboard = 0xff;
    replay_last_gamepad1 = 0xff;
    replay_last_gamepad2 = 0xff;
    replay_ignore_launch_enter = false;
}

bool save() {
    int tmp_data[8];
    char pathname[255];
#if 1
    if (settings.save_slot > 0) {
        snprintf(pathname, sizeof(pathname), "/.config/gamate/%s_%d.save", filename, settings.save_slot);
    }
    else {
        snprintf(pathname, sizeof(pathname), "/.config/gamate/%s.save", filename);
    }

    /* Finish replay metadata and flush the movie BEFORE opening the state
     * file.  FatFs/SD backend must not be asked to sync one open file while
     * another file is being created/written.  Saving is not a replay stop. */
    if (replay_mode == REPLAY_RECORD)
        replay_checkpoint();
    const replay_state_t replay_state = replay_make_state();

    f_mkdir("/.config");
    f_mkdir("/.config/gamate");
    FIL fd;
    FRESULT fr = f_open(&fd, pathname, FA_CREATE_ALWAYS | FA_WRITE);
    if (fr != FR_OK) return false;
    UINT bytes_writen;

    f_write(&fd, RAM, sizeof(RAM), &bytes_writen);
    f_write(&fd, VRAM, sizeof(VRAM), &bytes_writen);

    f_write(&fd, &cpu, sizeof(cpu), &bytes_writen);

    vdp_savestate(tmp_data);
    f_write(&fd, tmp_data, sizeof(tmp_data), &bytes_writen);

    f_write(&fd, &bank0_offset, 4, &bytes_writen);
    f_write(&fd, &bank1_offset, 4, &bytes_writen);

    f_write(&fd, &replay_state, sizeof(replay_state), &bytes_writen);

    f_close(&fd);
#endif
    return true;
}

bool load() {
    int tmp_data[8];
    char pathname[255];
#if 1

    if (settings.save_slot > 0) {
        snprintf(pathname, sizeof(pathname), "/.config/gamate/%s_%d.save", filename, settings.save_slot);
    }
    else {
        snprintf(pathname, sizeof(pathname), "/.config/gamate/%s.save", filename);
    }

    FIL fd;
    FRESULT fr = f_open(&fd, pathname, FA_READ);
    if (fr != FR_OK) return false;
    UINT bytes_read;

    f_read(&fd, RAM, sizeof(RAM), &bytes_read);
    f_read(&fd, VRAM, sizeof(VRAM), &bytes_read);

    f_read(&fd, &cpu, sizeof(cpu), &bytes_read);

    f_read(&fd, tmp_data, sizeof(tmp_data), &bytes_read);

    f_read(&fd, &bank0_offset, 4, &bytes_read);
    f_read(&fd, &bank1_offset, 4, &bytes_read);

    replay_state_t replay_state = {};
    f_read(&fd, &replay_state, sizeof(replay_state), &bytes_read);

    vdp_loadstate(tmp_data);
    if (bytes_read == sizeof(replay_state))
        replay_restore_state(replay_state);
    else if (replay_mode == REPLAY_RECORD)
        replay_stop();

    f_close(&fd);

#endif
    return true;
}

static const char* config_platform_name() {
#ifdef PICO_RP2350
    if (strcmp(PICO_BOARD, "murmulator2") == 0) return "m2p2";
    if (strcmp(PICO_BOARD, "olimex-pico-pc") == 0) return "pcp2";
    if (strcmp(PICO_BOARD, "waveshare_rp2350_pizero") == 0) return "z0p2";
    return "m1p2";
#else
    if (strcmp(PICO_BOARD, "murmulator2") == 0) return "m2p1";
    if (strcmp(PICO_BOARD, "olimex-pico-pc") == 0) return "pcp1";
    if (strcmp(PICO_BOARD, "waveshare_rp2040_pizero") == 0) return "z0p1";
    return "m1p1";
#endif
}

static const char* config_video_name() {
#if HDMI
    return "hdmi";
#elif VGA
    return "vga";
#elif SOFTTV
    return "softtv";
#elif TV
    return "tv";
#elif TFT
    return "tft";
#else
    return "unknown";
#endif
}

static constexpr uint8_t PALETTE_CUSTOM = count_of(palettes);
static constexpr uint8_t PALETTE_CUSTOM_PRESET = count_of(palettes) + 1;
static constexpr uint8_t PALETTE_CUSTOM_RANDOM = count_of(palettes) + 2;

static const uint32_t preset_rgb0[] = {
    0xD4FFFD, 0xD4FFF3, 0xFFE9FA, 0xE9E9FF, 0xE9FAFF, 0xE9FFF4,
    0xF5FFE9, 0xFFF8E9, 0xFFF2F0, 0xD4FFDA, 0xEDFFD4
};
static const uint32_t preset_rgb1[] = {
    // Cold (B4:G4), then warm (H4:N4).
    0x92F937, 0x37F992, 0x37F9D9, 0x37D9F9, 0x62BAC7, 0xC0CBD5,
    0xE29BE2, 0xBDC762, 0xF79036, 0xFF8000, 0xD2F937, 0xE29BB7,
    0xE0A3F1
};
static const uint32_t preset_rgb2[] = {
    // Cold (B5:G5), then warm (H5:N5).
    0x139566, 0x349BC0, 0x009999, 0x319413, 0x9039D2, 0x137294,
    0xCD3476, 0xCD34B8, 0x909413, 0xD58B41, 0xD8C835, 0xC339A5,
    0xE07100
};
static const uint32_t preset_rgb3[] = {
    0x6C6800, 0x6B0400, 0x366C00, 0x006C48, 0x00686C, 0x00326C,
    0x04006C, 0x44006C, 0x6C0044, 0x6C0004, 0x000000
};

/* The palette of the settings (emulator.cfg).  A game's .ini only overrides
   it while that game runs: the next game (Demo included) starts from it
   again, and emulator.cfg never gets a game's palette. */
static struct {
    uint8_t palette;
    uint32_t rgb[4];
    uint8_t preset[4];
} palette_cfg;
static bool palette_from_game = false; // the colours in use came from the game's .ini

static void palette_cfg_capture() {
    palette_cfg.palette = settings.palette;
    palette_cfg.rgb[0] = settings.rgb0;
    palette_cfg.rgb[1] = settings.rgb1;
    palette_cfg.rgb[2] = settings.rgb2;
    palette_cfg.rgb[3] = settings.rgb3;
    palette_cfg.preset[0] = settings.preset_rgb0;
    palette_cfg.preset[1] = settings.preset_rgb1;
    palette_cfg.preset[2] = settings.preset_rgb2;
    palette_cfg.preset[3] = settings.preset_rgb3;
}

static void palette_cfg_restore() {
    settings.palette = palette_cfg.palette;
    settings.rgb0 = palette_cfg.rgb[0];
    settings.rgb1 = palette_cfg.rgb[1];
    settings.rgb2 = palette_cfg.rgb[2];
    settings.rgb3 = palette_cfg.rgb[3];
    settings.preset_rgb0 = palette_cfg.preset[0];
    settings.preset_rgb1 = palette_cfg.preset[1];
    settings.preset_rgb2 = palette_cfg.preset[2];
    settings.preset_rgb3 = palette_cfg.preset[3];
    palette_from_game = false;
}

static constexpr uint8_t RANDOM_RGB1_COLD_COUNT = 6; // B4:G4
static constexpr uint8_t RANDOM_RGB2_COLD_COUNT = 6; // B5:G5

static void settings_defaults() {
    settings.version = 5;
    settings.swap_ab = false;
#if HDMI
    settings.aspect_ratio = 1; // 1:2
#else
    settings.aspect_ratio = 0;
#endif
    settings.gray_lines = 0;
    settings.gray_level = 1;
    settings.tv_system = 0;
    settings.ghosting = 4;
    settings.palette = 0;
    settings.save_slot = 0;
    settings.tba = 0;
    settings.rgb0 = 0xCCFFFF;
    settings.rgb1 = 0xFFB266;
    settings.rgb2 = 0xCC0066;
    settings.rgb3 = 0x663300;
    settings.instant_ignition = false;
    settings.demo_duration = 0;
    settings.color_mode = true;
    settings.preset_rgb0 = 0;
    settings.preset_rgb1 = 0;
    settings.preset_rgb2 = 0;
    settings.preset_rgb3 = 0;
    settings.demo_name = true;
}

static void settings_sanitize() {
    settings.swap_ab = settings.swap_ab ? true : false;
    settings.instant_ignition = settings.instant_ignition ? true : false;
    settings.color_mode = settings.color_mode ? true : false;
    settings.demo_name = settings.demo_name ? true : false;
    if (settings.gray_level > 3) settings.gray_level = 1;
    if (settings.tv_system > 1) settings.tv_system = 0;
    if (settings.ghosting > 5) settings.ghosting = 4;
    if (settings.save_slot > 5) settings.save_slot = 0;
    if (settings.palette > PALETTE_CUSTOM_RANDOM) settings.palette = 0;
    if (settings.preset_rgb0 >= count_of(preset_rgb0)) settings.preset_rgb0 = 0;
    if (settings.preset_rgb1 >= count_of(preset_rgb1)) settings.preset_rgb1 = 0;
    if (settings.preset_rgb2 >= count_of(preset_rgb2)) settings.preset_rgb2 = 0;
    if (settings.preset_rgb3 >= count_of(preset_rgb3)) settings.preset_rgb3 = 0;
    if (settings.demo_duration >= count_of(demo_seconds)) settings.demo_duration = 0;
#if VGA
    if (settings.aspect_ratio > 2) settings.aspect_ratio = 2;
    if (settings.gray_lines > 3) settings.gray_lines = 0;
#elif HDMI
    if (settings.aspect_ratio > 1) settings.aspect_ratio = 1;
    settings.gray_lines = settings.gray_lines ? 2 : 0;
#elif SOFTTV
    if (settings.aspect_ratio > 1) settings.aspect_ratio = 0;
    settings.gray_lines = 0;
#else
    settings.aspect_ratio = 0;
    settings.gray_lines = 0;
#endif
}

static void config_path(char* pathname, size_t size) {
    snprintf(pathname, size, "/.config/gamate/%s/%s/emulator.cfg",
             config_platform_name(), config_video_name());
}

static void config_mkdirs() {
    char path[128];
    f_mkdir("/.config");
    f_mkdir("/.config/gamate");
    snprintf(path, sizeof(path), "/.config/gamate/%s", config_platform_name());
    f_mkdir(path);
    snprintf(path, sizeof(path), "/.config/gamate/%s/%s",
             config_platform_name(), config_video_name());
    f_mkdir(path);
}

void load_config() {
    settings_defaults();

    FIL file;
    char pathname[256];
    config_path(pathname, sizeof(pathname));

    if (FR_OK == sd_mount()) {
        config_mkdirs();
        if (FR_OK == f_open(&file, pathname, FA_READ)) {
            SETTINGS loaded = {};
            UINT bytes_read = 0;
            if (FR_OK == f_read(&file, &loaded, sizeof(loaded), &bytes_read)) {
                if (bytes_read == sizeof(loaded) && loaded.version == 5) {
                    settings = loaded;
                } else if (bytes_read == sizeof(loaded) - sizeof(loaded.demo_name) &&
                           loaded.version == 4) {
                    /* v4 is an exact prefix of v5. Preserve the old config and
                     * enable the newly introduced Demo-name OSD by default. */
                    settings = loaded;
                    settings.version = 5;
                    settings.demo_name = true;
                }
            }
            f_close(&file);
        }
    }

    settings_sanitize();
#if SOFTTV
    tv_out_mode.tv_system = settings.tv_system ? g_TV_OUT_NTSC : g_TV_OUT_PAL;
#endif
    rgb0 = settings.rgb0;
    rgb1 = settings.rgb1;
    rgb2 = settings.rgb2;
    rgb3 = settings.rgb3;
    palette_cfg_capture();
    palette_from_game = false;
}

static bool config_write(const char* pathname) {
    FIL file;
    if (FR_OK != f_open(&file, pathname, FA_CREATE_ALWAYS | FA_WRITE))
        return false;

    // a game's linked palette is not the palette of the settings
    if (!palette_from_game) palette_cfg_capture();
    SETTINGS out = settings;
    out.palette = palette_cfg.palette;
    out.rgb0 = palette_cfg.rgb[0];
    out.rgb1 = palette_cfg.rgb[1];
    out.rgb2 = palette_cfg.rgb[2];
    out.rgb3 = palette_cfg.rgb[3];
    out.preset_rgb0 = palette_cfg.preset[0];
    out.preset_rgb1 = palette_cfg.preset[1];
    out.preset_rgb2 = palette_cfg.preset[2];
    out.preset_rgb3 = palette_cfg.preset[3];
    UINT bytes_written = 0;
    const FRESULT fr = f_write(&file, &out, sizeof(out), &bytes_written);
    const FRESULT close_fr = f_close(&file);
    return FR_OK == fr && bytes_written == sizeof(settings) && FR_OK == close_fr;
}

void save_config() {
    settings_sanitize();

    char pathname[256];
    config_path(pathname, sizeof(pathname));

    if (FR_OK == sd_mount()) {
        config_mkdirs();
        config_write(pathname);
    }
}

#include "clock_menu.inc"

static bool game_palette_ini_path(char* pathname, size_t size) {
    if (!game_loaded || !filename[0]) return false;
    char basename[128];
    snprintf(basename, sizeof(basename), "%s", filename);
    char* dot = strrchr(basename, '.');
    if (dot && dot != basename) *dot = '\0';
    return snprintf(pathname, size, "/.config/gamate/%s.ini", basename) > 0;
}

static bool game_palette_ini_exists() {
    char pathname[256];
    FILINFO info;
    return game_palette_ini_path(pathname, sizeof(pathname)) &&
           FR_OK == f_stat(pathname, &info);
}

static bool write_game_palette_ini() {
    char pathname[256];
    if (!game_palette_ini_path(pathname, sizeof(pathname))) return false;
    config_mkdirs();

    char data[128];
    const int len = snprintf(data, sizeof(data),
        "[palette]\r\nrgb0=%06lX\r\nrgb1=%06lX\r\nrgb2=%06lX\r\nrgb3=%06lX\r\n",
        (unsigned long)rgb0, (unsigned long)rgb1,
        (unsigned long)rgb2, (unsigned long)rgb3);
    if (len <= 0 || (size_t)len >= sizeof(data)) return false;

    FIL file;
    if (FR_OK != f_open(&file, pathname, FA_CREATE_ALWAYS | FA_WRITE)) return false;
    UINT written = 0;
    const FRESULT fr = f_write(&file, data, (UINT)len, &written);
    const FRESULT close_fr = f_close(&file);
    return fr == FR_OK && written == (UINT)len && close_fr == FR_OK;
}

static bool load_game_palette_ini() {
    char pathname[256];
    if (!game_palette_ini_path(pathname, sizeof(pathname))) return false;

    FIL file;
    if (FR_OK != f_open(&file, pathname, FA_READ)) return false;
    char data[160] = { 0 };
    UINT bytes_read = 0;
    const FRESULT fr = f_read(&file, data, sizeof(data) - 1, &bytes_read);
    f_close(&file);
    if (fr != FR_OK || bytes_read == 0) return false;

    unsigned long c0, c1, c2, c3;
    if (4 != sscanf(data, "[palette]\r\nrgb0=%lx\r\nrgb1=%lx\r\nrgb2=%lx\r\nrgb3=%lx",
                    &c0, &c1, &c2, &c3)) return false;
    if (c0 > 0xFFFFFFul || c1 > 0xFFFFFFul ||
        c2 > 0xFFFFFFul || c3 > 0xFFFFFFul) return false;

    rgb0 = settings.rgb0 = (uint32_t)c0;
    rgb1 = settings.rgb1 = (uint32_t)c1;
    rgb2 = settings.rgb2 = (uint32_t)c2;
    rgb3 = settings.rgb3 = (uint32_t)c3;
    settings.palette = PALETTE_CUSTOM;
    update_palette();
    return true;
}

static bool game_ini_action() {
    if (!game_loaded) return false;
    char pathname[256];
    if (!game_palette_ini_path(pathname, sizeof(pathname))) return false;

    if (game_ini_linked) {
        const FRESULT fr = f_unlink(pathname);
        if (fr == FR_OK || fr == FR_NO_FILE) {
            game_ini_linked = false;
            if (palette_from_game) { // back to the palette of the settings
                palette_cfg_restore();
                if (settings.palette == PALETTE_CUSTOM_RANDOM) randomize_custom_palette();
                else update_palette();
            }
        }
    } else if (write_game_palette_ini()) {
        game_ini_linked = true;
        palette_from_game = true;
    }
    return false;
}

/* "Unlink all sticky game palettes": the game .ini files are moved to
   /.config/gamate/unlinked/ (kept on the card, can be moved back) */
static unsigned unlink_all_game_palettes() {
    static const char dir_path[] = "/.config/gamate";
    static const char unlinked[] = "/.config/gamate/unlinked";
    static DIR dir;
    static FILINFO info;
    static char from[300], to[320];
    unsigned moved = 0;
    if (sd_mount() != FR_OK) return 0;
    config_mkdirs();
    f_mkdir(unlinked);
    if (f_opendir(&dir, dir_path) != FR_OK) return 0;
    while (f_readdir(&dir, &info) == FR_OK && info.fname[0]) {
        if (info.fattrib & AM_DIR) continue;
        const size_t len = strlen(info.fname);
        if (len < 5 || strcasecmp(info.fname + len - 4, ".ini") != 0) continue;
        snprintf(from, sizeof(from), "%s/%s", dir_path, info.fname);
        snprintf(to, sizeof(to), "%s/%s", unlinked, info.fname);
        f_unlink(to); // an older copy of the same game
        if (f_rename(from, to) == FR_OK) ++moved;
    }
    f_closedir(&dir);
    if (game_ini_linked) {
        game_ini_linked = false;
        if (palette_from_game) {
            palette_cfg_restore();
            if (settings.palette == PALETTE_CUSTOM_RANDOM) randomize_custom_palette();
            else update_palette();
        }
    }
    return moved;
}
/* The order of the murmHandheld menu (Game Boy, WonderSwan, Gamate,
   Supervision): game actions first, then Demo, the settings, Hard Reset last.
   At most TEXTMODE_ROWS - 2 lines (the title and the build line). */
const MenuItem menu_items[] = {
    { "Return to game", RETURN },
    { "Save state: %i", INT, &settings.save_slot, &save, 5 },
    { "Load state: %i", INT, &settings.save_slot, &load, 5 },
    { "Reset to ROM select", ROM_SELECT },
    { "Start recording game", START_RECORD },
    { "Play recording game", PLAY_RECORD },
    {},
    { "Demo game time: %s", ARRAY, &settings.demo_duration, nullptr, 7, { "15 sec", "30 sec", "45 sec", "1 min ", "2 min ", "3 min ", "5 min ", "10 min" } },
    { "Demo name OSD: %s", ARRAY, &settings.demo_name, nullptr, 1, { "OFF", "ON " } },
    { "Start Demo", START_DEMO },
    {},
    {"Swap AB <> BA: %s",     ARRAY, &settings.swap_ab,  nullptr, 1, {"NO ",       "YES"}},
    { "Ghosting pix: %i ", INT, &settings.ghosting, nullptr, 5 },
    { "Palette: %s ", ARRAY, &settings.palette, nullptr, PALETTE_CUSTOM_RANDOM, {
                  "DEFAULT          "
                , "BLACK & WHITE    "
                , "BGB              "
                , "AUTUMN FOREST    "
                , "OCEAN SAND       "
                , "MINT SAND        "
                , "AMBER            "
                , "GREEN            "
                , "BLUE             "
                , "WATAROO          "
                , "GB_DMG           "
                , "GB_POCKET        "
                , "GB_LIGHT         "
                , "BLOSSOM_PINK     "
                , "BUBBLES_BLUE     "
                , "BUTTERCUP_GREEN  "
                , "DIGIVICE         "
                , "GAME_COM         "
                , "GAMEKING         "
                , "GAME_MASTER      "
                , "GOLDEN_WILD      "
                , "GREENSCALE       "
                , "HOKAGE_ORANGE    "
                , "LABO_FAWN        "
                , "SUPER_SAIYAN     "
                , "MICROVISION      "
                , "MILLION_LIVE_GOLD"
                , "ODYSSEY_GOLD     "
                , "SHINY_SKY_BLUE   "
                , "SLIME_BLUE       "
                , "TI_83            "
                , "TRAVEL_WOOD      "
                , "VIRTUAL_BOY      "
                , "TV-LINK          "
                , "CUSTOM           "
                , "CUSTOM PRESET    "
                , "CUSTOM RANDOM    "
         }},
    { "", GAME_INI, nullptr, &game_ini_action },
    { "RGB0: %06Xh ", HEX, &rgb0, nullptr, 0xFFFFFF },
    { "RGB1: %06Xh ", HEX, &rgb1, nullptr, 0xFFFFFF },
    { "RGB2: %06Xh ", HEX, &rgb2, nullptr, 0xFFFFFF },
    { "RGB3: %06Xh ", HEX, &rgb3, nullptr, 0xFFFFFF },
#if VGA
    { "Aspect ratio: %s",          ARRAY, &settings.aspect_ratio,  nullptr, 2, {"4:3", "1:1", "1:2"}},
#elif HDMI
    { "Aspect ratio: %s",          ARRAY, &settings.aspect_ratio,  nullptr, 1, {"4:3", "1:2"}},
#elif SOFTTV
    { "Aspect ratio: %s",          ARRAY, &settings.aspect_ratio,  nullptr, 1, {"4:3", "1:1"}},
#endif
#if VGA
    { "Gray lines: %s",            ARRAY, &gray_lines_menu,          nullptr, 4, {"N/A       ", "No        ", "Vertical  ", "Horizontal", "Both      "}},
#elif HDMI
    { "Gray lines: %s",            ARRAY, &gray_lines_menu,          nullptr, 1, {"OFF", "ON "}},
#endif
#if VGA || HDMI
    { "Gray level: %s",            ARRAY, &settings.gray_level,      nullptr, 3, {"0", "1", "2", "3"}},
#endif
#if SOFTTV
    { "TV system %s", ARRAY, &settings.tv_system, nullptr, 1, { "PAL ", "NTSC" } },
    { "Colors: %s", ARRAY, &settings.color_mode, nullptr, 1, { "NO ", "YES" } },
#endif
    { "Clocks", CLOCKS },
    { "Unlink all sticky game palettes", UNLINK_ALL },
    { "Hard Reset", HARD_RESET },
};
static_assert(sizeof(menu_items) / sizeof(MenuItem) <= TEXTMODE_ROWS - 2, "the menu does not fit the screen");
#define MENU_ITEMS_NUMBER (sizeof(menu_items) / sizeof (MenuItem))

static inline uint32_t fast1of32(uint32_t v, int i) {
///    return (uint32_t)((v / 32.0) * (i + 1)) & 0xFF;
    v -= (31 - i);
    if (v > 0xFF) v = 0;
    return v;
}

static void apply_rgb();

static inline void update_palette() {
    if (settings.palette == PALETTE_CUSTOM) {
        rgb0 = settings.rgb0;
        rgb1 = settings.rgb1;
        rgb2 = settings.rgb2;
        rgb3 = settings.rgb3;
    } else if (settings.palette == PALETTE_CUSTOM_PRESET) {
        rgb0 = preset_rgb0[settings.preset_rgb0];
        rgb1 = preset_rgb1[settings.preset_rgb1];
        rgb2 = preset_rgb2[settings.preset_rgb2];
        rgb3 = preset_rgb3[settings.preset_rgb3];
    } else if (settings.palette != PALETTE_CUSTOM_RANDOM) {
        const uint8_t* palette = palettes[settings.palette];
        rgb0 = RGB888(palette[0], palette[1], palette[2]);
        rgb1 = RGB888(palette[3], palette[4], palette[5]);
        rgb2 = RGB888(palette[6], palette[7], palette[8]);
        rgb3 = RGB888(palette[9], palette[10], palette[11]);
    }
    apply_rgb();
}

/* the video palette of the four shades rgb0..rgb3 (32 ghosting steps each) */
static void apply_rgb() {
    uint32_t r, g, b;
    r = rgb0 >> 16;
    g = (rgb0 >> 8) & 0xFF;
    b = rgb0 & 0xFF;
    for (int i = 0; i < 32; ++i) {
        graphics_set_palette(i, RGB888(fast1of32(r, i), fast1of32(g, i), fast1of32(b, i)));
    }
    r = rgb1 >> 16;
    g = (rgb1 >> 8) & 0xFF;
    b = rgb1 & 0xFF;
    for (int i = 0; i < 32; ++i) {
        graphics_set_palette(i + 32, RGB888(fast1of32(r, i), fast1of32(g, i), fast1of32(b, i)));
    }
    r = rgb2 >> 16;
    g = (rgb2 >> 8) & 0xFF;
    b = rgb2 & 0xFF;
    for (int i = 0; i < 32; ++i) {
        graphics_set_palette(i + 64, RGB888(fast1of32(r, i), fast1of32(g, i), fast1of32(b, i)));
    }
    r = rgb3 >> 16;
    g = (rgb3 >> 8) & 0xFF;
    b = rgb3 & 0xFF;
    for (int i = 0; i < 32; ++i) {
        graphics_set_palette(i + 96, RGB888(fast1of32(r, i), fast1of32(g, i), fast1of32(b, i)));
    }
}

static uint32_t palette_random_state = 0;

static uint32_t palette_random_next() {
    if (!palette_random_state)
        palette_random_state = (uint32_t)time_us_64() ^ 0x9E3779B9u;
    palette_random_state ^= palette_random_state << 13;
    palette_random_state ^= palette_random_state >> 17;
    palette_random_state ^= palette_random_state << 5;
    return palette_random_state;
}

/* new random colours of the four shades (no selector is changed) */
static void random_rgb_fill() {
    rgb0 = preset_rgb0[palette_random_next() % count_of(preset_rgb0)];

    // Pick RGB1 from the whole B4:N4 row, then pick RGB2 from the
    // opposite temperature group.
    const uint8_t i1 = palette_random_next() % count_of(preset_rgb1);
    rgb1 = preset_rgb1[i1];
    if (i1 < RANDOM_RGB1_COLD_COUNT) {
        const uint8_t warm_count = count_of(preset_rgb2) - RANDOM_RGB2_COLD_COUNT;
        rgb2 = preset_rgb2[RANDOM_RGB2_COLD_COUNT + palette_random_next() % warm_count];
    } else {
        rgb2 = preset_rgb2[palette_random_next() % RANDOM_RGB2_COLD_COUNT];
    }

    rgb3 = preset_rgb3[palette_random_next() % count_of(preset_rgb3)];
}

/* F1..F4: a new random colour of one shade from its own pool */
static void random_shade(const unsigned k) {
    switch (k) {
        case 0: rgb0 = preset_rgb0[palette_random_next() % count_of(preset_rgb0)]; break;
        case 1: rgb1 = preset_rgb1[palette_random_next() % count_of(preset_rgb1)]; break;
        case 2: rgb2 = preset_rgb2[palette_random_next() % count_of(preset_rgb2)]; break;
        default: rgb3 = preset_rgb3[palette_random_next() % count_of(preset_rgb3)]; break;
    }
}

static void randomize_custom_palette() {
    if (settings.palette != PALETTE_CUSTOM_RANDOM) return;
    random_rgb_fill();
    update_palette();
}

static void apply_game_palette_on_load() {
    // Every game starts from the palette of the settings, not from the
    // previous game's linked one (it used to stay CUSTOM for good).  A
    // linked .ini then sets the colours of this game only.
    palette_cfg_restore();
    game_ini_linked = game_palette_ini_exists();
    palette_from_game = load_game_palette_ini();
    if (!palette_from_game) {
        if (settings.palette == PALETTE_CUSTOM_RANDOM) randomize_custom_palette();
        else update_palette();
    }
}

static void handle_palette_hotkeys() {
    const uint8_t shade = palette_shade_random_requested;
    if (shade) { // F1..F4: one shade, nothing saved or linked, the selector kept
        palette_shade_random_requested = 0;
        random_shade(shade - 1u);
        apply_rgb();
    }
    if (palette_random_requested) { // F6: all four on the fly, the selector kept
        palette_random_requested = false;
        random_rgb_fill();
        apply_rgb();
    }
    if (palette_random_persist_requested) { // F7: random as CUSTOM, linked to the game
        palette_random_persist_requested = false;
        random_rgb_fill();
        settings.palette = PALETTE_CUSTOM;
        settings.rgb0 = rgb0;
        settings.rgb1 = rgb1;
        settings.rgb2 = rgb2;
        settings.rgb3 = rgb3;
        update_palette();
        if (write_game_palette_ini()) {
            game_ini_linked = true;
            palette_from_game = true;
        }
    }
    if (palette_save_requested) { // F8
        palette_save_requested = false;
        if (write_game_palette_ini()) {
            game_ini_linked = true;
            palette_from_game = true;
        }
    }
    if (palette_default_requested) {
        palette_default_requested = false;
        settings.palette = 0;
        update_palette();
    }
}

static inline void stop_ay_sound() {
#ifdef HWAY
    SendAY(0);
    SendAY(AY_Enable);
#else
    PSG_reset(&psg);
#endif
}

static void menu_draw_header() {
    char blank[TEXTMODE_COLS + 1];
    memset(blank, ' ', TEXTMODE_COLS);
    blank[TEXTMODE_COLS] = '\0';
    for (unsigned y = 0; y < TEXTMODE_ROWS; ++y)
        draw_text(blank, 0, y, 7, 0);
    char footer[TEXTMODE_COLS];
    snprintf(footer, TEXTMODE_COLS, ":: %s ::", PICO_PROGRAM_NAME);
    draw_text(footer, TEXTMODE_COLS / 2 - strlen(footer) / 2, 0, 11, 1);
    snprintf(footer, TEXTMODE_COLS, ":: %s build %s %s ::", PICO_PROGRAM_VERSION_STRING, __DATE__, __TIME__);
    draw_text(footer, TEXTMODE_COLS / 2 - strlen(footer) / 2, TEXTMODE_ROWS - 1, 11, 1);
}

/* the items that need the running cartridge are grey without it */
static bool menu_item_available(const MenuItem *item, const bool running) {
    if (item->type == NONE) return false;
    if (item->type == RETURN) return running;
    if (item->callback == &save || item->callback == &load || item->type == GAME_INI)
        return running && game_loaded;
    if (item->type == START_RECORD || item->type == PLAY_RECORD)
        return menu_from_browser ? is_rom_filename(fb_location.filename)
                                 : running && game_loaded && !rom_image_damaged;
    return true;
}

void menu(bool running = true) {
    stop_ay_sound();
    bool exit = false;
    graphics_set_mode(TEXTMODE_DEFAULT);
    menu_draw_header();
    /* Opened with START+SELECT: wait for both to be released. START still
     * held chose the first item (Return to game) and SELECT left alone
     * closed the menu, so it shut at once. */
    while (gamepad1_bits.start || gamepad1_bits.select) sleep_ms(10);
    /* a launcher started this firmware (/.firmware): Hard Reset returns there */
    FILINFO marker;
    const bool return_to_launcher =
#if CH_EMBEDDED_RESIDENT
        !gamate_direct_boot() && // nobody to return to: the marker is a leftover
#endif
        f_stat("/.firmware", &marker) == FR_OK && !(marker.fattrib & AM_DIR);
    uint current_item = 0;
    while (!menu_item_available(&menu_items[current_item], running))
        current_item = (current_item + 1) % MENU_ITEMS_NUMBER;
    int8_t hex_digit = -1;
    bool blink = false;

    while (!exit) {
        if (filebrowser_toggle_requested) {
            filebrowser_toggle_requested = false;
            break;
        }
#if VGA
        if (settings.aspect_ratio == 2)
            gray_lines_menu = settings.gray_lines + 1;
        else if (settings.aspect_ratio == 0)
            gray_lines_menu = settings.gray_lines ? 2 : 1;
        else
            gray_lines_menu = 0;
#elif HDMI
        gray_lines_menu = settings.gray_lines ? 1 : 0;
#endif
        blink = !blink;
        bool hex_edit_mode = false;
        int8_t h_code = keyboard.h_code;
        for (int i = 0; i < MENU_ITEMS_NUMBER; i++) {
            uint8_t y = i + (TEXTMODE_ROWS - MENU_ITEMS_NUMBER >> 1);
            uint8_t x = TEXTMODE_COLS / 2 - 10;
            uint8_t color = 0xFF;
            uint8_t bg_color = 0x00;
            if (current_item == i) {
                color = 0x01;
                bg_color = 0xFF;
            }
            int pal = settings.palette;
            const MenuItem* item = &menu_items[i];
            if (i == current_item) {
                switch (item->type) {
                    case HEX:
                        if (item->max_value != 0 && settings.palette == PALETTE_CUSTOM_PRESET) {
                            uint8_t* preset = nullptr;
                            uint8_t preset_count = 0;
                            if (item->value == &rgb0) { preset = &settings.preset_rgb0; preset_count = count_of(preset_rgb0); }
                            if (item->value == &rgb1) { preset = &settings.preset_rgb1; preset_count = count_of(preset_rgb1); }
                            if (item->value == &rgb2) { preset = &settings.preset_rgb2; preset_count = count_of(preset_rgb2); }
                            if (item->value == &rgb3) { preset = &settings.preset_rgb3; preset_count = count_of(preset_rgb3); }
                            if (preset) {
                                if (gamepad1_bits.right && *preset + 1 < preset_count) (*preset)++;
                                if (gamepad1_bits.left && *preset > 0) (*preset)--;
                                update_palette();
                            }
                        } else if (item->max_value != 0 && settings.palette == PALETTE_CUSTOM) {
                            uint32_t* value = (uint32_t *)item->value;
                            if (h_code >= 0) {
                                if (hex_digit < 0) hex_digit = 0;
                                uint32_t vc = *value;
                                vc &= ~(0xF << (5 - hex_digit) * 4);
                                vc |= ((uint32_t)h_code << (5 - hex_digit) * 4);
                                if (vc <= item->max_value) {
                                    *value = vc;
                                    if (++hex_digit == 6) {
                                        h_code = -1;
                                        hex_digit = -1;
                                        keyboard.h_code = -1;
                                        current_item++;
                                    }
                                }
                                settings.rgb0 = rgb0;
                                settings.rgb1 = rgb1;
                                settings.rgb2 = rgb2;
                                settings.rgb3 = rgb3;
                                update_palette();
                                sleep_ms(125);
                                break;
                            }
                            if (gamepad1_bits.right && hex_digit == 5) {
                                hex_digit = -1;
                            } else if (gamepad1_bits.right && hex_digit < 6) {
                                hex_digit++;
                            }
                            if (h_code != 0xA) { // W/A for 'A' pressed
                                if (gamepad1_bits.left && hex_digit == -1) {
                                    hex_digit = 5;
                                } else if (gamepad1_bits.left && hex_digit >= 0) {
                                    hex_digit--;
                                }
                            }
                            if (gamepad1_bits.up && hex_digit >= 0 && hex_digit <= 5) {
                                uint32_t vc = *value + (1 << (5 - hex_digit) * 4);
                                if (vc < item->max_value) *value = vc;
                            }
                            if (gamepad1_bits.down && hex_digit >= 0 && hex_digit <= 5) {
                                uint32_t vc = *value - (1 << (5 - hex_digit) * 4);
                                if (vc < item->max_value) *value = vc;
                            }
                        }
                        break;
                    case INT:
                    case ARRAY:
#if VGA
                        if (item->value == &gray_lines_menu) {
                            if (settings.aspect_ratio == 2) {
                                if (gamepad1_bits.right && settings.gray_lines < 3) settings.gray_lines++;
                                if (gamepad1_bits.left && settings.gray_lines > 0) settings.gray_lines--;
                                gray_lines_menu = settings.gray_lines + 1;
                            } else if (settings.aspect_ratio == 0) {
                                if (gamepad1_bits.right) settings.gray_lines = 1;
                                if (gamepad1_bits.left) settings.gray_lines = 0;
                                gray_lines_menu = settings.gray_lines ? 2 : 1;
                            } else {
                                gray_lines_menu = 0;
                            }
                            break;
                        }
#elif HDMI
                        if (item->value == &gray_lines_menu) {
                            if (gamepad1_bits.right) settings.gray_lines = 2;
                            if (gamepad1_bits.left) settings.gray_lines = 0;
                            gray_lines_menu = settings.gray_lines ? 1 : 0;
                            break;
                        }
#endif
                        if (item->max_value != 0) {
                            uint8_t* value = (uint8_t *)item->value;
                            if (gamepad1_bits.right && *value < item->max_value) {
                                (*value)++;
                            }
                            if (gamepad1_bits.left && *value > 0) {
                                (*value)--;
                            }
                        }
                        break;
                    case CLOCKS:
                        if (gamepad1_bits.start || gamepad1_bits.a) {
                            clocks_menu();
                            menu_draw_header();
                            // Do not interpret the key that closed the submenu again.
                            while (gamepad1_bits.start || gamepad1_bits.a ||
                                   gamepad1_bits.b || gamepad1_bits.select)
                                sleep_ms(10);
                        }
                        break;
                    case RETURN:
                        if (gamepad1_bits.start)
                            exit = true;
                        break;

                    case START_RECORD:
                    case PLAY_RECORD:
                        if (gamepad1_bits.start && menu_item_available(item, running)) {
                            if (menu_from_browser) {
                                // the cartridge under the browser cursor
                                char path[sizeof(fb_location.directory) + sizeof(fb_location.filename)];
                                snprintf(path, sizeof(path), "%s\\%s", fb_location.directory, fb_location.filename);
                                const bool loaded = filebrowser_loadfile(path);
                                menu_draw_header();
                                while (gamepad1_bits.start) sleep_ms(10);
                                if (!loaded) break;
                            }
                            replay_start_mode = item->type == START_RECORD ? REPLAY_START_RECORD
                                                                           : REPLAY_START_PLAYBACK;
                            menu_relaunch_rom = true;
                            demo_active = demo_requested = demo_advance_pending = false;
                            gamate_demo_title_visible = false;
                            gamate_demo_countdown_visible = false;
                            reboot = true;
                            exit = true;
                        }
                        break;

                    case UNLINK_ALL:
                        if (gamepad1_bits.start) {
                            char line[TEXTMODE_COLS];
                            snprintf(line, sizeof(line), " Unlinked: %u (to /.config/gamate/unlinked) ",
                                     unlink_all_game_palettes());
                            draw_text(line, 0, TEXTMODE_ROWS - 1, 12, 1);
                            while (gamepad1_bits.start) sleep_ms(10);
                            sleep_ms(1300);
                            menu_draw_header();
                        }
                        break;

                    case HARD_RESET:
                        if (gamepad1_bits.start) {
                            // START held during the launcher's boot selects its USB mode
                            while (gamepad1_bits.start) sleep_ms(10);
                            const FRESULT fr = return_to_launcher ? f_unlink("/.firmware") : FR_OK;
                            if (fr == FR_OK || fr == FR_NO_FILE) {
                                replay_stop();
                                save_config();
                                gamate_safe_reset();
                            }
                            draw_text("Cannot remove /.firmware", 1, TEXTMODE_ROWS - 1, 12, 1);
                            sleep_ms(1300);
                            menu_draw_header();
                        }
                        break;

                    case START_DEMO:
                        if (gamepad1_bits.start) {
                            // the directory of the running cartridge, or the browser's one
                            snprintf(demo_dir, sizeof(demo_dir), "%s",
                                     running && game_loaded ? rom_dir : fb_location.directory);
                            if (!running) demo_requested = true;
                            demo_active = true;
                            demo_current_name[0] = '\0';
                            demo_advance_pending = true;
                            gamate_demo_title_visible = false;
            gamate_demo_countdown_visible = false;
                            reboot = true;
                            exit = true;
                        }
                        break;

                    case ROM_SELECT:
                        if (gamepad1_bits.start) {
                            reboot = true;
                            exit = true;
                        }
                        break;
                    case GAME_INI:
                        // Action is handled by the callback below; unavailable before a ROM is loaded.
                        break;
                    default:
                        break;
                }

                if (nullptr != item->callback && gamepad1_bits.start &&
                    (running || (item->type != GAME_INI && item->value != &settings.save_slot))) {
                    exit = item->callback();
                }
            }
            if (pal != settings.palette) {
                update_palette();
            }
            static char result[TEXTMODE_COLS];
            switch (item->type) {
                case HEX:
                    if (settings.palette == PALETTE_CUSTOM_PRESET) {
                        uint8_t pi = 0, pc = 0;
                        if (item->value == &rgb0) { pi = settings.preset_rgb0; pc = count_of(preset_rgb0); }
                        if (item->value == &rgb1) { pi = settings.preset_rgb1; pc = count_of(preset_rgb1); }
                        if (item->value == &rgb2) { pi = settings.preset_rgb2; pc = count_of(preset_rgb2); }
                        if (item->value == &rgb3) { pi = settings.preset_rgb3; pc = count_of(preset_rgb3); }
                        const unsigned rgb_index = item->value == &rgb0 ? 0 : item->value == &rgb1 ? 1 : item->value == &rgb2 ? 2 : 3;
                        snprintf(result, TEXTMODE_COLS, "RGB%u: <%06Xh> %u/%u ",
                                 rgb_index, *(uint32_t*)item->value, pi + 1, pc);
                    } else if (settings.palette == PALETTE_CUSTOM_RANDOM) {
                        const unsigned rgb_index = item->value == &rgb0 ? 0 : item->value == &rgb1 ? 1 : item->value == &rgb2 ? 2 : 3;
                        snprintf(result, TEXTMODE_COLS, "RGB%u: %06Xh RANDOM",
                                 rgb_index, *(uint32_t*)item->value);
                    } else {
                        snprintf(result, TEXTMODE_COLS, item->text, *(uint32_t*)item->value);
                    }
                    if (i == current_item && hex_digit >= 0 && hex_digit < 6) {
                        hex_edit_mode = true;
                        if (blink) {
                            result[hex_digit+6] = ' ';
                        }
                    }
                    break;
                case INT:
                    snprintf(result, TEXTMODE_COLS, item->text, *(uint8_t *)item->value);
                    break;
                case ARRAY:
                    snprintf(result, TEXTMODE_COLS, item->text, item->value_list[*(uint8_t *)item->value]);
                    break;
                case TEXT:
                    snprintf(result, TEXTMODE_COLS, item->text, item->value);
                    break;
                case CLOCKS:
                    snprintf(result, TEXTMODE_COLS, "Clocks: %u MHz, flash %lu MHz  ", (unsigned)clocks_now.cpu,
                             (unsigned long)((clocks_flash_hz() + MHZ / 2) / MHZ));
                    break;
                case GAME_INI:
                    if (!game_loaded) {
                        snprintf(result, TEXTMODE_COLS, "Save for this game [N/A]");
                        color = 6;
                    } else {
                        snprintf(result, TEXTMODE_COLS, "%s",
                                 game_ini_linked ? "Unlink game ini file    " : "Save for this game    ");
                    }
                    break;
                case HARD_RESET:
                    snprintf(result, TEXTMODE_COLS, "%s", return_to_launcher ? "Return to launcher" : item->text);
                    break;
                case NONE:
                    color = 6;
                default:
                    snprintf(result, TEXTMODE_COLS, "%s", item->text);
            }
            if (item->type != NONE && !menu_item_available(item, running)) {
                color = 6;
                bg_color = 0;
            }
            draw_text(result, x, y, color, bg_color);
            if (item->value == &settings.palette) {
                for (uint8_t p = 0; p < 4; ++p)
                    draw_palette_preview(TEXTMODE_COLS - 8 + p * 2, y, p, 2);
            } else if (item->type == HEX &&
                       (item->value == &rgb0 || item->value == &rgb1 ||
                        item->value == &rgb2 || item->value == &rgb3)) {
                const uint8_t p = item->value == &rgb0 ? 0 : item->value == &rgb1 ? 1 : item->value == &rgb2 ? 2 : 3;
                draw_palette_preview(TEXTMODE_COLS - 3, y, p, 3);
            }
        }

        if (gamepad1_bits.b || (gamepad1_bits.select && !gamepad1_bits.start))
            exit = true;

        if (gamepad1_bits.down && !hex_edit_mode) {
            do {
                current_item = (current_item + 1) % MENU_ITEMS_NUMBER;
            } while (!menu_item_available(&menu_items[current_item], running));
        }
        if (gamepad1_bits.up && !hex_edit_mode) {
            do {
                current_item = (current_item - 1 + MENU_ITEMS_NUMBER) % MENU_ITEMS_NUMBER;
            } while (!menu_item_available(&menu_items[current_item], running));
        }

        sleep_ms(125);
    }

#if SOFTTV
    tv_out_mode.color_index = settings.color_mode ? 1.0f : 0.0f;
#endif
#if VGA
    gamate_gray_level = settings.gray_level;
    gamate_gray_lines = settings.aspect_ratio == 2
        ? settings.gray_lines
        : (settings.aspect_ratio == 0 && settings.gray_lines ? 1 : 0);
    if (settings.aspect_ratio == 2) {
        graphics_set_offset(0, 0);
        graphics_set_mode(GRAPHICSMODE_ASPECT_2X);
    } else if (settings.aspect_ratio == 1) {
        graphics_set_offset(0, 0);
        graphics_set_mode(GRAPHICSMODE_ASPECT);
    } else {
        graphics_set_offset(0, 4);
        graphics_set_mode(GRAPHICSMODE_DEFAULT);
    }
#elif HDMI
    gamate_gray_level = settings.gray_level;
    gamate_gray_lines = settings.gray_lines ? 1 : 0;
    graphics_set_offset(0, 0);
    graphics_set_mode(settings.aspect_ratio ? GRAPHICSMODE_ASPECT : GRAPHICSMODE_3X3);
#elif SOFTTV
    tv_out_mode.tv_system = settings.tv_system ? g_TV_OUT_NTSC : g_TV_OUT_PAL;
    if (settings.aspect_ratio) {
        graphics_set_offset(0, 0);
        graphics_set_mode(GRAPHICSMODE_ASPECT);
    } else {
        graphics_set_offset(80, 40);
        graphics_set_mode(GRAPHICSMODE_DEFAULT);
    }
#else
    graphics_set_mode(GRAPHICSMODE_DEFAULT);
#endif
    if (settings.palette == PALETTE_CUSTOM) {
        settings.rgb0 = rgb0;
        settings.rgb1 = rgb1;
        settings.rgb2 = rgb2;
        settings.rgb3 = rgb3;
    }
    save_config();
}


#define AUDIO_FREQ 44100
#define AUDIO_BUFFER_LENGTH ((AUDIO_FREQ /60 +1) * 2)
static int16_t audio_buffer[AUDIO_BUFFER_LENGTH] = { 0 };

/* Renderer loop on Pico's second core */
void __time_critical_func(render_core)() {
    multicore_lockout_victim_init();


    graphics_init();

#ifndef HWAY
    i2s_config = i2s_get_default_config();
    i2s_config.sample_freq = AUDIO_FREQ;
    i2s_config.dma_trans_count = 1 + (AUDIO_FREQ / 60);
    i2s_volume(&i2s_config, 0);
    i2s_init(&i2s_config);
/* Typical AY-3-8910 configuration */
    PSG_init(&psg, 4'433'000 / 4, AUDIO_FREQ);
    PSG_setVolumeMode(&psg, 2); // AY style
    PSG_reset(&psg);

    psg.stereo_mask[0] = 0x01;
    psg.stereo_mask[1] = 0x03;
    psg.stereo_mask[2] = 0x02;
#else
    InitAY();
#endif

    const auto buffer = (uint8_t *)SCREEN;
    graphics_set_buffer(buffer, 160, 150);
    graphics_set_textbuffer(buffer);
    graphics_set_bgcolor(0x000000);
#if VGA
    graphics_set_offset(0, 0);
#else
    graphics_set_offset(80, 40);
#endif
    graphics_set_flashmode(false, false);
    sem_acquire_blocking(&vga_start_semaphore);
    nespad_tick();
    render_ready = true;

    // 60 FPS loop
    #define frame_tick (16666)
    uint64_t tick = time_us_64();
    uint64_t last_frame_tick = tick, last_sound_tick = tick;

    while (true) {

        if (tick >= last_frame_tick + frame_tick) {
#ifdef TFT
            refresh_lcd();
#endif
            nespad_tick();

            last_frame_tick = tick;
        }

#ifndef HWAY
        if (tick >= last_sound_tick + (1000000 / AUDIO_FREQ)) {
            PSG_calc_stereo(&psg, audio_buffer, AUDIO_BUFFER_LENGTH);
            i2s_dma_write(&i2s_config, audio_buffer);
            last_sound_tick = tick;
        }
#endif
        tick = time_us_64();

        ch_services_keyboard_poll();
        tight_loop_contents();
    }

    __unreachable();
}

int frame, frame_cnt = 0;
int frame_timer_start = 0;

extern "C" uint8_t __time_critical_func(Rd6502)(uint16_t address) {
    if (address <= 0x1FFF) {
        return RAM[address & 1023];
    }

    if (address >= 0x6000 && address <= 0x9FFF) {
        if (protection < 8) {
            return ((0x47 >> (7 - protection++)) & 1) << 1;
        }

        return ROM[bank0_offset + (address - 0x6000)];
    }

    if (address >= 0xA000 && address <= 0xDFFF) {
        return ROM[bank1_offset + (address - 0xA000)];
    }

    if (address >= 0x5000 && address <= 0x53FF) {
//        if ((address & 7) == 6)
            return vdp_read();
//        exit(1);
    }

    if (address >= 0x5A00 && address <= 0x5AFF) {
        return 0x5B;
    }

    // INPUT
    if (address == 0x4400) {
        return (uint8_t)~replay_input;
    }

    if (address == 0x4800) {
        return 0;

    }

    // BIOS
    if (address >= 0xE000) {
        return BIOS[address & 4095];
    }

//    printf("READ >>>>>>>>> WTF %04x %04x\r\n", address, m6502_registers.PC);
    return 0xFF;
}

extern "C" void __time_critical_func(Wr6502)(uint16_t address, uint8_t value) {
    if (address <= 0x1FFF) {
        RAM[address & 1023] = value;
        return;
    }

    if (address >= 0x4000 && address <= 0x43FF) {
#ifndef HWAY
        PSG_writeReg(&psg, address & 0xf, value);
#else
        WriteAY(address & 0xf, value);
#endif
        return;
    }

    if (address >= 0x5000 && address <= 0x53FF) {
        return vdp_write(address, value);
    }

    if (address >= 0x5900 && address <= 0x59FF) {
        return;
    }

    // 4in1 mapper switch first 16kb
    if (address == 0x8000) {
        bank0_offset = 0x4000 * value;
        return;
    }

    // regular mapper switch second 16kb
    if (address == 0xC000) {
        bank1_offset = 0x4000 * value;
        return;
    }

    //printf("WRITE >>>>>>>>> WTF %04x\r\n", address);
//    exit(1);
}

byte Loop6502(M6502 *R) {
    return INT_QUIT;
}

int __time_critical_func(main)() {
    activity_led_init(); // the LED: SD card and flash erase/program only
    launcher_owner = ch_launcher_take_owner((uint32_t)(uintptr_t)&__flash_binary_start);
#if CH_EMBEDDED_RESIDENT
    gamate_run_install_order();
#endif
    detect_flash_size(); // before the clocks change and core 1 starts
    const bool clocks_reset = clocks_reset_magic == CLOCKS_RESET_MAGIC;
    clocks_reset_magic = 0;
    if (!clocks_set(clocks_default.cpu, clocks_default.flash, clocks_default.voltage))
        clocks_now.cpu = (uint16_t)(clock_get_hz(clk_sys) / MHZ);
#if PICO_RP2350
    if (gamate_psram_init() && gamate_psram_size() != 0)
        ROM = (uint8_t *)GAMATE_PSRAM_BASE;
#endif

    /* Common's keyboard, gamepad and USB host: polled on core1 (render_core),
       initialized here, before the other PIO users claim their machines */
    ch_keyboard_set_report_hook(process_kbd_report);
    ch_services_input_use_core1();
    ch_services_input_init();

    sem_init(&vga_start_semaphore, 0, 1);
    multicore_launch_core1(render_core);
    sem_release(&vga_start_semaphore);
    while (!render_ready) tight_loop_contents();

    load_config();
#if CH_EMBEDDED_RESIDENT
    // the order of the last start was not done: its request is of no use
    if (launcher_install_failed && sd_mount() == FR_OK) f_unlink(CH_HANDOFF_REQUEST_FILE);
#endif
    // Give the input poller time to sample SELECT on startup.
    sleep_ms(100);
    if (clocks_reset || gamepad1_bits.select) {
        clocks_save_config();
    } else {
        clock_settings_t saved;
        if (clocks_load_config(saved) && !(saved == clocks_now))
            clocks_apply(saved);
    }
    update_palette();

    bool need_browser = true;
    bool direct_browser_loaded_game = false;
    while (true) {
        if (need_browser) {
            graphics_set_mode(TEXTMODE_DEFAULT);
            /* Silence AY before entering the ROM browser, including
             * demo termination. Works for both HWAY and emulated AY. */
            stop_ay_sound();
            /* The file browser is always a manual/non-demo state. */
            demo_active = false;
            demo_requested = false;
            demo_advance_pending = false;
            gamate_demo_title_visible = false;
            gamate_demo_countdown_visible = false;
            ch_application_menu_entry();
            if (browser_f10_menu) {
                browser_f10_menu = false;
                menu_from_browser = true;
                menu(false);
                menu_from_browser = false;
                reboot = false;
                if (menu_relaunch_rom) {
                    // Start/Play recording: the cartridge under the cursor is loaded
                    menu_relaunch_rom = false;
                } else {
                    if (!demo_requested) continue;
                    demo_advance_pending = false;
                }
            }

            if (demo_requested) {
                demo_active = true;
                demo_current_name[0] = '\0';
                if (!demo_load_next_rom(nullptr)) {
                    demo_active = false;
                    continue;
                }
            } else {
                demo_active = false;
                gamate_demo_title_visible = false;
            gamate_demo_countdown_visible = false;
            }
            if (rom_image_damaged) continue;
            need_browser = false;
        }
        graphics_set_buffer((uint8_t *)SCREEN, 160, 150);

#if SOFTTV
        tv_out_mode.color_index = settings.color_mode ? 1.0f : 0.0f;
#endif
#if VGA
        gamate_gray_level = settings.gray_level;
        gamate_gray_lines = settings.aspect_ratio == 2
            ? settings.gray_lines
            : (settings.aspect_ratio == 0 && settings.gray_lines ? 1 : 0);
        if (settings.aspect_ratio == 2) {
            graphics_set_offset(0, 0);
            graphics_set_mode(GRAPHICSMODE_ASPECT_2X);
        } else if (settings.aspect_ratio == 1) {
            graphics_set_offset(0, 0);
            graphics_set_mode(GRAPHICSMODE_ASPECT);
        } else {
            graphics_set_offset(0, 4);
            graphics_set_mode(GRAPHICSMODE_DEFAULT);
        }
#elif HDMI
        gamate_gray_level = settings.gray_level;
        gamate_gray_lines = settings.gray_lines ? 1 : 0;
        graphics_set_offset(0, 0);
        graphics_set_mode(settings.aspect_ratio ? GRAPHICSMODE_ASPECT : GRAPHICSMODE_3X3);
#elif SOFTTV
        tv_out_mode.tv_system = settings.tv_system ? g_TV_OUT_NTSC : g_TV_OUT_PAL;
        if (settings.aspect_ratio) {
            graphics_set_offset(0, 0);
            graphics_set_mode(GRAPHICSMODE_ASPECT);
        } else {
            graphics_set_offset(80, 40);
            graphics_set_mode(GRAPHICSMODE_DEFAULT);
        }
#else
        settings.aspect_ratio = false;
        graphics_set_mode(GRAPHICSMODE_DEFAULT);
#endif

        start_time = time_us_64();
        memset(RAM, 0xFF, sizeof(RAM));
        memset(VRAM, 0x0, sizeof(VRAM));

        bank0_offset = 0;
        bank1_offset = 0x4000;
        protection = 0;

        Reset6502(&cpu);
        cpu.IPeriod = 32768;

        if (replay_start_mode == REPLAY_START_RECORD)
            replay_start_recording();
        else if (replay_start_mode == REPLAY_START_PLAYBACK)
            replay_start_playback();
        else
            replay_stop();
        replay_start_mode = REPLAY_START_NONE;

        while (!reboot) {
            handle_palette_hotkeys();

            if (filebrowser_toggle_requested) {
                filebrowser_toggle_requested = false;
                const uint32_t previous_load_generation = game_load_generation;

                const uint64_t browser_started_at = time_us_64();
                // The browser remounts FatFs. Finalize recording/playback first.
                replay_stop();
                demo_requested = false;

                graphics_set_mode(TEXTMODE_DEFAULT);
                stop_ay_sound();
                filebrowser(true);

                if (demo_requested) {
                    demo_active = true;
                    demo_current_name[0] = '\0';
                    if (demo_load_next_rom(nullptr)) {
                        direct_browser_loaded_game = true;
                        reboot = true;
                        continue;
                    }
                    demo_active = false;
                    demo_requested = false;
                }

                if (rom_image_damaged) {
                    game_loaded = false;
                    demo_active = demo_requested = demo_advance_pending = false;
                    reboot = true;
                    continue;
                }

                if (game_load_generation != previous_load_generation) {
                    /* A ROM selected from the browser is a normal manual game,
                     * even when the browser was opened from Demo. Do not let
                     * the old Demo timer/state survive into the selected ROM. */
                    demo_active = false;
                    demo_requested = false;
                    demo_advance_pending = false;
                    demo_game_started_at = 0;
                    demo_title_until = 0;
                    gamate_demo_title_visible = false;
            gamate_demo_countdown_visible = false;
                    direct_browser_loaded_game = true;
                    reboot = true;
                    continue;
                }

                if (browser_f10_menu) {
                    browser_f10_menu = false;
                    menu_from_browser = true;
                    menu();
                    menu_from_browser = false;
                    if (reboot) continue;
                }
                if (demo_active && demo_game_started_at) {
                    const uint64_t pause = time_us_64() - browser_started_at;
                    demo_game_started_at += pause;
                    demo_title_until += pause;
                }


                graphics_set_buffer((uint8_t *)SCREEN, 160, 150);
#if VGA
                gamate_gray_level = settings.gray_level;
                gamate_gray_lines = settings.aspect_ratio == 2
                    ? settings.gray_lines
                    : (settings.aspect_ratio == 0 && settings.gray_lines ? 1 : 0);
                if (settings.aspect_ratio == 2) {
                    graphics_set_offset(0, 0);
                    graphics_set_mode(GRAPHICSMODE_ASPECT_2X);
                } else if (settings.aspect_ratio == 1) {
                    graphics_set_offset(0, 0);
                    graphics_set_mode(GRAPHICSMODE_ASPECT);
                } else {
                    graphics_set_offset(0, 4);
                    graphics_set_mode(GRAPHICSMODE_DEFAULT);
                }
#elif HDMI
                gamate_gray_level = settings.gray_level;
                gamate_gray_lines = settings.gray_lines ? 1 : 0;
                graphics_set_offset(0, 0);
                graphics_set_mode(settings.aspect_ratio ? GRAPHICSMODE_ASPECT : GRAPHICSMODE_3X3);
#elif SOFTTV
                tv_out_mode.tv_system = settings.tv_system ? g_TV_OUT_NTSC : g_TV_OUT_PAL;
                if (settings.aspect_ratio) {
                    graphics_set_offset(0, 0);
                    graphics_set_mode(GRAPHICSMODE_ASPECT);
                } else {
                    graphics_set_offset(80, 40);
                    graphics_set_mode(GRAPHICSMODE_DEFAULT);
                }
#else
                settings.aspect_ratio = false;
                graphics_set_mode(GRAPHICSMODE_DEFAULT);
#endif
            }

            static uint8_t last_quick_slot = 0;
            const uint8_t quick_slot = fxPressedV;
            if (quick_slot && quick_slot != last_quick_slot) {
                // Quick-state leaves recording intact. Only cancel Demo if
                // this actually is a Demo session.
                if (demo_active) {
                    demo_active = false;
                    demo_requested = false;
                    demo_advance_pending = false;
                    demo_game_started_at = 0;
                    demo_title_until = 0;
                    gamate_demo_title_visible = false;
                    gamate_demo_countdown_visible = false;
                }
                if (altPressed) {
                    settings.save_slot = quick_slot;
                    load();
                } else if (ctrlPressed) {
                    settings.save_slot = quick_slot;
                    save();
                }
            }
            last_quick_slot = quick_slot;
            quick_save_load(); // gamepad START+DOWN / START+UP
            replay_begin_frame();

            Run6502(&cpu); Int6502(&cpu, INT_IRQ); // There's a timer that fires
            cpu.IPeriod = 32768;                   // an IRQ every
            Run6502(&cpu); Int6502(&cpu, INT_IRQ); // 32768 clocks (approx. 135.28Hz).

            cpu.IPeriod = 7364;
            Run6502(&cpu);
            screen_update((uint8_t *)SCREEN, settings.ghosting); // It takes exactly 72900 clocks at 4.433MHz per frame.
            replay_end_frame();
            replay_update_rec_osd();

            if (demo_active) {
                gamate_demo_title_visible = settings.demo_name && gamate_demo_title_width != 0 &&
                                            time_us_64() < demo_title_until;
                demo_update_countdown();
                const uint8_t duration_index = settings.demo_duration < count_of(demo_seconds)
                                             ? settings.demo_duration : 0;
                const uint64_t duration_us = (uint64_t)demo_seconds[duration_index] * 1000000ull;
                if (time_us_64() - demo_game_started_at >= duration_us) {
                    demo_advance_pending = true;
                    reboot = true;
                }
            }

            cpu.IPeriod = 32768 - 7364;

            if (gamepad1_bits.start && gamepad1_bits.select) {
                menu();
            }

            if (limit_fps) {
                if (++frame_cnt == 6) {
                    while (time_us_64() - frame_timer_start < 16666 * 6);  // 60 Hz
                    frame_timer_start = time_us_64();
                    frame_cnt = 0;
                }
            }

            tight_loop_contents();
        }

        if (demo_active && demo_advance_pending) {
            demo_advance_pending = false;
            stop_ay_sound();
            if (demo_load_next_rom(demo_current_name)) {
                reboot = false;
                continue;
            }
            demo_active = false;
            gamate_demo_title_visible = false;
            gamate_demo_countdown_visible = false;
        }

        reboot = false;
        if (direct_browser_loaded_game || menu_relaunch_rom) {
            // a cartridge from the F10 browser, or Start/Play recording
            direct_browser_loaded_game = false;
            menu_relaunch_rom = false;
            need_browser = false;
            continue;
        }
        /* Normal Demo ROM-to-ROM transitions continue above. Any path
         * reaching the browser must leave no Demo state behind. */
        demo_active = false;
        demo_requested = false;
        demo_advance_pending = false;
        gamate_demo_title_visible = false;
        gamate_demo_countdown_visible = false;
        need_browser = true;
    }
    __unreachable();
}
