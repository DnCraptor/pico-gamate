#include "graphics.h"
#include <stdio.h>
#include <string.h>
#include "malloc.h"
#include <stdalign.h>
#include "hardware/dma.h"
#include "hardware/pio.h"
#include "pico/time.h"
#include "pico/multicore.h"
#include "hardware/clocks.h"

extern volatile uint8_t gamate_gray_lines;
extern volatile uint8_t gamate_gray_level;
extern volatile uint8_t gamate_hdmi_aspect_mode;
extern volatile bool gamate_demo_title_visible;
extern volatile uint16_t gamate_demo_title_width;
extern uint8_t gamate_demo_title_bitmap[8][316];
extern volatile bool gamate_demo_countdown_visible;
extern volatile uint8_t gamate_demo_countdown_width;
extern uint8_t gamate_demo_countdown_bitmap[8][18];
#include "gamate_photo.h"

//PIO параметры
static uint offs_prg0 = 0;
static uint offs_prg1 = 0;

//SM
static int SM_video = -1;
static int SM_conv = -1;

//активный видеорежим
static enum graphics_mode_t graphics_mode = GRAPHICSMODE_DEFAULT;

//буфер  палитры 256 цветов в формате R8G8B8
static uint32_t palette[256];


#define SCREEN_WIDTH (320)
#define SCREEN_HEIGHT (240)
//графический буфер
static uint8_t* __scratch_y("hdmi_ptr_1") graphics_buffer = NULL;
static int graphics_buffer_width = 0;
static int graphics_buffer_height = 0;
static int graphics_buffer_shift_x = 0;
static int graphics_buffer_shift_y = 0;

// Gamate bezel cache. The source asset lives in flash, but the scanline IRQ
// only accesses these SRAM copies.
static uint8_t* gamate_hdmi_outside_sram = NULL;
static uint8_t* gamate_hdmi_sides_sram = NULL;
static uint8_t gamate_hdmi_scale_x[GAMATE_HDMI_W];
static uint8_t gamate_hdmi_scale_y[GAMATE_HDMI_H];
static bool gamate_hdmi_ready = false;
/* 4:3 uses the complete logical 320x240 HDMI active raster.
 * Precompute source coordinates so the DMA IRQ performs no division. */
static uint8_t gamate_hdmi_4x3_scale_x[SCREEN_WIDTH];
static uint8_t gamate_hdmi_4x3_scale_y[SCREEN_HEIGHT];
static uint8_t gamate_hdmi_demo_fg = 0;
static uint32_t gamate_hdmi_demo_fg_luma = 0;
static uint8_t gamate_hdmi_gray = 128;

//текстовый буфер
uint8_t* text_buffer = NULL;


//DMA каналы
//каналы работы с первичным графическим буфером
static int dma_chan_ctrl;
static int dma_chan;
//каналы работы с конвертацией палитры
static int dma_chan_pal_conv_ctrl;
static int dma_chan_pal_conv;

//DMA буферы
//основные строчные данные
static uint32_t* __scratch_y("hdmi_ptr_3") dma_lines[2] = {NULL,NULL};
static uint32_t* __scratch_y("hdmi_ptr_4") DMA_BUF_ADDR[2];

/* Gray-line mode keeps the proven HDMI DMA/PIO/TMDS path intact.
 * This extra buffer holds one alternate palette-index scanline. */
static alignas(4) uint8_t gamate_hdmi_gray_dma_line[400];
static uint32_t* gamate_hdmi_gray_dma_addr =
    (uint32_t *)gamate_hdmi_gray_dma_line;

//ДМА палитра для конвертации
//в хвосте этой памяти выделяется dma_data
static alignas(4096)
uint32_t conv_color[1224];


//индекс, проверяющий зависание
static uint32_t irq_inx = 0;

static inline uint8_t gamate_hdmi_palette_slot(const int i) {
    return (i < 112) ? (uint8_t)(128 + i) : (uint8_t)(244 + i - 112);
}

static void gamate_hdmi_prepare_4x3_scaling(void) {
    for (int x = 0; x < SCREEN_WIDTH; x++)
        gamate_hdmi_4x3_scale_x[x] = (uint8_t)((x * 160) / SCREEN_WIDTH);
    for (int y = 0; y < SCREEN_HEIGHT; y++)
        gamate_hdmi_4x3_scale_y[y] = (uint8_t)((y * 150) / SCREEN_HEIGHT);
}

