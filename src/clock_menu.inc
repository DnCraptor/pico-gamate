/* Included by main.cpp after the existing configuration helpers.
 * The low-level clocks.c controller is shared in design with pico-gameboy;
 * this part binds it to Gamate's input, menu and board-specific settings. */

/* Keep the existing firmware startup frequency selection. */
#if (PICO_RP2040 && !defined(CPU_FREQ)) || (PICO_RP2350 && defined(SOFTTV))
static constexpr uint16_t default_cpu_mhz = 378;
#else
static constexpr uint16_t default_cpu_mhz = 252;
#endif

#if PICO_RP2350
static const uint16_t cpu_freqs[] = { 252, 366, 378, 396, 404, 408, 412, 416, 420, 424, 432, 504, 528 };
static const uint16_t flash_opts[] = { 66, 84, 100, 133, 166 };
static const int16_t volt_opts[] = { CLOCKS_VOLTAGE_AUTO, VREG_VOLTAGE_1_30, VREG_VOLTAGE_1_35,
    VREG_VOLTAGE_1_40, VREG_VOLTAGE_1_50, VREG_VOLTAGE_1_60, VREG_VOLTAGE_1_65,
    VREG_VOLTAGE_1_70, VREG_VOLTAGE_1_80 };
static const char* const volt_labels[] = { "Auto", "1.30 V", "1.35 V", "1.40 V", "1.50 V",
    "1.60 V", "1.65 V", "1.70 V", "1.80 V" };
#define CONFIG_FLASH_KEY "flash_freq"
#else
static const uint16_t cpu_freqs[] = { 252, 366, 378, 396, 404, 408, 412, 416, 420, 424, 432 };
static const uint16_t flash_opts[] = { 2, 4, 6, 8 };
static const int16_t volt_opts[] = { CLOCKS_VOLTAGE_AUTO };
#define CONFIG_FLASH_KEY "flash_div"
#endif
static const uint16_t psram_opts[] = { 66, 84, 100, 133, 166 };

struct clock_settings_t {
    uint16_t cpu, flash, psram;
    int16_t voltage;
    bool operator==(const clock_settings_t& o) const {
        return cpu == o.cpu && flash == o.flash && psram == o.psram && voltage == o.voltage;
    }
};

static constexpr clock_settings_t clocks_default = { default_cpu_mhz, CLOCKS_FLASH_DEFAULT,
    GAMATE_PSRAM_DEFAULT_MHZ, CLOCKS_VOLTAGE_AUTO };
static clock_settings_t clocks_now = clocks_default;

template<typename T, size_t N>
static uint8_t clock_index(const T (&values)[N], int value, uint8_t fallback = 0xff) {
    for (size_t i = 0; i < N; ++i)
        if (values[i] == value) return (uint8_t)i;
    return fallback;
}

static void clocks_config_path(char* path, size_t size) {
    snprintf(path, size, "/.config/gamate/%s/%s/clocks.cfg",
             config_platform_name(), config_video_name());
}

/* Keep the v4/v5 emulator.cfg format intact. This small independent file is
 * written only after a successful live apply, or by the recovery path. */
static bool clocks_load_config(clock_settings_t& result) {
    char path[256];
    clocks_config_path(path, sizeof path);
    FIL file;
    if (f_open(&file, path, FA_READ) != FR_OK) return false;
    char data[128] = {};
    UINT got = 0;
    const FRESULT fr = f_read(&file, data, sizeof data - 1, &got);
    const FRESULT close_fr = f_close(&file);
    if (fr != FR_OK || close_fr != FR_OK || !got || got == sizeof data - 1) return false;
    unsigned cpu, flash, psram;
    int voltage;
    if (sscanf(data, "cpu_freq=%u\n" CONFIG_FLASH_KEY "=%u\npsram_freq=%u\nvoltage=%d",
               &cpu, &flash, &psram, &voltage) != 4) return false;
    if (cpu > UINT16_MAX || flash > UINT16_MAX || psram > UINT16_MAX ||
        clock_index(cpu_freqs, (int)cpu) == 0xff || clock_index(flash_opts, (int)flash) == 0xff ||
        clock_index(psram_opts, (int)psram) == 0xff || clock_index(volt_opts, voltage) == 0xff)
        return false;
    result = { (uint16_t)cpu, (uint16_t)flash, (uint16_t)psram, (int16_t)voltage };
    return true;
}

