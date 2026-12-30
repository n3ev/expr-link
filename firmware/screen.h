/*
 * screen.h - optional 128x64 SSD1306 screen on each Pico.
 *
 *   board A shows the expression as it is typed, then what happened to it
 *   board B shows the answer it worked out
 *
 * Drawing only touches memory. The bytes go out from platform_kick() a few at a
 * time, so a slow, missing or unplugged screen never holds up the link.
 *
 * The Mega build has no screen: there these all compile to nothing.
 */
#ifndef SCREEN_H
#define SCREEN_H

#include <stddef.h>
#include <stdint.h>

#include "link.h"
#include "sensor.h"

#define SCREEN_W 128
#define SCREEN_H_PX 64
#define SCREEN_PAGES (SCREEN_H_PX / 8)

#ifdef __AVR__

static inline void screen_boot(const char *name, const char *note) { (void)name; (void)note; }
static inline void screen_typing(const char *s, uint8_t n) { (void)s; (void)n; }
static inline void screen_sent(const char *s, uint8_t n) { (void)s; (void)n; }
static inline void screen_reply(const link_event_t *ev) { (void)ev; }
static inline void screen_answer(const responder_event_t *ev) { (void)ev; }
static inline void screen_current(const sensor_t *s) { (void)s; }
static inline const char *screen_status(void) { return NULL; }

#else

void screen_boot(const char *name, const char *note);
/* board A */
void screen_typing(const char *s, uint8_t n);
void screen_sent(const char *s, uint8_t n);
void screen_reply(const link_event_t *ev);
/* board B */
void screen_answer(const responder_event_t *ev);
void screen_current(const sensor_t *s); /* bottom right, if there is room */

/* "connected" or "not found". NULL on boards that can't have one. */
const char *screen_status(void);

/* The picture: one byte is 8 pixels down, lowest bit on top (SSD1306 layout). */
extern uint8_t g_screen[SCREEN_PAGES][SCREEN_W];

#endif
#endif