static bool gamate_hdmi_prepare_sram() {
    if (gamate_hdmi_ready) return true;

    gamate_hdmi_outside_sram = (uint8_t *)malloc(GAMATE_HDMI_OUTSIDE_SIZE);
    gamate_hdmi_sides_sram = (uint8_t *)malloc(GAMATE_HDMI_SIDES_SIZE);
    if (!gamate_hdmi_outside_sram || !gamate_hdmi_sides_sram) {
        free(gamate_hdmi_outside_sram);
        free(gamate_hdmi_sides_sram);
        gamate_hdmi_outside_sram = NULL;
        gamate_hdmi_sides_sram = NULL;
        return false;
    }

    memcpy(gamate_hdmi_outside_sram, gamate_hdmi_outside, GAMATE_HDMI_OUTSIDE_SIZE);
    memcpy(gamate_hdmi_sides_sram, gamate_hdmi_sides, GAMATE_HDMI_SIDES_SIZE);

    for (int x = 0; x < GAMATE_HDMI_W; x++)
        gamate_hdmi_scale_x[x] = (uint8_t)((x * 160) / GAMATE_HDMI_W);
    for (int y = 0; y < GAMATE_HDMI_H; y++)
        gamate_hdmi_scale_y[y] = (uint8_t)((y * 150) / GAMATE_HDMI_H);

    gamate_hdmi_ready = true;
    return true;
}

static void gamate_hdmi_load_photo_palette() {
    const int gray = (int)(gamate_gray_level & 3u) * 0x55;
    uint32_t gray_error = UINT32_MAX;
    if (gray == 0) gamate_hdmi_gray = 255;
    for (int i = 0; i < GAMATE_HDMI_PALETTE_SIZE; i++) {
        const uint32_t rgb = gamate_hdmi_palette_rgb[i];
        graphics_set_palette(gamate_hdmi_palette_slot(i), rgb);
        const int dr = (int)((rgb >> 16) & 0xff) - gray;
        const int dg = (int)((rgb >> 8) & 0xff) - gray;
        const int db = (int)(rgb & 0xff) - gray;
        const uint32_t error = (uint32_t)(dr * dr + dg * dg + db * db);
        if (gray != 0 && error < gray_error) {
            gray_error = error;
            gamate_hdmi_gray = gamate_hdmi_palette_slot(i);
        }
    }
}

static void gamate_hdmi_load_text_palette() {
    static const uint32_t colors[16] = {
        RGB888(0x00, 0x00, 0x00), RGB888(0x00, 0x00, 0xC4),
        RGB888(0x00, 0xC4, 0x00), RGB888(0x00, 0xC4, 0xC4),
        RGB888(0xC4, 0x00, 0x00), RGB888(0xC4, 0x00, 0xC4),
        RGB888(0xC4, 0x7E, 0x00), RGB888(0xC4, 0xC4, 0xC4),
        RGB888(0x4E, 0x4E, 0x4E), RGB888(0x4E, 0x4E, 0xDC),
        RGB888(0x4E, 0xDC, 0x4E), RGB888(0x4E, 0xF3, 0xF3),
        RGB888(0xDC, 0x4E, 0x4E), RGB888(0xF3, 0x4E, 0xF3),
        RGB888(0xF3, 0xF3, 0x4E), RGB888(0xFF, 0xFF, 0xFF),
    };
    for (int i = 0; i < 16; i++) graphics_set_palette(200 + i, colors[i]);
}

//функции и константы HDMI

#define BASE_HDMI_CTRL_INX (240)
#define GAMATE_HDMI_4X3_GRAY_INX (216)
//программа конвертации адреса

uint16_t pio_program_instructions_conv_HDMI[] = {
    //         //     .wrap_target
    0x80a0, //  0: pull   block
    0x40e8, //  1: in     osr, 8
    0x4034, //  2: in     x, 20
    0x8020, //  3: push   block
    //     .wrap
};


const struct pio_program pio_program_conv_addr_HDMI = {
    .instructions = pio_program_instructions_conv_HDMI,
    .length = 4,
    .origin = -1,
};

//программа видеовывода
static const uint16_t instructions_PIO_HDMI[] = {
    0x7006, //  0: out    pins, 6         side 2
    0x7006, //  1: out    pins, 6         side 2
    0x7006, //  2: out    pins, 6         side 2
    0x7006, //  3: out    pins, 6         side 2
    0x7006, //  4: out    pins, 6         side 2
    0x6806, //  5: out    pins, 6         side 1
    0x6806, //  6: out    pins, 6         side 1
    0x6806, //  7: out    pins, 6         side 1
    0x6806, //  8: out    pins, 6         side 1
    0x6806, //  9: out    pins, 6         side 1
};

static const struct pio_program program_PIO_HDMI = {
    .instructions = instructions_PIO_HDMI,
    .length = 10,
    .origin = -1,
};

static uint64_t get_ser_diff_data(const uint16_t dataR, const uint16_t dataG, const uint16_t dataB) {
    uint64_t out64 = 0;
    for (int i = 0; i < 10; i++) {
        out64 <<= 6;
        if (i == 5) out64 <<= 2;
#ifdef PICO_PC
        uint8_t bG = (dataR >> (9 - i)) & 1;
        uint8_t bR = (dataG >> (9 - i)) & 1;
#else
        uint8_t bR = (dataR >> (9 - i)) & 1;
        uint8_t bG = (dataG >> (9 - i)) & 1;
#endif
        uint8_t bB = (dataB >> (9 - i)) & 1;

        bR |= (bR ^ 1) << 1;
        bG |= (bG ^ 1) << 1;
        bB |= (bB ^ 1) << 1;

        if (HDMI_PIN_invert_diffpairs) {
            bR ^= 0b11;
            bG ^= 0b11;
            bB ^= 0b11;
        }
        uint8_t d6;
        if (HDMI_PIN_RGB_notBGR) {
            d6 = (bR << 4) | (bG << 2) | (bB << 0);
        } else {
            d6 = (bB << 4) | (bG << 2) | (bR << 0);
        }


        out64 |= d6;
    }
    return out64;
}

