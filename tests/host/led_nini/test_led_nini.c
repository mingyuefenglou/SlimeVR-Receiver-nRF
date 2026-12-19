/* nini receiver three-channel LED renderer fixtures (CONFIG_NINI_LED_DAILY).
 * run.py extracts the production renderer + esb_led_sync into production.inc;
 * this file supplies only the kernel/PWM/NVS glue and the assertions. */
#include <assert.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "system/status.h"
#include "system/led.h"

/* ---- minimal kernel stubs ---- */
struct k_spinlock { int unused; };
typedef int k_spinlock_key_t;
static inline k_spinlock_key_t k_spin_lock(struct k_spinlock *s) { (void)s; return 0; }
static inline void k_spin_unlock(struct k_spinlock *s, k_spinlock_key_t k) { (void)s; (void)k; }
struct k_sem { unsigned count; };
#define K_SEM_DEFINE(n, initial, max) struct k_sem n = {(unsigned)(initial)}
static inline void k_sem_give(struct k_sem *s) { s->count = 1; }

static int led_dummy_tid;
static int host_other_tid;
typedef void *k_tid_t;
static k_tid_t led_thread_id = &led_dummy_tid;
static k_tid_t host_current_thread = &led_dummy_tid;
static k_tid_t k_current_get(void) { return host_current_thread; }
static inline void k_wakeup(k_tid_t id) { (void)id; }
static inline bool k_is_in_isr(void) { return false; }
static int64_t host_now_ms;
static void k_msleep(int ms) { host_now_ms += ms; }
static int64_t k_uptime_get(void) { return host_now_ms; }
static uint32_t k_uptime_get_32(void) { return (uint32_t)host_now_ms; }

#define LOG_DBG(...) ((void)0)

/* ---- PWM capture ---- */
struct pwm_dt_spec { const void *dev; uint32_t period; };
static const struct pwm_dt_spec pwm_led = {.dev = NULL, .period = 1000000};
static const struct pwm_dt_spec pwm_led1 = {.dev = NULL, .period = 1000000};
static const struct pwm_dt_spec pwm_led2 = {.dev = NULL, .period = 1000000};
static uint32_t host_pulse[3];
static int pwm_set_pulse_dt(const struct pwm_dt_spec *spec, uint32_t pulse)
{
	if (spec == &pwm_led) {
		host_pulse[0] = pulse;
	} else if (spec == &pwm_led1) {
		host_pulse[1] = pulse;
	} else if (spec == &pwm_led2) {
		host_pulse[2] = pulse;
	}
	return 0;
}

/* ---- NVS capture ---- */
#define LED_BIND_NVS 264
#define LED_BRIGHT_NVS 263
static uint8_t host_nvs_bright, host_nvs_bind[3];
static unsigned host_nvs_bright_writes, host_nvs_bind_writes;
static int sys_write_checked(uint16_t id, const void *data, size_t len)
{
	if (id == LED_BRIGHT_NVS && len == 1) {
		host_nvs_bright = *(const uint8_t *)data;
		++host_nvs_bright_writes;
	} else if (id == LED_BIND_NVS && len == 3) {
		memcpy(host_nvs_bind, data, 3);
		++host_nvs_bind_writes;
	}
	return 0;
}
static int sys_read_checked(uint16_t id, void *data, size_t len)
{
	(void)id; (void)data; (void)len;
	return -ENOENT;
}

/* ---- esb_led_sync dependencies ---- */
static bool esb_pairing;
static uint8_t tdma_dynamic_active_count;
static bool host_conn_error;
bool get_status(enum sys_status status)
{
	return status == SYS_STATUS_CONNECTION_ERROR && host_conn_error;
}
#define MAX_TRACKERS 16
#define TDMA_SHADOW_FRESH_MS 6000U
typedef long atomic_t;
static long atomic_get(const atomic_t *target) { return *target; }
static atomic_t tdma_shadow_last_seen_ms[MAX_TRACKERS];
static uint8_t stored_trackers;
/* esb.c file-scope shutdown-confirm state (the harness extracts functions only) */
static bool nini_shutdown_wait_active;
static int64_t nini_shutdown_wait_started;

/* Fresh PING/data evidence for slot i as of `age_ms` ago (0 = never seen). */
static void seen_ago(unsigned slot, uint32_t age_ms)
{
	tdma_shadow_last_seen_ms[slot] = age_ms ? (atomic_t)(host_now_ms - age_ms) : 0;
}

#include "production.inc"

