/* ILI9341 320x240 SPI LCD driver.
 *
 * Based on the ILI9341 STM32 driver by Matej Artnak (MIT License, see
 * ili9341.c), trimmed to what the pedal UI needs and with bugs fixed.
 * Uses blocking SPI on hspi5 from the main loop only -- never call it from
 * an interrupt. */
#ifndef ILI9341_H
#define ILI9341_H

#include <stdint.h>

#define LCD_WIDTH   320
#define LCD_HEIGHT  240

/* Character cell of the built-in 6x8 font, before scaling */
#define LCD_CHAR_W  6
#define LCD_CHAR_H  8

/* RGB888 -> RGB565 */
#define RGB565(r, g, b) ((uint16_t)((((r) & 0xF8U) << 8) | (((g) & 0xFCU) << 3) | ((b) >> 3)))

/* Resets and configures the display in landscape (320x240). Takes ~250 ms. */
void ILI9341_Init(void);

void ILI9341_Fill_Screen(uint16_t colour);
void ILI9341_Draw_Rectangle(uint16_t x, uint16_t y, uint16_t w, uint16_t h, uint16_t colour);
void ILI9341_Draw_Horizontal_Line(uint16_t x, uint16_t y, uint16_t w, uint16_t colour);
void ILI9341_Draw_Vertical_Line(uint16_t x, uint16_t y, uint16_t h, uint16_t colour);

/* Draws text with an opaque background, `size` times the 6x8 font.
 * Returns the x position just after the last character. */
uint16_t ILI9341_Draw_Text(const char *text, uint16_t x, uint16_t y,
                           uint16_t colour, uint16_t size, uint16_t background);

#endif /* ILI9341_H */