//конвертор TMDS
static uint tmds_encoder(const uint8_t d8) {
    int s1 = 0;
    for (int i = 0; i < 8; i++) s1 += (d8 & (1 << i)) ? 1 : 0;
    bool is_xnor = false;
    if ((s1 > 4) || ((s1 == 4) && ((d8 & 1) == 0))) is_xnor = true;
    uint16_t d_out = d8 & 1;
    uint16_t qi = d_out;
    for (int i = 1; i < 8; i++) {
        d_out |= ((qi << 1) ^ (d8 & (1 << i))) ^ (is_xnor << i);
        qi = d_out & (1 << i);
    }

    if (is_xnor) d_out |= 1 << 9;
    else d_out |= 1 << 8;

    return d_out;
}

static void pio_set_x(PIO pio, const int sm, uint32_t v) {
    uint instr_shift = pio_encode_in(pio_x, 4);
    uint instr_mov = pio_encode_mov(pio_x, pio_isr);
    for (int i = 0; i < 8; i++) {
        const uint32_t nibble = (v >> (i * 4)) & 0xf;
        pio_sm_exec(pio, sm, pio_encode_set(pio_x, nibble));
        pio_sm_exec(pio, sm, instr_shift);
    }
    pio_sm_exec(pio, sm, instr_mov);
}


static inline __attribute__((always_inline)) void hdmi_irq_fill(
        volatile uint8_t* dst, uint8_t value, int count) {
    while (count-- > 0) *dst++ = value;
}

static inline __attribute__((always_inline)) void hdmi_irq_copy(
        volatile uint8_t* dst, const uint8_t* src, int count) {
    while (count-- > 0) *dst++ = *src++;
}

