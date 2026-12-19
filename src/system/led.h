#ifndef SLIMENRF_SYSTEM_LED
#define SLIMENRF_SYSTEM_LED

#include <stdbool.h>
#include <stdint.h>

/* LED priorities (0 is highest). */
#define SYS_LED_PRIORITY_HIGHEST 0
#define SYS_LED_PRIORITY_BOOT 0
#define SYS_LED_PRIORITY_CONNECTION 1
#define SYS_LED_PRIORITY_STATUS 2
#define SYS_LED_PRIORITY_SYSTEM 3
#define SYS_LED_PATTERN_DEPTH 4

// RGB
// Red, Green, Blue

// Tri-color
// Red/Amber, Green, YellowGreen/White

// RG
// Red, Green

// Dual color
// Red/Amber, YellowGreen/White

// TODO: these patterns are kinda funky
enum sys_led_pattern {
	SYS_LED_PATTERN_OFF_FORCE, // ignores lower priority patterns

	SYS_LED_PATTERN_OFF, // yield to lower priority patterns
	SYS_LED_PATTERN_ON,																// Default | indicates busy
	SYS_LED_PATTERN_SHORT, // 100ms on 900ms off									// Pairing | indicates waiting (pairing)
	SYS_LED_PATTERN_LONG, // 500ms on 500ms off										// Default | indicates waiting

	SYS_LED_PATTERN_ONESHOT_POWERON, // 200ms on 200ms off, 3 times					// Default
	SYS_LED_PATTERN_ONESHOT_POWEROFF, // 250ms off, 1000ms fade to off				// Default
	SYS_LED_PATTERN_ONESHOT_PROGRESS, // 200ms on 200ms off, 2 times				// Success
	SYS_LED_PATTERN_ONESHOT_COMPLETE, // 200ms on 200ms off, 4 times				// Success

	SYS_LED_PATTERN_ACTIVE_PERSIST, // 300ms on 9700ms off							// Default | indicates normal operation

	SYS_LED_PATTERN_ERROR_B, // 500ms on 500ms off, 3 times, every 5000ms			// Error
#if CONFIG_NINI_LED_DAILY
	/* nini receiver three-channel patterns (led_nini.c only) */
	SYS_LED_PATTERN_CONNECT_HEARTBEAT, // blue steady, brightness scales with online tracker count
	SYS_LED_PATTERN_ONESHOT_FULL_COLOR, // full-colour 1.2s triangle (pair hit / all trackers confirmed offline)
	SYS_LED_PATTERN_ONESHOT_FAIL, // red 200ms on/200ms off x2 (shutdown-all timed out)
	SYS_LED_PATTERN_PRESS_FLASH, // SW0 held: blue/red dark, green 150ms flash every second
#endif
};

enum sys_led_color {
	SYS_LED_COLOR_DEFAULT,
	SYS_LED_COLOR_SUCCESS,
	SYS_LED_COLOR_ERROR,
	SYS_LED_COLOR_PAIRING,
};

void set_led(enum sys_led_pattern led_pattern, int priority);

#if CONFIG_NINI_LED_DAILY
/* nini receiver three-channel extensions (led_nini.c). */
void led_set_tracker_count(uint8_t count); /* online tracker count 1..10 */
void set_led_brightness(uint8_t percent);  /* 0-100, persisted in NVS */
uint8_t get_led_brightness(void);
bool set_led_binding(const uint8_t phys_colors[3]); /* 0=R 1=G 2=B permutation */
void get_led_binding(uint8_t phys_colors[3]);
void reset_led_binding(void);
#endif

#endif