static void host_reset(void)
{
	host_now_ms = 0;
	for (int i = 0; i < SYS_LED_PATTERN_DEPTH; i++) {
		led_patterns[i] = SYS_LED_PATTERN_OFF;
	}
	for (int i = 0; i < LED_CH_COUNT; i++) {
		chans[i].pattern = SYS_LED_PATTERN_OFF;
		chans[i].state = 0;
		chans[i].last_value = 0;
	}
	led_tracker_count = 1;
	led_brightness_pptt = 8000;
	led_phys_color[0] = LED_CH_R;
	led_phys_color[1] = LED_CH_G;
	led_phys_color[2] = LED_CH_B;
	led_generation = 1;
	led_off_generation = 0;
	memset(host_pulse, 0, sizeof(host_pulse));
	host_current_thread = &led_dummy_tid;
	host_conn_error = false;
	esb_pairing = false;
	tdma_dynamic_active_count = 0;
	host_nvs_bright = 0;
	host_nvs_bright_writes = 0;
	memset(host_nvs_bind, 0, sizeof(host_nvs_bind));
	host_nvs_bind_writes = 0;
	host_conn_error = false;
	esb_pairing = false;
	tdma_dynamic_active_count = 0;
	stored_trackers = 0;
	memset(tdma_shadow_last_seen_ms, 0, sizeof(tdma_shadow_last_seen_ms));
	nini_shutdown_wait_started = 0;
	nini_shutdown_wait_active = false;
}

static uint32_t value_at(enum led_ch ch, enum sys_led_pattern p, uint32_t now)
{
	uint32_t st = 0, step = 0;
	host_now_ms = now;
	return led_compute(ch, p, &st, &step);
}

static void test_state_table(void)
{
	host_reset();
	/* offline (no fresh evidence): blue off */
	esb_led_sync();
	assert(led_patterns[SYS_LED_PRIORITY_CONNECTION] == SYS_LED_PATTERN_OFF);

	/* online = fresh evidence (< TDMA_SHADOW_FRESH_MS); count feeds brightness */
	stored_trackers = 1;
	seen_ago(0, 1000);
	esb_led_sync();
	assert(led_patterns[SYS_LED_PRIORITY_CONNECTION] == SYS_LED_PATTERN_CONNECT_HEARTBEAT);
	assert(led_tracker_count == 1);
	stored_trackers = 3;
	seen_ago(1, 5000);
	seen_ago(2, 7000); /* stale: outside the 6s evidence window */
	esb_led_sync();
	assert(led_tracker_count == 2);

	/* pairing wins over online; fault wins over everything */
	esb_pairing = true;
	esb_led_sync();
	assert(led_patterns[SYS_LED_PRIORITY_CONNECTION] == SYS_LED_PATTERN_SHORT);
	host_conn_error = true;
	esb_led_sync();
	assert(led_patterns[SYS_LED_PRIORITY_CONNECTION] == SYS_LED_PATTERN_OFF);
	host_conn_error = false;
	esb_pairing = false;

	/* evidence ages out -> blue off without waiting for the TDMA layout */
	host_now_ms += 6500;
	esb_led_sync();
	assert(led_patterns[SYS_LED_PRIORITY_CONNECTION] == SYS_LED_PATTERN_OFF);
}

static void test_shutdown_confirm(void)
{
	/* armed while a tracker is still talking: nothing flashed yet */
	host_reset();
	stored_trackers = 1;
	seen_ago(0, 500);
	esb_led_shutdown_confirm();
	assert(nini_shutdown_wait_active);
	esb_led_sync();
	assert(led_patterns[SYS_LED_PRIORITY_HIGHEST] == SYS_LED_PATTERN_OFF);
	assert(led_patterns[SYS_LED_PRIORITY_CONNECTION] == SYS_LED_PATTERN_CONNECT_HEARTBEAT);
	assert(nini_shutdown_wait_active);

	/* every tracker silent >= 3s: full-colour flash, wait cleared; blue stays on
	 * until the evidence is older than TDMA_SHADOW_FRESH_MS (6s), then goes off */
	host_now_ms += 3000;
	esb_led_sync();
	assert(led_patterns[SYS_LED_PRIORITY_HIGHEST] == SYS_LED_PATTERN_ONESHOT_FULL_COLOR);
	assert(!nini_shutdown_wait_active);
	assert(led_patterns[SYS_LED_PRIORITY_CONNECTION] == SYS_LED_PATTERN_CONNECT_HEARTBEAT);
	host_now_ms += 3100;
	esb_led_sync();
	assert(led_patterns[SYS_LED_PRIORITY_CONNECTION] == SYS_LED_PATTERN_OFF);
	/* idempotent once resolved */
	esb_led_sync();
	assert(led_patterns[SYS_LED_PRIORITY_HIGHEST] == SYS_LED_PATTERN_ONESHOT_FULL_COLOR);

	/* timeout: a tracker keeps talking for 20s -> red double blink, wait cleared */
	host_reset();
	stored_trackers = 1;
	esb_led_shutdown_confirm();
	for (int i = 0; i < 39; i++) { /* 19.5s < 20s */
		host_now_ms += 500;
		seen_ago(0, 100); /* still talking */
		esb_led_sync();
		assert(led_patterns[SYS_LED_PRIORITY_HIGHEST] == SYS_LED_PATTERN_OFF);
		assert(nini_shutdown_wait_active);
	}
	host_now_ms += 500;
	seen_ago(0, 100);
	esb_led_sync(); /* 20s timeout */
	assert(led_patterns[SYS_LED_PRIORITY_HIGHEST] == SYS_LED_PATTERN_ONESHOT_FAIL);
	assert(!nini_shutdown_wait_active);

	/* no trackers at all: confirmed on the next sync */
	host_reset();
	esb_led_shutdown_confirm();
	esb_led_sync();
	assert(led_patterns[SYS_LED_PRIORITY_HIGHEST] == SYS_LED_PATTERN_ONESHOT_FULL_COLOR);
}