static void __not_in_flash_func(dma_handler_HDMI)() {
    static uint32_t inx_buf_dma;
    static uint line = 0;
    irq_inx++;

    dma_hw->ints0 = 1u << dma_chan_ctrl;
    dma_channel_set_read_addr(dma_chan_ctrl, &DMA_BUF_ADDR[inx_buf_dma & 1], false);

    line = line >= 524 ? 0 : line + 1;

    static bool gray_primed = false;
    const bool gray_active =
        graphics_mode == GRAPHICSMODE_ASPECT && gamate_gray_lines != 0;
    if (!gray_active || line == 0) gray_primed = false;

    if ((line & 1) == 0) return;

    if (gray_active && gray_primed) {
        /* The current odd physical line is the normal member of the
         * already-proven 2-line pair. Read-copy it after DMA has started,
         * replace only the live LCD span, and schedule the copy as the
         * second physical line. No TMDS table or PIO code is touched. */
        const uint8_t* current = (const uint8_t *)dma_lines[inx_buf_dma & 1];
        hdmi_irq_copy(gamate_hdmi_gray_dma_line, current, 400);
        const int current_y = ((int)line - 2) / 2;
        if (current_y >= GAMATE_HDMI_Y &&
            current_y < GAMATE_HDMI_Y + GAMATE_HDMI_H) {
            hdmi_irq_fill(gamate_hdmi_gray_dma_line + 72 + GAMATE_HDMI_X,
                          gamate_hdmi_gray, GAMATE_HDMI_W);
        }
        dma_channel_set_read_addr(dma_chan_ctrl,
                                  &gamate_hdmi_gray_dma_addr, false);
    }

    inx_buf_dma++;


    uint8_t* activ_buf = (uint8_t *) dma_lines[inx_buf_dma & 1];

    if (graphics_buffer && line < 480) {
        //область изображения
        uint8_t* input_buffer = &graphics_buffer[(line / 2) * graphics_buffer_width];
        uint8_t* output_buffer = activ_buf + 72; //для выравнивания синхры;
        int y = line / 2;
        switch (graphics_mode) {
            case GRAPHICSMODE_DEFAULT:
            case VGA_320x240x256: {
                //заполняем пространство сверху и снизу графического буфера
                if (y <= graphics_buffer_shift_y || y >= (graphics_buffer_shift_y + graphics_buffer_height)) {
                    hdmi_irq_fill(output_buffer, 255, SCREEN_WIDTH);
                    break;
                }

                uint8_t* activ_buf_end = output_buffer + SCREEN_WIDTH;
                //рисуем пространство слева от буфера
                hdmi_irq_fill(output_buffer, 255, graphics_buffer_shift_x);
                output_buffer += graphics_buffer_shift_x;

                //рисуем сам видеобуфер+пространство справа
                input_buffer = &graphics_buffer[(y - graphics_buffer_shift_y) * graphics_buffer_width];

                const uint8_t* input_buffer_end = input_buffer + graphics_buffer_width;

                if (graphics_buffer_shift_x < 0) input_buffer -= graphics_buffer_shift_x;

                while (activ_buf_end > output_buffer) {
                    if (input_buffer < input_buffer_end) {
                        uint8_t i_color = *input_buffer++;
                        i_color = ((i_color & 0xf0) == 0xf0) ? 255 : i_color;
                        *output_buffer++ = i_color;
                    } else
                        *output_buffer++ = 255;
                }

                break;
            }
            case GRAPHICSMODE_3X3: {
                /* HDMI 4:3: each source pixel already occupies two logical
                 * samples; the HDMI transport doubles each sample again.
                 * Gray mode uses those two logical samples independently. */
                input_buffer = &graphics_buffer[
                    gamate_hdmi_4x3_scale_y[y] * graphics_buffer_width];
                if (gamate_gray_lines) {
                    for (int x = 0; x < 160; x++) {
                        output_buffer[x * 2] = input_buffer[x];
                        output_buffer[x * 2 + 1] = GAMATE_HDMI_4X3_GRAY_INX;
                    }
                } else {
                    for (int x = 0; x < SCREEN_WIDTH; x++)
                        output_buffer[x] = input_buffer[gamate_hdmi_4x3_scale_x[x]];
                }
                break;
            }
            case GRAPHICSMODE_ASPECT: {
                if (!gamate_hdmi_ready) {
                    hdmi_irq_fill(output_buffer, 255, SCREEN_WIDTH);
                    break;
                }

                if (y < GAMATE_HDMI_Y || y >= GAMATE_HDMI_Y + GAMATE_HDMI_H) {
                    const int row = (y < GAMATE_HDMI_Y)
                        ? y
                        : GAMATE_HDMI_Y + y - (GAMATE_HDMI_Y + GAMATE_HDMI_H);
                    hdmi_irq_copy(output_buffer, gamate_hdmi_outside_sram + row * SCREEN_WIDTH,
                          SCREEN_WIDTH);
                    break;
                }

                const int bezel_row = y - GAMATE_HDMI_Y;
                const int right_width = SCREEN_WIDTH - GAMATE_HDMI_X - GAMATE_HDMI_W;
                const int sides_stride = GAMATE_HDMI_X + right_width;
                const uint8_t* sides = gamate_hdmi_sides_sram + bezel_row * sides_stride;

                hdmi_irq_copy(output_buffer, sides, GAMATE_HDMI_X);
                input_buffer = &graphics_buffer[
                    gamate_hdmi_scale_y[bezel_row] * graphics_buffer_width];
                for (int x = 0; x < GAMATE_HDMI_W; x++)
                    output_buffer[GAMATE_HDMI_X + x] = input_buffer[gamate_hdmi_scale_x[x]];
                hdmi_irq_copy(output_buffer + GAMATE_HDMI_X + GAMATE_HDMI_W,
                      sides + GAMATE_HDMI_X, right_width);
                break;
            }
            case TEXTMODE_DEFAULT:
            case TEXTMODE_53x30: {
                *output_buffer++ = 255;

                for (int x = 0; x < TEXTMODE_COLS; x++) {
                    const uint16_t offset = (y / 8) * (TEXTMODE_COLS * 2) + x * 2;
                    const uint8_t c = text_buffer[offset];
                    const uint8_t colorIndex = text_buffer[offset + 1];
                    if (c == 0 && colorIndex >= 0xF0 && colorIndex <= 0xF3) {
                        const uint8_t preview = (uint8_t)(31 + ((colorIndex & 3) << 5));
                        for (int bit = 6; bit--;) *output_buffer++ = preview;
                    } else {
                        uint8_t glyph_row = font_6x8[c * 8 + y % 8];
                        for (int bit = 6; bit--;) {
                            *output_buffer++ = glyph_row & 1
                                                   ? textmode_palette[colorIndex & 0xf] //цвет шрифта
                                                   : textmode_palette[colorIndex >> 4]; //цвет фона
                            glyph_row >>= 1;
                        }
                    }
                }
                *output_buffer = 255;
                break;
            }
        }

        /* Demo title is a screen overlay, independent of gameplay scaling
         * and of the bezel. HDMI logical 320x240 is doubled by the
         * established transport to physical 640x480. */
        if ((gamate_demo_title_visible || gamate_demo_countdown_visible) &&
            graphics_mode != TEXTMODE_DEFAULT && graphics_mode != TEXTMODE_53x30 &&
            y >= 228 && y < 240) {
            uint8_t* title_dst = activ_buf + 72;
            hdmi_irq_fill(title_dst, 255, SCREEN_WIDTH);
            if (y >= 230 && y < 238) {
                const int title_w = gamate_demo_title_width;
                const int title_x = (SCREEN_WIDTH - title_w) / 2;
                if (gamate_demo_title_visible && title_w > 0) {
                    const uint8_t* bits = gamate_demo_title_bitmap[y - 230];
                    for (int x = 0; x < title_w; ++x)
                        if (bits[x]) title_dst[title_x + x] = gamate_hdmi_demo_fg;
                }
                if (gamate_demo_countdown_visible && gamate_demo_countdown_width) {
                    const int countdown_x = SCREEN_WIDTH - gamate_demo_countdown_width - 4;
                    const uint8_t* bits = gamate_demo_countdown_bitmap[y - 230];
                    for (int x = 0; x < gamate_demo_countdown_width; ++x)
                        if (bits[x]) title_dst[countdown_x + x] = gamate_hdmi_demo_fg;
                }
            }
        }

        // memset(activ_buf,2,320);//test

        //ССИ
        //для выравнивания синхры

        // --|_|---|_|---|_|----
        //---|___________|-----
        hdmi_irq_fill(activ_buf + 48, BASE_HDMI_CTRL_INX, 24);
        hdmi_irq_fill(activ_buf, BASE_HDMI_CTRL_INX + 1, 48);
        hdmi_irq_fill(activ_buf + 392, BASE_HDMI_CTRL_INX, 8);

        //без выравнивания
        // --|_|---|_|---|_|----
        //------|___________|----
        //   memset(activ_buf+320,BASE_HDMI_CTRL_INX,8);
        //   memset(activ_buf+328,BASE_HDMI_CTRL_INX+1,48);
        //   memset(activ_buf+376,BASE_HDMI_CTRL_INX,24);
    } else {
        if ((line >= 490) && (line < 492)) {
            //кадровый синхроимпульс
            //для выравнивания синхры
            // --|_|---|_|---|_|----
            //---|___________|-----
            hdmi_irq_fill(activ_buf + 48, BASE_HDMI_CTRL_INX + 2, 352);
            hdmi_irq_fill(activ_buf, BASE_HDMI_CTRL_INX + 3, 48);
            //без выравнивания
            // --|_|---|_|---|_|----
            //-------|___________|----

            // memset(activ_buf,BASE_HDMI_CTRL_INX+2,328);
            // memset(activ_buf+328,BASE_HDMI_CTRL_INX+3,48);
            // memset(activ_buf+376,BASE_HDMI_CTRL_INX+2,24);
        } else {
            //ССИ без изображения
            //для выравнивания синхры

            hdmi_irq_fill(activ_buf + 48, BASE_HDMI_CTRL_INX, 352);
            hdmi_irq_fill(activ_buf, BASE_HDMI_CTRL_INX + 1, 48);

            // memset(activ_buf,BASE_HDMI_CTRL_INX,328);
            // memset(activ_buf+328,BASE_HDMI_CTRL_INX+1,48);
            // memset(activ_buf+376,BASE_HDMI_CTRL_INX,24);
        };
    }


    if (gray_active) gray_primed = true;

    // y=(y==524)?0:(y+1);
    // inx_buf_dma++;
}


