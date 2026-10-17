//	MIT License
//
//	Copyright (c) 2017 Matej Artnak
//
//	Permission is hereby granted, free of charge, to any person obtaining a copy
//	of this software and associated documentation files (the "Software"), to deal
//	in the Software without restriction, including without limitation the rights
//	to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
//	copies of the Software, and to permit persons to whom the Software is
//	furnished to do so, subject to the following conditions:
//
//	The above copyright notice and this permission notice shall be included in all
//	copies or substantial portions of the Software.
//
//	THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
//	IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
//	FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
//	AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
//	LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
//	OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
//	SOFTWARE.
//
// Modified for MAD_Project: trimmed to the functions the UI uses, merged
// with the text drawing from ILI9341_GFX.c, and fixed:
//  - colour burst corrupted colours (and overran its stack buffer) for odd
//    pixel counts
//  - init re-ran MX_GPIO_Init()/MX_SPI5_Init(), re-configuring every pin
//  - 1 ms SPI timeouts failed whenever the audio interrupt delayed a transfer
//    across a tick boundary
//  - fill screen addressed one row and column past the edge
//  - ~1.5 s of start-up delays cut to the datasheet values (~250 ms)
//  - text drawn one pixel at a time (an address window per pixel); now each
//    character is sent as one burst

#include "ili9341.h"
#include "5x5_font.h"
#include "spi.h"
#include "main.h"

#define LCD_SPI         (&hspi5)
#define LCD_SPI_TIMEOUT 100U        /* ms; generous so interrupts can't trip it */
#define BURST_BYTES     512U        /* must be even: 2 bytes per pixel */

#define CS_LOW()   HAL_GPIO_WritePin(CS_GPIO_Port, CS_Pin, GPIO_PIN_RESET)
#define CS_HIGH()  HAL_GPIO_WritePin(CS_GPIO_Port, CS_Pin, GPIO_PIN_SET)
#define DC_CMD()   HAL_GPIO_WritePin(DC_GPIO_Port, DC_Pin, GPIO_PIN_RESET)
#define DC_DATA()  HAL_GPIO_WritePin(DC_GPIO_Port, DC_Pin, GPIO_PIN_SET)

static uint8_t burst_buffer[BURST_BYTES];

static void spi_send(const uint8_t *data, uint16_t len)
{
    HAL_SPI_Transmit(LCD_SPI, (uint8_t *)data, len, LCD_SPI_TIMEOUT);
}

static void write_command(uint8_t cmd)
{
    DC_CMD();
    CS_LOW();
    spi_send(&cmd, 1);
    CS_HIGH();
}

static void write_data(const uint8_t *data, uint16_t len)
{
    DC_DATA();
    CS_LOW();
    spi_send(data, len);
    CS_HIGH();
}

/* Sets the drawing window; the pixels that follow fill it row by row */
static void set_window(uint16_t x1, uint16_t y1, uint16_t x2, uint16_t y2)
{
    uint8_t col[4] = { x1 >> 8, x1 & 0xFF, x2 >> 8, x2 & 0xFF };
    uint8_t row[4] = { y1 >> 8, y1 & 0xFF, y2 >> 8, y2 & 0xFF };
    write_command(0x2A);
    write_data(col, 4);
    write_command(0x2B);
    write_data(row, 4);
    write_command(0x2C);
}

/* Sends `pixels` pixels of one colour into the current window */
static void send_colour(uint16_t colour, uint32_t pixels)
{
    uint32_t chunk = BURST_BYTES / 2;
    uint32_t fill = (pixels < chunk) ? pixels : chunk;
    for (uint32_t i = 0; i < fill; i++) {
        burst_buffer[2 * i] = colour >> 8;
        burst_buffer[2 * i + 1] = colour & 0xFF;
    }

    DC_DATA();
    CS_LOW();
    while (pixels > 0) {
        uint32_t n = (pixels < chunk) ? pixels : chunk;
        spi_send(burst_buffer, (uint16_t)(n * 2));
        pixels -= n;
    }
    CS_HIGH();
}