static void test_shapes(void)
{
	/* green keep-alive swell: 1.2s ramp up + 1.2s ramp down @0s of the 20s grid */
	assert(value_at(LED_CH_G, SYS_LED_PATTERN_ACTIVE_PERSIST, 0) == 0);
	assert(value_at(LED_CH_G, SYS_LED_PATTERN_ACTIVE_PERSIST, 600) == 5000);
	assert(value_at(LED_CH_G, SYS_LED_PATTERN_ACTIVE_PERSIST, 1199) == 10000 * 1199 / 1200);
	assert(value_at(LED_CH_G, SYS_LED_PATTERN_ACTIVE_PERSIST, 1200) == 10000);
	assert(value_at(LED_CH_G, SYS_LED_PATTERN_ACTIVE_PERSIST, 1800) == 5000);
	assert(value_at(LED_CH_G, SYS_LED_PATTERN_ACTIVE_PERSIST, 2399) == 10000 * 1 / 1200);
	assert(value_at(LED_CH_G, SYS_LED_PATTERN_ACTIVE_PERSIST, 2400) == 0);
	assert(value_at(LED_CH_G, SYS_LED_PATTERN_ACTIVE_PERSIST, 12000) == 0);
	assert(value_at(LED_CH_G, SYS_LED_PATTERN_ACTIVE_PERSIST, 19999) == 0);
	assert(value_at(LED_CH_G, SYS_LED_PATTERN_ACTIVE_PERSIST, 20000) == 0);
	assert(value_at(LED_CH_G, SYS_LED_PATTERN_ACTIVE_PERSIST, 20000 + 1200) == 10000);

	/* pairing: 20Hz square 25/25 */
	assert(value_at(LED_CH_B, SYS_LED_PATTERN_SHORT, 0) == 10000);
	assert(value_at(LED_CH_B, SYS_LED_PATTERN_SHORT, 24) == 10000);
	assert(value_at(LED_CH_B, SYS_LED_PATTERN_SHORT, 25) == 0);
	assert(value_at(LED_CH_B, SYS_LED_PATTERN_SHORT, 50) == 10000);

	/* online: steady 5000 + 500*(n-1), n clamped 1..10 */
	host_reset();
	led_tracker_count = 1;
	assert(value_at(LED_CH_B, SYS_LED_PATTERN_CONNECT_HEARTBEAT, 0) == 5000);
	led_tracker_count = 2;
	assert(value_at(LED_CH_B, SYS_LED_PATTERN_CONNECT_HEARTBEAT, 0) == 5500);
	led_tracker_count = 10;
	assert(value_at(LED_CH_B, SYS_LED_PATTERN_CONNECT_HEARTBEAT, 0) == 9500);
	led_tracker_count = 15;
	assert(value_at(LED_CH_B, SYS_LED_PATTERN_CONNECT_HEARTBEAT, 0) == 9500);
	led_tracker_count = 0;
	assert(value_at(LED_CH_B, SYS_LED_PATTERN_CONNECT_HEARTBEAT, 0) == 5000);

	/* offline = blue off (no idle pattern): nothing to sample here */

	/* fault: red steady; green/blue stay dark */
	assert(value_at(LED_CH_R, SYS_LED_PATTERN_ERROR_B, 0) == 10000);
	assert(value_at(LED_CH_R, SYS_LED_PATTERN_ERROR_B, 600) == 10000);
	assert(value_at(LED_CH_R, SYS_LED_PATTERN_ERROR_B, 4999) == 10000);
	assert(value_at(LED_CH_G, SYS_LED_PATTERN_ERROR_B, 600) == 0);
	assert(value_at(LED_CH_B, SYS_LED_PATTERN_ERROR_B, 600) == 0);

	/* press flash (2026-12-19): SW0 held -> green 150ms on per second, blue/red dark, owns all */
	assert(value_at(LED_CH_G, SYS_LED_PATTERN_PRESS_FLASH, 0) == 10000);
	assert(value_at(LED_CH_G, SYS_LED_PATTERN_PRESS_FLASH, 149) == 10000);
	assert(value_at(LED_CH_G, SYS_LED_PATTERN_PRESS_FLASH, 150) == 0);
	assert(value_at(LED_CH_G, SYS_LED_PATTERN_PRESS_FLASH, 999) == 0);
	assert(value_at(LED_CH_G, SYS_LED_PATTERN_PRESS_FLASH, 1000) == 10000);
	assert(value_at(LED_CH_B, SYS_LED_PATTERN_PRESS_FLASH, 0) == 0);
	assert(value_at(LED_CH_R, SYS_LED_PATTERN_PRESS_FLASH, 0) == 0);
	assert(pattern_mask(SYS_LED_PATTERN_PRESS_FLASH) == CH_ALL);
	{
		uint32_t st = 0, step = 0;
		host_now_ms = 100;
		assert(led_compute(LED_CH_G, SYS_LED_PATTERN_PRESS_FLASH, &st, &step) == 10000 && step == 25);
		host_now_ms = 500;
		assert(led_compute(LED_CH_G, SYS_LED_PATTERN_PRESS_FLASH, &st, &step) == 0 && step == 100);
	}
	enum sys_led_pattern press_slots[SYS_LED_PATTERN_DEPTH] = {
		SYS_LED_PATTERN_PRESS_FLASH, SYS_LED_PATTERN_OFF, SYS_LED_PATTERN_OFF, SYS_LED_PATTERN_OFF
	};
	assert(resolve_channel(press_slots, LED_CH_B) == SYS_LED_PATTERN_PRESS_FLASH);
	assert(resolve_channel(press_slots, LED_CH_G) == SYS_LED_PATTERN_PRESS_FLASH);

	/* press feedback / hold */
	assert(value_at(LED_CH_B, SYS_LED_PATTERN_ON, 0) == 8000);
	assert(value_at(LED_CH_B, SYS_LED_PATTERN_LONG, 0) == 10000);
	assert(value_at(LED_CH_B, SYS_LED_PATTERN_LONG, 500) == 0);
}