static inline void irq_remove_handler_DMA_core1() {
    irq_set_enabled(VIDEO_DMA_IRQ, false);
    irq_remove_handler(VIDEO_DMA_IRQ, irq_get_exclusive_handler(VIDEO_DMA_IRQ));
}

static inline void irq_set_exclusive_handler_DMA_core1() {
    irq_set_exclusive_handler(VIDEO_DMA_IRQ, dma_handler_HDMI);
    irq_set_priority(VIDEO_DMA_IRQ, 0);
    irq_set_enabled(VIDEO_DMA_IRQ, true);
}

//деинициализация - инициализация ресурсов
static inline bool hdmi_init() {
    pio_sm_config c_c;
    //выключение прерывания DMA
    if (VIDEO_DMA_IRQ == DMA_IRQ_0) {
        dma_channel_set_irq0_enabled(dma_chan_ctrl, false);
    } else {
        dma_channel_set_irq1_enabled(dma_chan_ctrl, false);
    }

    irq_remove_handler_DMA_core1();

    //остановка всех каналов DMA
    dma_hw->abort = (1 << dma_chan_ctrl) | (1 << dma_chan) | (1 << dma_chan_pal_conv) | (
                        1 << dma_chan_pal_conv_ctrl);
    while (dma_hw->abort) tight_loop_contents();

    //выключение SM основной и конвертора

#if ZERO2
    pio_set_gpio_base(PIO_VIDEO, 16);
    pio_set_gpio_base(PIO_VIDEO_ADDR, 16);
#endif

    //pio_sm_restart(PIO_VIDEO, SM_video);
    pio_sm_set_enabled(PIO_VIDEO, SM_video, false);

    //pio_sm_restart(PIO_VIDEO_ADDR, SM_conv);
    pio_sm_set_enabled(PIO_VIDEO_ADDR, SM_conv, false);


    //удаление программ из соответствующих PIO
    pio_remove_program(PIO_VIDEO_ADDR, &pio_program_conv_addr_HDMI, offs_prg1);
    pio_remove_program(PIO_VIDEO, &program_PIO_HDMI, offs_prg0);


    offs_prg1 = pio_add_program(PIO_VIDEO_ADDR, &pio_program_conv_addr_HDMI);
    offs_prg0 = pio_add_program(PIO_VIDEO, &program_PIO_HDMI);
    pio_set_x(PIO_VIDEO_ADDR, SM_conv, ((uint32_t) conv_color >> 12));

    //заполнение палитры
    for (int ci = 0; ci < 240; ci++) graphics_set_palette(ci, palette[ci]); //

    //255 - цвет фона
    graphics_set_palette(255, palette[255]);


    //240-243 служебные данные(синхра) напрямую вносим в массив -конвертер
    uint64_t* conv_color64 = (uint64_t *) conv_color;
    const uint16_t b0 = 0b1101010100;
    const uint16_t b1 = 0b0010101011;
    const uint16_t b2 = 0b0101010100;
    const uint16_t b3 = 0b1010101011;
    const int base_inx = BASE_HDMI_CTRL_INX;

    conv_color64[2 * base_inx + 0] = get_ser_diff_data(b0, b0, b3);
    conv_color64[2 * base_inx + 1] = get_ser_diff_data(b0, b0, b3);

    conv_color64[2 * (base_inx + 1) + 0] = get_ser_diff_data(b0, b0, b2);
    conv_color64[2 * (base_inx + 1) + 1] = get_ser_diff_data(b0, b0, b2);

    conv_color64[2 * (base_inx + 2) + 0] = get_ser_diff_data(b0, b0, b1);
    conv_color64[2 * (base_inx + 2) + 1] = get_ser_diff_data(b0, b0, b1);

    conv_color64[2 * (base_inx + 3) + 0] = get_ser_diff_data(b0, b0, b0);
    conv_color64[2 * (base_inx + 3) + 1] = get_ser_diff_data(b0, b0, b0);

    //настройка PIO SM для конвертации

    c_c = pio_get_default_sm_config();
    sm_config_set_wrap(&c_c, offs_prg1, offs_prg1 + (pio_program_conv_addr_HDMI.length - 1));
    sm_config_set_in_shift(&c_c, true, false, 32);

    pio_sm_init(PIO_VIDEO_ADDR, SM_conv, offs_prg1, &c_c);
    pio_sm_set_enabled(PIO_VIDEO_ADDR, SM_conv, true);

    //настройка PIO SM для вывода данных
    c_c = pio_get_default_sm_config();
    sm_config_set_wrap(&c_c, offs_prg0, offs_prg0 + (program_PIO_HDMI.length - 1));

    //настройка side set
    sm_config_set_sideset_pins(&c_c,beginHDMI_PIN_clk);
    sm_config_set_sideset(&c_c, 2,false,false);
    for (int i = 0; i < 2; i++) {
        pio_gpio_init(PIO_VIDEO, beginHDMI_PIN_clk + i);
        gpio_set_drive_strength(beginHDMI_PIN_clk + i, GPIO_DRIVE_STRENGTH_12MA);
        gpio_set_slew_rate(beginHDMI_PIN_clk + i, GPIO_SLEW_RATE_FAST);
    }

#if ZERO2
    // Настройка направлений пинов для state machines
    pio_sm_set_consecutive_pindirs(PIO_VIDEO, SM_video, HDMI_BASE_PIN, 8, true);
    pio_sm_set_consecutive_pindirs(PIO_VIDEO_ADDR, SM_conv, HDMI_BASE_PIN, 8, true);

    uint64_t mask64 = (uint64_t)(3u << beginHDMI_PIN_clk);
    pio_sm_set_pins_with_mask64(PIO_VIDEO, SM_video, mask64, mask64);
    pio_sm_set_pindirs_with_mask64(PIO_VIDEO, SM_video, mask64, mask64);
    // пины
#else
    pio_sm_set_pins_with_mask(PIO_VIDEO, SM_video, 3u << beginHDMI_PIN_clk, 3u << beginHDMI_PIN_clk);
    pio_sm_set_pindirs_with_mask(PIO_VIDEO, SM_video, 3u << beginHDMI_PIN_clk, 3u << beginHDMI_PIN_clk);
    //пины
#endif

    for (int i = 0; i < 6; i++) {
        gpio_set_slew_rate(beginHDMI_PIN_data + i, GPIO_SLEW_RATE_FAST);
        pio_gpio_init(PIO_VIDEO, beginHDMI_PIN_data + i);
        gpio_set_drive_strength(beginHDMI_PIN_data + i, GPIO_DRIVE_STRENGTH_12MA);
        gpio_set_slew_rate(beginHDMI_PIN_data + i, GPIO_SLEW_RATE_FAST);
    }
    pio_sm_set_consecutive_pindirs(PIO_VIDEO, SM_video, beginHDMI_PIN_data, 6, true);
    //конфигурация пинов на выход
    sm_config_set_out_pins(&c_c, beginHDMI_PIN_data, 6);

    //
    sm_config_set_out_shift(&c_c, true, true, 30);
    sm_config_set_fifo_join(&c_c, PIO_FIFO_JOIN_TX);

    sm_config_set_clkdiv(&c_c, clock_get_hz(clk_sys) / 252000000.0f);
    pio_sm_init(PIO_VIDEO, SM_video, offs_prg0, &c_c);
    pio_sm_set_enabled(PIO_VIDEO, SM_video, true);

    //настройки DMA
    dma_lines[0] = &conv_color[1024];
    dma_lines[1] = &conv_color[1124];

    //основной рабочий канал
    dma_channel_config cfg_dma = dma_channel_get_default_config(dma_chan);
    channel_config_set_transfer_data_size(&cfg_dma, DMA_SIZE_8);
    channel_config_set_chain_to(&cfg_dma, dma_chan_ctrl); // chain to other channel

    channel_config_set_read_increment(&cfg_dma, true);
    channel_config_set_write_increment(&cfg_dma, false);


    uint dreq = DREQ_PIO1_TX0 + SM_conv;
    if (PIO_VIDEO_ADDR == pio0) dreq = DREQ_PIO0_TX0 + SM_conv;

    channel_config_set_dreq(&cfg_dma, dreq);

    dma_channel_configure(
        dma_chan,
        &cfg_dma,
        &PIO_VIDEO_ADDR->txf[SM_conv], // Write address
        &dma_lines[0][0], // read address
        400, //
        false // Don't start yet
    );

    //контрольный канал для основного
    cfg_dma = dma_channel_get_default_config(dma_chan_ctrl);
    channel_config_set_transfer_data_size(&cfg_dma, DMA_SIZE_32);
    channel_config_set_chain_to(&cfg_dma, dma_chan); // chain to other channel

    channel_config_set_read_increment(&cfg_dma, false);
    channel_config_set_write_increment(&cfg_dma, false);

    DMA_BUF_ADDR[0] = &dma_lines[0][0];
    DMA_BUF_ADDR[1] = &dma_lines[1][0];

    dma_channel_configure(
        dma_chan_ctrl,
        &cfg_dma,
        &dma_hw->ch[dma_chan].read_addr, // Write address
        &DMA_BUF_ADDR[0], // read address
        1, //
        false // Don't start yet
    );

    //канал - конвертер палитры

    cfg_dma = dma_channel_get_default_config(dma_chan_pal_conv);
    channel_config_set_transfer_data_size(&cfg_dma, DMA_SIZE_32);
    channel_config_set_chain_to(&cfg_dma, dma_chan_pal_conv_ctrl); // chain to other channel

    channel_config_set_read_increment(&cfg_dma, true);
    channel_config_set_write_increment(&cfg_dma, false);

    dreq = DREQ_PIO1_TX0 + SM_video;
    if (PIO_VIDEO == pio0) dreq = DREQ_PIO0_TX0 + SM_video;

    channel_config_set_dreq(&cfg_dma, dreq);

    dma_channel_configure(
        dma_chan_pal_conv,
        &cfg_dma,
        &PIO_VIDEO->txf[SM_video], // Write address
        &conv_color[0], // read address
        4, //
        false // Don't start yet
    );

    //канал управления конвертером палитры

    cfg_dma = dma_channel_get_default_config(dma_chan_pal_conv_ctrl);
    channel_config_set_transfer_data_size(&cfg_dma, DMA_SIZE_32);
    channel_config_set_chain_to(&cfg_dma, dma_chan_pal_conv); // chain to other channel

    channel_config_set_read_increment(&cfg_dma, false);
    channel_config_set_write_increment(&cfg_dma, false);

    dreq = DREQ_PIO1_RX0 + SM_conv;
    if (PIO_VIDEO_ADDR == pio0) dreq = DREQ_PIO0_RX0 + SM_conv;

    channel_config_set_dreq(&cfg_dma, dreq);

    dma_channel_configure(
        dma_chan_pal_conv_ctrl,
        &cfg_dma,
        &dma_hw->ch[dma_chan_pal_conv].read_addr, // Write address
        &PIO_VIDEO_ADDR->rxf[SM_conv], // read address
        1, //
        true // start yet
    );

    //стартуем прерывание и канал
    if (VIDEO_DMA_IRQ == DMA_IRQ_0) {
        dma_channel_acknowledge_irq0(dma_chan_ctrl);
        dma_channel_set_irq0_enabled(dma_chan_ctrl, true);
    } else {
        dma_channel_acknowledge_irq1(dma_chan_ctrl);
        dma_channel_set_irq1_enabled(dma_chan_ctrl, true);
    }

    irq_set_exclusive_handler_DMA_core1();

    dma_start_channel_mask((1u << dma_chan_ctrl));

    return true;
};

