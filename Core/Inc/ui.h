#ifndef UI_H
#define UI_H

/* Pedal display: 4 columns (one per slot), each with the effect name, an
 * ON/OFF tag and 3 parameter blocks, under a header strip with the input
 * and output clip indicators. Runs entirely in the main loop. */

/* Starts the LCD and draws the whole screen. Call after params_init(). */
void ui_init(void);

/* Call continuously from the main loop: reads the encoders and buttons,
 * applies changes, and redraws whatever changed (at most ~30 times/s). */
void ui_task(void);

#endif /* UI_H */