static void test_oneshots(void)
{
	/* full-colour hit: 60 steps x 20ms, peak at step 30, done at 61 */
	host_reset();
	led_patterns[SYS_LED_PRIORITY_HIGHEST] = SYS_LED_PATTERN_ONESHOT_FULL_COLOR;
	uint32_t st = 0, step = 0, v = 0;
	for (uint32_t i = 0; i <= 61; i++) {
		v = led_compute(LED_CH_R, SYS_LED_PATTERN_ONESHOT_FULL_COLOR, &st, &step);
		if (i == 0) assert(v == 0);
		if (i == 30) assert(v == 10000);
		if (i == 60) assert(v == 0);
		if (i < 61) assert(step == 20);
	}
	assert(v == 0);
	assert(led_patterns[SYS_LED_PRIORITY_HIGHEST] == SYS_LED_PATTERN_OFF); /* self-cleared */
	/* full colour owns all three channels */
	led_patterns[0] = SYS_LED_PATTERN_ONESHOT_FULL_COLOR;
	enum sys_led_pattern slots[SYS_LED_PATTERN_DEPTH];
	memcpy(slots, led_patterns, sizeof(slots));
	assert(resolve_channel(slots, LED_CH_R) == SYS_LED_PATTERN_ONESHOT_FULL_COLOR);
	assert(resolve_channel(slots, LED_CH_G) == SYS_LED_PATTERN_ONESHOT_FULL_COLOR);
	assert(resolve_channel(slots, LED_CH_B) == SYS_LED_PATTERN_ONESHOT_FULL_COLOR);

	/* progress (green, peak 7000) */
	host_reset();
	led_patterns[0] = SYS_LED_PATTERN_ONESHOT_PROGRESS;
	st = 0;
	for (uint32_t i = 0; i <= 61; i++) {
		v = led_compute(LED_CH_G, SYS_LED_PATTERN_ONESHOT_PROGRESS, &st, &step);
		if (i == 30) assert(v == 7000);
		if (i == 60) assert(v == 0);
	}
	assert(led_patterns[0] == SYS_LED_PATTERN_OFF);

	/* complete (green, peak 10000) */
	host_reset();
	led_patterns[0] = SYS_LED_PATTERN_ONESHOT_COMPLETE;
	st = 0;
	for (uint32_t i = 0; i <= 61; i++) {
		v = led_compute(LED_CH_G, SYS_LED_PATTERN_ONESHOT_COMPLETE, &st, &step);
		if (i == 30) assert(v == 10000);
	}
	assert(led_patterns[0] == SYS_LED_PATTERN_OFF);

	/* poweron: solid 1.2s (elapsed-time, independent of step size) */
	host_reset();
	led_patterns[0] = SYS_LED_PATTERN_ONESHOT_POWERON;
	st = 0;
	host_now_ms = 1000;
	assert(led_compute(LED_CH_G, SYS_LED_PATTERN_ONESHOT_POWERON, &st, &step) == 10000);
	host_now_ms = 2199;
	assert(led_compute(LED_CH_G, SYS_LED_PATTERN_ONESHOT_POWERON, &st, &step) == 10000);
	host_now_ms = 2200;
	assert(led_compute(LED_CH_G, SYS_LED_PATTERN_ONESHOT_POWERON, &st, &step) == 0);
	assert(led_patterns[0] == SYS_LED_PATTERN_OFF);

	/* poweroff: 100ms black + 200x5ms fade, then self-clears (no OFF_FORCE latch) */
	host_reset();
	led_patterns[0] = SYS_LED_PATTERN_ONESHOT_POWEROFF;
	st = 0;
	assert(led_compute(LED_CH_R, SYS_LED_PATTERN_ONESHOT_POWEROFF, &st, &step) == 0);
	assert(step == 100);
	st = 1;
	assert(led_compute(LED_CH_R, SYS_LED_PATTERN_ONESHOT_POWEROFF, &st, &step) == 10000);
	assert(step == 5);
	st = 100;
	assert(led_compute(LED_CH_R, SYS_LED_PATTERN_ONESHOT_POWEROFF, &st, &step) == 5050);
	st = 200;
	assert(led_compute(LED_CH_R, SYS_LED_PATTERN_ONESHOT_POWEROFF, &st, &step) == 50);
	st = 201;
	assert(led_compute(LED_CH_R, SYS_LED_PATTERN_ONESHOT_POWEROFF, &st, &step) == 0);
	assert(led_patterns[0] == SYS_LED_PATTERN_OFF); /* cleared, NOT OFF_FORCE */

	/* fail: red 200 on / 200 off x 2 (steps of 200ms), self-clears, red channel only */
	host_reset();
	led_patterns[0] = SYS_LED_PATTERN_ONESHOT_FAIL;
	st = 0;
	assert(led_compute(LED_CH_R, SYS_LED_PATTERN_ONESHOT_FAIL, &st, &step) == 10000);
	assert(step == 200);
	assert(led_compute(LED_CH_R, SYS_LED_PATTERN_ONESHOT_FAIL, &st, &step) == 0);
	assert(led_compute(LED_CH_R, SYS_LED_PATTERN_ONESHOT_FAIL, &st, &step) == 10000);
	assert(led_compute(LED_CH_R, SYS_LED_PATTERN_ONESHOT_FAIL, &st, &step) == 0);
	assert(led_patterns[0] == SYS_LED_PATTERN_ONESHOT_FAIL);
	assert(led_compute(LED_CH_R, SYS_LED_PATTERN_ONESHOT_FAIL, &st, &step) == 0);
	assert(led_patterns[0] == SYS_LED_PATTERN_OFF);
	enum sys_led_pattern fail_slots[SYS_LED_PATTERN_DEPTH] = {
		SYS_LED_PATTERN_ONESHOT_FAIL, SYS_LED_PATTERN_OFF, SYS_LED_PATTERN_OFF, SYS_LED_PATTERN_OFF
	};
	assert(resolve_channel(fail_slots, LED_CH_R) == SYS_LED_PATTERN_ONESHOT_FAIL);
	assert(resolve_channel(fail_slots, LED_CH_G) == SYS_LED_PATTERN_OFF);
	assert(resolve_channel(fail_slots, LED_CH_B) == SYS_LED_PATTERN_OFF);
}