void __not_in_flash_func(adjust_clk)(void) {
    if (SM_video >= 0)
        pio_sm_set_clkdiv(PIO_VIDEO, SM_video, clock_get_hz(clk_sys) / 252000000.0f);
}

//выбор видеорежима
void graphics_set_mode(enum graphics_mode_t mode) {
    graphics_mode = mode;
    if (mode == GRAPHICSMODE_ASPECT) gamate_hdmi_load_photo_palette();
    else if (mode == GRAPHICSMODE_3X3) {
        const uint8_t gray = (uint8_t)((gamate_gray_level & 3u) * 0x55u);
        graphics_set_palette(GAMATE_HDMI_4X3_GRAY_INX, RGB888(gray, gray, gray));
    }
    else if (mode == TEXTMODE_DEFAULT || mode == TEXTMODE_53x30) gamate_hdmi_load_text_palette();
    clrScr(0);
};

void graphics_set_palette(uint8_t i, uint32_t color888) {
    palette[i] = color888 & 0x00ffffff;

    /* Demo title must stay readable in both HDMI game modes.  The photo
     * palette occupies 128..239 and 244..254, so never use one of those
     * entries for title text.  Instead follow the brightest currently
     * programmed Gamate colour from the stable 0..127 game palette. */
    if (i < 128) {
        const uint32_t r = (color888 >> 16) & 0xff;
        const uint32_t g = (color888 >> 8) & 0xff;
        const uint32_t bl = color888 & 0xff;
        const uint32_t luma = r * 299u + g * 587u + bl * 114u;
        if (i == 0 || luma > gamate_hdmi_demo_fg_luma) {
            gamate_hdmi_demo_fg_luma = luma;
            gamate_hdmi_demo_fg = i;
        }
    }

    if (i >= BASE_HDMI_CTRL_INX && i < BASE_HDMI_CTRL_INX + 4)
        return; // 240..243 are HDMI control symbols, not palette colors

    uint64_t* conv_color64 = (uint64_t *) conv_color;
    const uint8_t R = (color888 >> 16) & 0xff;
    const uint8_t G = (color888 >> 8) & 0xff;
    const uint8_t B = (color888 >> 0) & 0xff;
    conv_color64[i * 2] = get_ser_diff_data(tmds_encoder(R), tmds_encoder(G), tmds_encoder(B));
    conv_color64[i * 2 + 1] = conv_color64[i * 2] ^ 0x0003ffffffffffffl;
};