/* Init sequence from the original driver (values unchanged) */
static const uint8_t init_sequence[] = {
    /* command, number of data bytes, data... */
    0xCB, 5, 0x39, 0x2C, 0x00, 0x34, 0x02,      /* power control A */
    0xCF, 3, 0x00, 0xC1, 0x30,                  /* power control B */
    0xE8, 3, 0x85, 0x00, 0x78,                  /* driver timing control A */
    0xEA, 2, 0x00, 0x00,                        /* driver timing control B */
    0xED, 4, 0x64, 0x03, 0x12, 0x81,            /* power on sequence control */
    0xF7, 1, 0x20,                              /* pump ratio control */
    0xC0, 1, 0x23,                              /* power control, VRH[5:0] */
    0xC1, 1, 0x10,                              /* power control, SAP[2:0] BT[3:0] */
    0xC5, 2, 0x3E, 0x28,                        /* VCM control */
    0xC7, 1, 0x86,                              /* VCM control 2 */
    0x36, 1, 0x28,                              /* memory access: landscape (MV | BGR) */
    0x3A, 1, 0x55,                              /* pixel format: 16-bit */
    0xB1, 2, 0x00, 0x18,                        /* frame rate control */
    0xB6, 3, 0x08, 0x82, 0x27,                  /* display function control */
    0xF2, 1, 0x00,                              /* 3-gamma function disable */
    0x26, 1, 0x01,                              /* gamma curve selected */
    0xE0, 15, 0x0F, 0x31, 0x2B, 0x0C, 0x0E, 0x08, 0x4E, 0xF1,
              0x37, 0x07, 0x10, 0x03, 0x0E, 0x09, 0x00,   /* positive gamma */
    0xE1, 15, 0x00, 0x0E, 0x14, 0x03, 0x11, 0x07, 0x31, 0xC1,
              0x48, 0x08, 0x0F, 0x0C, 0x31, 0x36, 0x0F,   /* negative gamma */
};

void ILI9341_Init(void)
{
    /* Hardware reset: >= 10 us low, then 5 ms before any command */
    CS_HIGH();
    HAL_GPIO_WritePin(RST_GPIO_Port, RST_Pin, GPIO_PIN_RESET);
    HAL_Delay(1);
    HAL_GPIO_WritePin(RST_GPIO_Port, RST_Pin, GPIO_PIN_SET);
    HAL_Delay(5);

    /* Software reset: 120 ms before Sleep Out is allowed */
    write_command(0x01);
    HAL_Delay(120);

    for (uint32_t i = 0; i < sizeof(init_sequence); ) {
        uint8_t cmd = init_sequence[i++];
        uint8_t len = init_sequence[i++];
        write_command(cmd);
        write_data(&init_sequence[i], len);
        i += len;
    }

    /* Sleep out: 120 ms for the supply and clocks to settle, then display on */
    write_command(0x11);
    HAL_Delay(120);
    write_command(0x29);
}

void ILI9341_Draw_Rectangle(uint16_t x, uint16_t y, uint16_t w, uint16_t h, uint16_t colour)
{
    if (x >= LCD_WIDTH || y >= LCD_HEIGHT || w == 0 || h == 0) return;
    if (x + w > LCD_WIDTH)  w = LCD_WIDTH - x;
    if (y + h > LCD_HEIGHT) h = LCD_HEIGHT - y;
    set_window(x, y, x + w - 1, y + h - 1);
    send_colour(colour, (uint32_t)w * h);
}

void ILI9341_Fill_Screen(uint16_t colour)
{
    ILI9341_Draw_Rectangle(0, 0, LCD_WIDTH, LCD_HEIGHT, colour);
}

void ILI9341_Draw_Horizontal_Line(uint16_t x, uint16_t y, uint16_t w, uint16_t colour)
{
    ILI9341_Draw_Rectangle(x, y, w, 1, colour);
}

void ILI9341_Draw_Vertical_Line(uint16_t x, uint16_t y, uint16_t h, uint16_t colour)
{
    ILI9341_Draw_Rectangle(x, y, 1, h, colour);
}

/* One character as a single window: every pixel of the scaled cell
 * (foreground or background) is streamed row by row, so the whole character
 * costs one address setup instead of one per pixel. */
static void draw_char(char c, uint16_t x, uint16_t y, uint16_t colour,
                      uint16_t size, uint16_t background)
{
    uint8_t index = (c >= ' ' && c <= '~') ? (uint8_t)(c - ' ') : 0;   /* unknown -> space */
    const unsigned char *glyph = font[index];
    uint16_t w = LCD_CHAR_W * size;
    uint16_t h = LCD_CHAR_H * size;

    if (x + w > LCD_WIDTH || y + h > LCD_HEIGHT) return;
    set_window(x, y, x + w - 1, y + h - 1);

    /* Build one scaled row at a time and send it `size` times */
    uint8_t fg_hi = colour >> 8, fg_lo = colour & 0xFF;
    uint8_t bg_hi = background >> 8, bg_lo = background & 0xFF;

    DC_DATA();
    CS_LOW();
    for (uint16_t row = 0; row < LCD_CHAR_H; row++) {
        uint16_t n = 0;
        for (uint16_t col = 0; col < LCD_CHAR_W; col++) {
            int on = (glyph[col] >> row) & 1;
            for (uint16_t s = 0; s < size; s++) {
                burst_buffer[n++] = on ? fg_hi : bg_hi;
                burst_buffer[n++] = on ? fg_lo : bg_lo;
            }
        }
        for (uint16_t s = 0; s < size; s++) {
            spi_send(burst_buffer, n);
        }
    }
    CS_HIGH();
}

uint16_t ILI9341_Draw_Text(const char *text, uint16_t x, uint16_t y,
                           uint16_t colour, uint16_t size, uint16_t background)
{
    while (*text) {
        draw_char(*text++, x, y, colour, size, background);
        x += LCD_CHAR_W * size;
    }
    return x;
}