static void test_brightness_and_binding(void)
{
	host_reset();
	chans[LED_CH_R].last_value = 10000;
	led_brightness_pptt = 8000;
	led_channels_apply();
	assert(host_pulse[0] == 1000000U / 10000U * 8000U);

	/* clamp: value > 10000 never exceeds full scale */
	led_brightness_pptt = 10000;
	chans[LED_CH_R].last_value = 12000;
	led_channels_apply();
	assert(host_pulse[0] == 1000000U / 10000U * 10000U);
	led_brightness_pptt = 8000;

	/* binding swap routes semantic R to physical position 1 (pwm_led1) */
	chans[LED_CH_R].last_value = 10000;
	uint8_t swapped[3] = {1, 0, 2};
	assert(set_led_binding(swapped));
	assert(host_nvs_bind[0] == 1 && host_nvs_bind[1] == 0 && host_nvs_bind[2] == 2);
	assert(host_nvs_bind_writes == 1);
	memset(host_pulse, 0, sizeof(host_pulse));
	led_channels_apply();
	assert(host_pulse[1] == 1000000U / 10000U * 8000U);
	assert(host_pulse[0] == 0);
	uint8_t back[3];
	get_led_binding(back);
	assert(back[0] == 1 && back[1] == 0 && back[2] == 2);
	assert(!set_led_binding((const uint8_t[3]){0, 0, 1}));
	assert(host_nvs_bind_writes == 1); /* rejected: no write */
	reset_led_binding();
	get_led_binding(back);
	assert(back[0] == 0 && back[1] == 1 && back[2] == 2);
	assert(host_nvs_bind_writes == 2);

	/* brightness API clamps to 100 and persists */
	set_led_brightness(50);
	assert(led_brightness_pptt == 5000 && get_led_brightness() == 50);
	assert(host_nvs_bright == 50 && host_nvs_bright_writes == 1);
	set_led_brightness(200);
	assert(led_brightness_pptt == 10000 && get_led_brightness() == 100);
	assert(host_nvs_bright == 100);
	set_led_brightness(0);
	assert(led_brightness_pptt == 0 && get_led_brightness() == 0);

	/* tracker count clamp API */
	led_set_tracker_count(0);
	assert(led_tracker_count == 1);
	led_set_tracker_count(3);
	assert(led_tracker_count == 3);
	led_set_tracker_count(15);
	assert(led_tracker_count == 10);
}