static bool clocks_save_config() {
    char path[256], data[128];
    clocks_config_path(path, sizeof path);
    const int len = snprintf(data, sizeof data,
        "cpu_freq=%u\r\n" CONFIG_FLASH_KEY "=%u\r\npsram_freq=%u\r\nvoltage=%d\r\n",
        (unsigned)clocks_now.cpu, (unsigned)clocks_now.flash, (unsigned)clocks_now.psram,
        (int)clocks_now.voltage);
    if (len <= 0 || len >= (int)sizeof data) return false;
    FIL file;
    if (f_open(&file, path, FA_CREATE_ALWAYS | FA_WRITE) != FR_OK) return false;
    UINT written = 0;
    const FRESULT fr = f_write(&file, data, (UINT)len, &written);
    const FRESULT close_fr = f_close(&file);
    return fr == FR_OK && close_fr == FR_OK && written == (UINT)len;
}

static bool clocks_apply(const clock_settings_t& s) {
    if (render_ready) multicore_lockout_start_blocking();
    const bool ok = clocks_set(s.cpu, s.flash, s.voltage);
    if (ok) {
        clocks_now = s;
        gamate_psram_set_max_mhz(s.psram);
        gamate_psram_reclock();
        adjust_clk();
#ifdef HWAY
        AY_reclock();
#else
        i2s_reclock(&i2s_config);
#endif
        nespad_reclock(clock_get_hz(clk_sys) / KHZ);
        ps2kbd.reclock();
        sdcard_reclock();
    }
    if (render_ready) multicore_lockout_end_blocking();
    return ok;
}

/* Edge-triggered keys: entering/leaving Clocks cannot apply or select again
 * from a held Start, and holding a direction does not jump over steps. */
enum : uint8_t { CLK_A = 1, CLK_B = 2, CLK_START = 4, CLK_SELECT = 8,
                CLK_UP = 16, CLK_DOWN = 32, CLK_LEFT = 64, CLK_RIGHT = 128 };
static uint8_t clocks_input() {
    return (gamepad1_bits.a ? CLK_A : 0) | (gamepad1_bits.b ? CLK_B : 0) |
        (gamepad1_bits.start ? CLK_START : 0) | (gamepad1_bits.select ? CLK_SELECT : 0) |
        (gamepad1_bits.up ? CLK_UP : 0) | (gamepad1_bits.down ? CLK_DOWN : 0) |
        (gamepad1_bits.left ? CLK_LEFT : 0) | (gamepad1_bits.right ? CLK_RIGHT : 0);
}