void graphics_set_buffer(uint8_t* buffer, uint16_t width, uint16_t height) {
    graphics_buffer = buffer;
    graphics_buffer_width = width;
    graphics_buffer_height = height;
};


//выделение и настройка общих ресурсов - 4 DMA канала, PIO программ и 2 SM
void graphics_init() {
    //настройка PIO
    SM_video = pio_claim_unused_sm(PIO_VIDEO, true);
    SM_conv = pio_claim_unused_sm(PIO_VIDEO_ADDR, true);
    //выделение и преднастройка DMA каналов
    dma_chan_ctrl = dma_claim_unused_channel(true);
    dma_chan = dma_claim_unused_channel(true);
    dma_chan_pal_conv_ctrl = dma_claim_unused_channel(true);
    dma_chan_pal_conv = dma_claim_unused_channel(true);


    // FIXME сделать конфигурацию пользователем
    graphics_set_palette(200, RGB888(0x00, 0x00, 0x00)); //black
    graphics_set_palette(201, RGB888(0x00, 0x00, 0xC4)); //blue
    graphics_set_palette(202, RGB888(0x00, 0xC4, 0x00)); //green
    graphics_set_palette(203, RGB888(0x00, 0xC4, 0xC4)); //cyan
    graphics_set_palette(204, RGB888(0xC4, 0x00, 0x00)); //red
    graphics_set_palette(205, RGB888(0xC4, 0x00, 0xC4)); //magenta
    graphics_set_palette(206, RGB888(0xC4, 0x7E, 0x00)); //brown
    graphics_set_palette(207, RGB888(0xC4, 0xC4, 0xC4)); //light gray
    graphics_set_palette(208, RGB888(0x4E, 0x4E, 0x4E)); //dark gray
    graphics_set_palette(209, RGB888(0x4E, 0x4E, 0xDC)); //light blue
    graphics_set_palette(210, RGB888(0x4E, 0xDC, 0x4E)); //light green
    graphics_set_palette(211, RGB888(0x4E, 0xF3, 0xF3)); //light cyan
    graphics_set_palette(212, RGB888(0xDC, 0x4E, 0x4E)); //light red
    graphics_set_palette(213, RGB888(0xF3, 0x4E, 0xF3)); //light magenta
    graphics_set_palette(214, RGB888(0xF3, 0xF3, 0x4E)); //yellow
    graphics_set_palette(215, RGB888(0xFF, 0xFF, 0xFF)); //white

    gamate_hdmi_prepare_sram();
    gamate_hdmi_prepare_4x3_scaling();
    hdmi_init();
}

void graphics_set_bgcolor(uint32_t color888) //определяем зарезервированный цвет в палитре
{
    graphics_set_palette(255, color888);
};

void graphics_set_offset(int x, int y) {
    graphics_buffer_shift_x = x;
    graphics_buffer_shift_y = y;
};

void graphics_set_textbuffer(uint8_t* buffer) {
    text_buffer = buffer;
};


void clrScr(const uint8_t color) {
    if (text_buffer)
        memset(text_buffer, color, TEXTMODE_COLS * TEXTMODE_ROWS * 2);
}