static void test_slots(void)
{
	host_reset();
	set_led(SYS_LED_PATTERN_ACTIVE_PERSIST, SYS_LED_PRIORITY_SYSTEM);
	set_led(SYS_LED_PATTERN_SHORT, SYS_LED_PRIORITY_CONNECTION);
	enum sys_led_pattern slots[SYS_LED_PATTERN_DEPTH];
	memcpy(slots, led_patterns, sizeof(slots));
	assert(resolve_channel(slots, LED_CH_G) == SYS_LED_PATTERN_ACTIVE_PERSIST);
	assert(resolve_channel(slots, LED_CH_B) == SYS_LED_PATTERN_SHORT);
	assert(resolve_channel(slots, LED_CH_R) == SYS_LED_PATTERN_OFF);

	/* OFF yields to lower priorities */
	set_led(SYS_LED_PATTERN_OFF, SYS_LED_PRIORITY_HIGHEST);
	memcpy(slots, led_patterns, sizeof(slots));
	assert(resolve_channel(slots, LED_CH_B) == SYS_LED_PATTERN_SHORT);

	/* higher priority blue overrides only blue (green keep-alive stays) */
	set_led(SYS_LED_PATTERN_ON, SYS_LED_PRIORITY_HIGHEST);
	memcpy(slots, led_patterns, sizeof(slots));
	assert(resolve_channel(slots, LED_CH_B) == SYS_LED_PATTERN_ON);
	assert(resolve_channel(slots, LED_CH_G) == SYS_LED_PATTERN_ACTIVE_PERSIST);
	assert(resolve_channel(slots, LED_CH_R) == SYS_LED_PATTERN_OFF);

	/* fault (all-channel mask) overrides SYSTEM once HIGHEST/CONNECTION are clear */
	set_led(SYS_LED_PATTERN_OFF, SYS_LED_PRIORITY_HIGHEST);
	set_led(SYS_LED_PATTERN_OFF, SYS_LED_PRIORITY_CONNECTION);
	set_led(SYS_LED_PATTERN_ERROR_B, SYS_LED_PRIORITY_STATUS);
	memcpy(slots, led_patterns, sizeof(slots));
	assert(resolve_channel(slots, LED_CH_R) == SYS_LED_PATTERN_ERROR_B);
	assert(resolve_channel(slots, LED_CH_G) == SYS_LED_PATTERN_ERROR_B);
	assert(resolve_channel(slots, LED_CH_B) == SYS_LED_PATTERN_ERROR_B);
	/* but HIGHEST feedback still wins over the STATUS slot */
	set_led(SYS_LED_PATTERN_ON, SYS_LED_PRIORITY_HIGHEST);
	memcpy(slots, led_patterns, sizeof(slots));
	assert(resolve_channel(slots, LED_CH_B) == SYS_LED_PATTERN_ON);
	assert(resolve_channel(slots, LED_CH_G) == SYS_LED_PATTERN_ERROR_B);

	/* OFF_FORCE from the LED thread clears every slot and writes slot 0 */
	host_current_thread = &led_dummy_tid;
	set_led(SYS_LED_PATTERN_OFF_FORCE, SYS_LED_PRIORITY_SYSTEM);
	assert(led_patterns[0] == SYS_LED_PATTERN_OFF_FORCE);
	assert(led_patterns[SYS_LED_PRIORITY_CONNECTION] == SYS_LED_PATTERN_OFF);
	assert(led_patterns[SYS_LED_PRIORITY_STATUS] == SYS_LED_PATTERN_OFF);
	assert(led_patterns[SYS_LED_PRIORITY_SYSTEM] == SYS_LED_PATTERN_OFF);

	/* OFF_FORCE from another thread writes its slot only; resolution still
	 * selects it for all channels (slot 0 wins, full mask) */
	host_reset();
	set_led(SYS_LED_PATTERN_ACTIVE_PERSIST, SYS_LED_PRIORITY_SYSTEM);
	host_current_thread = &host_other_tid;
	set_led(SYS_LED_PATTERN_OFF_FORCE, SYS_LED_PRIORITY_HIGHEST);
	assert(led_patterns[0] == SYS_LED_PATTERN_OFF_FORCE);
	memcpy(slots, led_patterns, sizeof(slots));
	assert(resolve_channel(slots, LED_CH_R) == SYS_LED_PATTERN_OFF_FORCE);
	assert(resolve_channel(slots, LED_CH_G) == SYS_LED_PATTERN_OFF_FORCE);
	assert(resolve_channel(slots, LED_CH_B) == SYS_LED_PATTERN_OFF_FORCE);
	host_current_thread = &led_dummy_tid;
}