static void clocks_menu() {
    enum { ITEM_CPU, ITEM_VOLT, ITEM_FLASH, ITEM_PSRAM };
    uint8_t items[4];
    unsigned count = 0;
    items[count++] = ITEM_CPU;
#if PICO_RP2350
    items[count++] = ITEM_VOLT;
#endif
    items[count++] = ITEM_FLASH;
    if (gamate_psram_available()) items[count++] = ITEM_PSRAM;

    uint8_t cpu_idx, flash_idx, psram_idx, volt_idx;
    const auto sync = [&]() {
        cpu_idx = clock_index(cpu_freqs, clocks_now.cpu, 0);
        flash_idx = clock_index(flash_opts, clocks_now.flash, 0);
        psram_idx = clock_index(psram_opts, clocks_now.psram, 0);
        volt_idx = clock_index(volt_opts, clocks_now.voltage, 0);
    };
    sync();
    bool applied = false;
    unsigned cursor = 0;
    uint8_t previous = clocks_input();
    draw_window("Clocks", 0, 0, TEXTMODE_COLS, TEXTMODE_ROWS);
    for (;;) {
        const uint8_t held = clocks_input();
        const uint8_t pressed = held & ~previous;
        previous = held;
        if ((pressed & (CLK_B | CLK_SELECT)) || filebrowser_toggle_requested) {
            filebrowser_toggle_requested = false;
            if (applied && !clocks_save_config()) {
                draw_text("Clock settings not saved!", 2, 22, 12, 0);
                sleep_ms(1200);
            }
            return;
        }
        if ((pressed & CLK_DOWN) && cursor + 1 < count) ++cursor;
        if ((pressed & CLK_UP) && cursor) --cursor;
        uint8_t* value = &cpu_idx;
        unsigned max = count_of(cpu_freqs) - 1;
        switch (items[cursor]) {
            case ITEM_VOLT: value = &volt_idx; max = count_of(volt_opts) - 1; break;
            case ITEM_FLASH: value = &flash_idx; max = count_of(flash_opts) - 1; break;
            case ITEM_PSRAM: value = &psram_idx; max = count_of(psram_opts) - 1; break;
            default: break;
        }
        if ((pressed & CLK_RIGHT) && *value < max) ++*value;
        if ((pressed & CLK_LEFT) && *value) --*value;
        if (pressed & (CLK_A | CLK_START)) {
            const clock_settings_t selected = { cpu_freqs[cpu_idx], flash_opts[flash_idx],
                psram_opts[psram_idx], volt_opts[volt_idx] };
            if (clocks_apply(selected)) {
                applied = true;
                draw_text("Applied                    ", 2, 22, 10, 0);
            } else {
                draw_text("PLL cannot make this clock ", 2, 22, 12, 0);
            }
            sync();
        }
        const auto colour = [&](uint8_t i) { return items[cursor] == i ? 0 : 7; };
        const auto bg = [&](uint8_t i) { return items[cursor] == i ? 15 : 0; };
        char line[40];
        snprintf(line, sizeof line, "CPU clock: %3u MHz", (unsigned)cpu_freqs[cpu_idx]);
        draw_text(line, 2, 2, colour(ITEM_CPU), bg(ITEM_CPU));
#if PICO_RP2350
        snprintf(line, sizeof line, "Voltage:   %-6s", volt_labels[volt_idx]);
        draw_text(line, 2, 3, colour(ITEM_VOLT), bg(ITEM_VOLT));
#endif
        snprintf(line, sizeof line, "  VREG: %4lu mV     ", (unsigned long)clocks_voltage_mv());
        draw_text(line, 2, 4, 6, 0);
#if PICO_RP2350
        snprintf(line, sizeof line, "Flash max: %3u MHz", (unsigned)flash_opts[flash_idx]);
#else
        snprintf(line, sizeof line, "Flash div: %3u    ", (unsigned)flash_opts[flash_idx]);
#endif
        draw_text(line, 2, 6, colour(ITEM_FLASH), bg(ITEM_FLASH));
        snprintf(line, sizeof line, "  Flash: %3lu MHz     ",
                 (unsigned long)((clocks_flash_hz() + MHZ / 2) / MHZ));
        draw_text(line, 2, 7, 6, 0);
#if PICO_RP2350
        snprintf(line, sizeof line, "PSRAM max: %3u MHz", (unsigned)psram_opts[psram_idx]);
        draw_text(line, 2, 9, gamate_psram_available() ? colour(ITEM_PSRAM) : 6, bg(ITEM_PSRAM));
        if (gamate_psram_available())
            snprintf(line, sizeof line, "  PSRAM: %3lu MHz     ",
                     (unsigned long)((gamate_psram_clock_hz() + MHZ / 2) / MHZ));
        else
            snprintf(line, sizeof line, "  No PSRAM            ");
        draw_text(line, 2, 10, 6, 0);
#endif
        draw_text("Left/Right: change A/Start: apply", 2, 12, 7, 0);
        draw_text("B: back and save applied clocks", 2, 13, 7, 0);
        draw_text("No picture: Ctrl+Home to reset", 2, 18, 7, 0);
        draw_text("Or hold Select while powering on", 2, 19, 7, 0);
        sleep_ms(25);
    }
}
