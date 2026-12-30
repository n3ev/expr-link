/* oled.h - sends g_screen to an SSD1306 over I2C without ever waiting for it. */
#ifndef OLED_H
#define OLED_H

void oled_poll(void); /* call every main loop */

#endif