/* 2026-12-19 (v26): blue hands over around the green swell on the 20s grid —
 * gate(phase): [0,2.9s)=0, [2.9,4.1) ramp up, [4.1,18.3)=1, [18.3,19.5) ramp down,
 * [19.5,20)=0 (0.5s dark gaps on both sides of the swell). Applied only for
 * blue-only x green-only cues; full-colour untouched. */
static void test_gate_blue_for_green(void)
{
	/* gate curve itself */
	assert(nini_blue_gate(0) == 0 && nini_blue_gate(1200) == 0 && nini_blue_gate(2899) == 0);
	assert(nini_blue_gate(2900) == 0 && nini_blue_gate(3500) == 5000 && nini_blue_gate(4100) == 10000);
	assert(nini_blue_gate(10000) == 10000 && nini_blue_gate(18299) == 10000);
	assert(nini_blue_gate(18300) == 10000 && nini_blue_gate(18900) == 5000 && nini_blue_gate(19500) == 0);
	assert(nini_blue_gate(19999) == 0);

	/* mid-sequence: green swell peak, online steady blue gated fully off */
	host_reset();
	host_now_ms = 1200;
	chans[LED_CH_G].pattern = SYS_LED_PATTERN_ACTIVE_PERSIST;
	chans[LED_CH_G].last_value = 10000;
	chans[LED_CH_B].pattern = SYS_LED_PATTERN_CONNECT_HEARTBEAT;
	chans[LED_CH_B].last_value = 5000;
	led_gate_blue_for_green();
	assert(chans[LED_CH_B].last_value == 0 && chans[LED_CH_G].last_value == 10000);
	memset(host_pulse, 0, sizeof(host_pulse));
	led_channels_apply();
	assert(host_pulse[1] == 1000000U / 10000U * 8000U); /* green phys (identity bind) */
	assert(host_pulse[2] == 0);                          /* blue phys dark */

	/* 0.5s gaps on both sides of the swell: blue still dark */
	host_now_ms = 2600; /* between green end (2.4s) and blue fade-in (2.9s) */
	chans[LED_CH_B].last_value = 5000;
	led_gate_blue_for_green();
	assert(chans[LED_CH_B].last_value == 0);
	host_now_ms = 19700; /* after blue fade-out (19.5s), before 20s wrap */
	led_gate_blue_for_green();
	assert(chans[LED_CH_B].last_value == 0);

	/* fade-in half-way (3.5s) and fade-out half-way (18.9s): 5000 -> 2500 */
	host_now_ms = 3500;
	chans[LED_CH_B].last_value = 5000;
	led_gate_blue_for_green();
	assert(chans[LED_CH_B].last_value == 2500);
	memset(host_pulse, 0, sizeof(host_pulse));
	led_channels_apply();
	assert(host_pulse[2] == 1000000U / 10000U * 2000U); /* 2500 x 80% */
	host_now_ms = 18900;
	chans[LED_CH_B].last_value = 5000;
	led_gate_blue_for_green();
	assert(chans[LED_CH_B].last_value == 2500);

	/* steady window (10s): blue untouched */
	host_now_ms = 10000;
	chans[LED_CH_B].last_value = 5000;
	led_gate_blue_for_green();
	assert(chans[LED_CH_B].last_value == 5000);

	/* pairing (SHORT) wins (2026-12-19): blue 20Hz is never gated, the green
	 * keep-alive swell yields instead; green one-shot triangles are untouched */
	host_now_ms = 1200; /* inside the green swell / blue-off window */
	chans[LED_CH_B].pattern = SYS_LED_PATTERN_SHORT;
	chans[LED_CH_B].last_value = 10000;
	chans[LED_CH_G].pattern = SYS_LED_PATTERN_ACTIVE_PERSIST;
	chans[LED_CH_G].last_value = 10000;
	led_gate_blue_for_green();
	assert(chans[LED_CH_B].last_value == 10000); /* blue keeps blinking */
	assert(chans[LED_CH_G].last_value == 0);     /* green swell suppressed */
	chans[LED_CH_G].pattern = SYS_LED_PATTERN_ONESHOT_PROGRESS;
	chans[LED_CH_G].last_value = 7000;
	led_gate_blue_for_green();
	assert(chans[LED_CH_B].last_value == 10000 && chans[LED_CH_G].last_value == 7000);

	/* press feedback (blue-only, non-pairing) is still gated */
	host_reset();
	host_now_ms = 1200;
	chans[LED_CH_G].pattern = SYS_LED_PATTERN_ACTIVE_PERSIST;
	chans[LED_CH_B].pattern = SYS_LED_PATTERN_ON;
	chans[LED_CH_B].last_value = 8000;
	led_gate_blue_for_green();
	assert(chans[LED_CH_B].last_value == 0);

	/* full-colour cue (all channels) is an intentional mix: untouched */
	chans[LED_CH_G].pattern = SYS_LED_PATTERN_ONESHOT_FULL_COLOR;
	chans[LED_CH_G].last_value = 10000;
	chans[LED_CH_B].pattern = SYS_LED_PATTERN_ONESHOT_FULL_COLOR;
	chans[LED_CH_B].last_value = 10000;
	led_gate_blue_for_green();
	assert(chans[LED_CH_B].last_value == 10000 && chans[LED_CH_G].last_value == 10000);

	/* green channel idle (OFF, mask CH_ALL) leaves blue alone */
	chans[LED_CH_G].pattern = SYS_LED_PATTERN_OFF;
	chans[LED_CH_B].pattern = SYS_LED_PATTERN_CONNECT_HEARTBEAT;
	chans[LED_CH_B].last_value = 5000;
	led_gate_blue_for_green();
	assert(chans[LED_CH_B].last_value == 5000);
}

static void test_settings_validate(void)
{
	uint16_t bright;
	uint8_t bind[3];
	led_nini_settings_validate(0xFF, (const uint8_t[3]){0xFF, 0xFF, 0xFF}, &bright, bind);
	assert(bright == 8000 && bind[0] == 0 && bind[1] == 1 && bind[2] == 2);
	led_nini_settings_validate(0, (const uint8_t[3]){2, 1, 0}, &bright, bind);
	assert(bright == 0 && bind[0] == 2 && bind[1] == 1 && bind[2] == 0);
	led_nini_settings_validate(100, (const uint8_t[3]){1, 2, 0}, &bright, bind);
	assert(bright == 10000 && bind[0] == 1 && bind[1] == 2 && bind[2] == 0);
	led_nini_settings_validate(101, (const uint8_t[3]){0, 1, 2}, &bright, bind);
	assert(bright == 8000);
	led_nini_settings_validate(50, (const uint8_t[3]){0, 0, 1}, &bright, bind);
	assert(bright == 5000 && bind[0] == 0 && bind[1] == 1 && bind[2] == 2);
	led_nini_settings_validate(50, (const uint8_t[3]){3, 1, 0}, &bright, bind);
	assert(bind[0] == 0 && bind[1] == 1 && bind[2] == 2);
}

int main(void)
{
	test_state_table();
	test_shutdown_confirm();
	test_shapes();
	test_oneshots();
	test_brightness_and_binding();
	test_slots();
	test_gate_blue_for_green();
	test_settings_validate();
	puts("nini receiver LED renderer: state/shutdown-confirm/shapes/oneshots/brightness/binding/slots/blue-green-handover/validate passed");
	return 0;
}
