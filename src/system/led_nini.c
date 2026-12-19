/*
 * nini receiver three-channel LED renderer (CONFIG_NINI_LED_DAILY).
 *
 * Replaces the legacy single-winner engine (src/system/led.c is excluded from
 * the build when this option is set). Red/green/blue each get their own
 * arbitration + phase machine, so the green keep-alive and the blue comm
 * domain render concurrently:
 *   green  ACTIVE_PERSIST   1.2s ramp up + 1.2s down @0s of 20s always-on base
 *                          (same shape/phase as the tracker's green swell)
 *   blue   (all blue cues) hands over around the green swell: fade out
 *                          18.3-19.5s, dark 0.5s, [green 0-2.4s], dark 0.5s,
 *                          fade back 2.9-4.1s (led_gate_blue_for_green)
 *   blue   SHORT            20Hz square 25/25                pairing mode
 *   blue   CONNECT_HEARTBEAT steady 5000+500*(n-1)           >=1 tracker online (fresh evidence)
 *   blue   OFF                dark                            not pairing, none online
 *   all    ONESHOT_FULL_COLOR 1.2s triangle                  new tracker paired (hit) /
 *                                                          all trackers confirmed offline
 *   red    ONESHOT_FAIL     200/200 x 2                      shutdown-all timed out
 *   green  PRESS_FLASH      150ms flash every second        SW0 held (blue/red dark)
 *   red    ERROR_B          steady 10000                    connection error
 *   green  ONESHOT_PROGRESS 1.2s triangle, peak 7000
 *   green  ONESHOT_COMPLETE 1.2s triangle, peak 10000
 *   green  ONESHOT_POWERON  solid 1.2s
 *   all    ONESHOT_POWEROFF 100ms black + 200x5ms fade      self-clears (no latch)
 *   blue   ON 8000 press feedback; LONG 500/500 hold blink
 * Output = value * led_brightness_pptt / 10000 (default 80%), routed through
 * the physical-position -> semantic-colour binding, both NVS persisted.
 * Shapes follow the old NiNi_Slime_5883 receiver table; 2026-12-19 user ruling:
 * offline = blue off (no idle cue), red steady fault, green keep-alive swell is
 * the network-phase master the trackers' green swell synchronises to.
 */

#include "globals.h"

#include <errno.h>
#include <string.h>
#include <zephyr/device.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/drivers/pwm.h>
#include <zephyr/kernel.h>
#include <zephyr/pm/device.h>

#include "led.h"
#include "system.h"

LOG_MODULE_REGISTER(led, LOG_LEVEL_INF);

static void led_thread(void);
/* 768: renderer + pwm driver + PM + boot NVS read on an MPU-guarded stack. */
K_THREAD_DEFINE(led_thread_id, 768, led_thread, NULL, NULL, NULL, LED_THREAD_PRIORITY, 0, 0);

#define ZEPHYR_USER_NODE DT_PATH(zephyr_user)

#if DT_NODE_HAS_PROP(ZEPHYR_USER_NODE, led_gpios)
#define LED_EXISTS true
static const struct gpio_dt_spec led = GPIO_DT_SPEC_GET(ZEPHYR_USER_NODE, led_gpios);
#endif
#if DT_NODE_EXISTS(DT_ALIAS(led0))
#ifndef LED_EXISTS
#define LED_EXISTS true
static const struct gpio_dt_spec led = GPIO_DT_SPEC_GET(DT_ALIAS(led0), gpios);
#else
#define LED0_EXISTS true
static const struct gpio_dt_spec led0 = GPIO_DT_SPEC_GET(DT_ALIAS(led0), gpios);
#endif
#endif
#if DT_NODE_EXISTS(DT_ALIAS(led1))
#define LED1_EXISTS true
static const struct gpio_dt_spec led1 = GPIO_DT_SPEC_GET(DT_ALIAS(led1), gpios);
#endif
#if DT_NODE_EXISTS(DT_ALIAS(led2))
#define LED2_EXISTS true
static const struct gpio_dt_spec led2 = GPIO_DT_SPEC_GET(DT_ALIAS(led2), gpios);
#endif
#if DT_NODE_EXISTS(DT_ALIAS(pwm_led0))
#define PWM_LED_EXISTS true
static const struct pwm_dt_spec pwm_led = PWM_DT_SPEC_GET(DT_ALIAS(pwm_led0));
#endif
#if DT_NODE_EXISTS(DT_ALIAS(pwm_led1))
#define PWM_LED1_EXISTS true
static const struct pwm_dt_spec pwm_led1 = PWM_DT_SPEC_GET(DT_ALIAS(pwm_led1));
#endif
#if DT_NODE_EXISTS(DT_ALIAS(pwm_led2))
#define PWM_LED2_EXISTS true
static const struct pwm_dt_spec pwm_led2 = PWM_DT_SPEC_GET(DT_ALIAS(pwm_led2));
#endif

#if !(PWM_LED_EXISTS && PWM_LED1_EXISTS && PWM_LED2_EXISTS)
#error "CONFIG_NINI_LED_DAILY requires three PWM LEDs (pwm-led0/1/2)"
#endif

static int led_pin_init(void)
{
	LOG_DBG("led_pin_init");
#if LED_EXISTS
	gpio_pin_configure_dt(&led, GPIO_OUTPUT);
	gpio_pin_set_dt(&led, 0);
#endif
#if LED0_EXISTS
	gpio_pin_configure_dt(&led0, GPIO_OUTPUT);
	gpio_pin_set_dt(&led0, 0);
#endif
#if LED1_EXISTS
	gpio_pin_configure_dt(&led1, GPIO_OUTPUT);
	gpio_pin_set_dt(&led1, 0);
#endif
#if LED2_EXISTS
	gpio_pin_configure_dt(&led2, GPIO_OUTPUT);
	gpio_pin_set_dt(&led2, 0);
#endif
	return 0;
}

SYS_INIT(led_pin_init, APPLICATION, CONFIG_APPLICATION_INIT_PRIORITY);

static void led_pin_reset(void)
{
	LOG_DBG("led_pin_reset");
#if LED_EXISTS
	gpio_pin_configure_dt(&led, GPIO_DISCONNECTED);
#endif
#if LED0_EXISTS
	gpio_pin_configure_dt(&led0, GPIO_DISCONNECTED);
#endif
#if LED1_EXISTS
	gpio_pin_configure_dt(&led1, GPIO_DISCONNECTED);
#endif
#if LED2_EXISTS
	gpio_pin_configure_dt(&led2, GPIO_DISCONNECTED);
#endif
}

static void led_suspend(void)
{
	LOG_DBG("led_suspend");
#if defined(CONFIG_PM_DEVICE)
	pm_device_action_run(pwm_led.dev, PM_DEVICE_ACTION_SUSPEND);
	pm_device_action_run(pwm_led1.dev, PM_DEVICE_ACTION_SUSPEND);
	pm_device_action_run(pwm_led2.dev, PM_DEVICE_ACTION_SUSPEND);
#endif
	led_pin_reset();
}

static void led_resume(void)
{
	LOG_DBG("led_resume");
#if defined(CONFIG_PM_DEVICE)
	pm_device_action_run(pwm_led.dev, PM_DEVICE_ACTION_RESUME);
	pm_device_action_run(pwm_led1.dev, PM_DEVICE_ACTION_RESUME);
	pm_device_action_run(pwm_led2.dev, PM_DEVICE_ACTION_RESUME);
#endif
	led_pin_init();
}

enum led_ch { LED_CH_R = 0, LED_CH_G = 1, LED_CH_B = 2, LED_CH_COUNT };

#define CH_R (1u << LED_CH_R)
#define CH_G (1u << LED_CH_G)
#define CH_B (1u << LED_CH_B)
#define CH_ALL (CH_R | CH_G | CH_B)

struct led_channel {
	enum sys_led_pattern pattern; /* pattern currently rendered on this channel */
	uint32_t state;               /* phase state (oneshot step counter) */
	uint32_t last_value;          /* last output value (pptt, before brightness) */
};

static struct led_channel chans[LED_CH_COUNT];
static uint8_t led_tracker_count = 1; /* online count, clamped 1..10 */
static uint16_t led_brightness_pptt = 8000; /* global cap = full-scale duty, 80% */
/* Binding: physical position LED1/2/3 (= dts pwm-led0/1/2) -> semantic colour. */
static uint8_t led_phys_color[LED_CH_COUNT] = {LED_CH_R, LED_CH_G, LED_CH_B};
/* Physical position -> PWM device (matches dts pwm-led0/1/2). */
static const struct pwm_dt_spec *const led_pwms[LED_CH_COUNT] = {&pwm_led, &pwm_led1, &pwm_led2};

static enum sys_led_pattern led_patterns[SYS_LED_PATTERN_DEPTH] = {
	[0 ... (SYS_LED_PATTERN_DEPTH - 1)] = SYS_LED_PATTERN_OFF
};
static struct k_spinlock led_state_lock;
/* Counting semaphore (no lost wakeup): give before take still counts. */
static K_SEM_DEFINE(led_wake_sem, 0, 1);
static uint32_t led_generation = 1;
static uint32_t led_off_generation;
/* Reboot requests OFF_FORCE from a thread and resets right after; wait for
 * the worker's black frame to be applied, bounded like the legacy engine. */
#define LED_OFF_WAIT_MS 100U

static uint8_t bind_of_semantic(enum led_ch sem)
{
	for (uint8_t i = 0; i < LED_CH_COUNT; i++) {
		if (led_phys_color[i] == (uint8_t)sem) {
			return i;
		}
	}
	return (uint8_t)sem; /* defensive: identity when the table is corrupt */
}

/* Pattern -> channel mask (channel semantics: red=fault/power, blue=comm,
 * green=keep-alive/confirm; full colour = all three). */
static uint32_t pattern_mask(enum sys_led_pattern p)
{
	switch (p) {
	case SYS_LED_PATTERN_OFF_FORCE:
	case SYS_LED_PATTERN_OFF:
	case SYS_LED_PATTERN_ONESHOT_POWEROFF:
	case SYS_LED_PATTERN_ONESHOT_FULL_COLOR: /* full-colour hit animation (owns all) */
	case SYS_LED_PATTERN_PRESS_FLASH: /* button held: owns all three (blue/red dark, green flashes) */
	case SYS_LED_PATTERN_ERROR_B:
		return CH_ALL;
	case SYS_LED_PATTERN_ON:
	case SYS_LED_PATTERN_SHORT:
	case SYS_LED_PATTERN_CONNECT_HEARTBEAT:
		return CH_B;
	case SYS_LED_PATTERN_ONESHOT_FAIL: /* red only: keep-alive/link continue */
		return CH_R;
	case SYS_LED_PATTERN_ONESHOT_POWERON:
	case SYS_LED_PATTERN_LONG:
	case SYS_LED_PATTERN_ONESHOT_PROGRESS:
	case SYS_LED_PATTERN_ONESHOT_COMPLETE:
	case SYS_LED_PATTERN_ACTIVE_PERSIST:
		return CH_G;
	default:
		return CH_ALL;
	}
}

/* Oneshot completion self-clean: clears only slots holding this pattern. */
static void led_oneshot_done(enum sys_led_pattern done)
{
	k_spinlock_key_t key = k_spin_lock(&led_state_lock);
	for (int prio = 0; prio < SYS_LED_PATTERN_DEPTH; prio++) {
		if (led_patterns[prio] == done) {
			led_patterns[prio] = SYS_LED_PATTERN_OFF;
		}
	}
	k_spin_unlock(&led_state_lock, key);
}

/* Value (0..10000 pptt, before brightness) and refresh step for one channel. */
static uint32_t led_compute(enum led_ch ch, enum sys_led_pattern p, uint32_t *state, uint32_t *step_ms)
{
	const uint32_t now = k_uptime_get_32();
	uint32_t v = 0;
	uint32_t st = 100;

	switch (p) {
	case SYS_LED_PATTERN_OFF_FORCE:
	case SYS_LED_PATTERN_OFF:
		v = 0;
		st = 100;
		break;

	case SYS_LED_PATTERN_ON: /* press feedback (blue is weak at 1k, start at 80%) */
		v = 8000;
		st = 200;
		break;

	case SYS_LED_PATTERN_ACTIVE_PERSIST: { /* green keep-alive swell on the 20s grid @0s:
		  * 1.2s linear up + 1.2s linear down (same shape/phase as the tracker's green);
		  * blue hands over around it via led_gate_blue_for_green() */
		uint32_t phase = now % 20000U;
		if (phase < 1200U) {
			v = 10000U * phase / 1200U;
			st = 20;
		} else if (phase < 2400U) {
			v = 10000U * (2400U - phase) / 1200U;
			st = 20;
		} else {
			v = 0;
			st = 50;
		}
		break;
	}

	case SYS_LED_PATTERN_CONNECT_HEARTBEAT: { /* blue steady, scaled by online count */
		uint32_t n = led_tracker_count;
		if (n < 1U) {
			n = 1U;
		}
		if (n > 10U) {
			n = 10U;
		}
		v = 5000U + 500U * (n - 1U); /* 50% -> 95% of scale */
		if (v > 10000U) {
			v = 10000U;
		}
		st = 100;
		break;
	}

	case SYS_LED_PATTERN_SHORT: /* pairing: 20Hz square, 25ms on / 25ms off */
		v = ((now / 25U) % 2U) ? 0 : 10000;
		st = 25;
		break;

	case SYS_LED_PATTERN_LONG:
		v = (now % 1000U) < 500U ? 10000 : 0;
		st = 50;
		break;

	case SYS_LED_PATTERN_ONESHOT_POWERON: { /* green solid 1.2s (elapsed-time) */
		if (*state == 0) {
			*state = now + 1; /* store start+1; 0 keeps the not-started mark */
		}
		uint32_t elapsed = (now + 1) - *state;
		if (elapsed < 1200U) {
			v = 10000;
			st = 20;
		} else {
			led_oneshot_done(p);
			v = 0;
			st = 100;
		}
		break;
	}

	case SYS_LED_PATTERN_ONESHOT_POWEROFF: { /* 100ms black + 200x5ms full-colour fade */
		uint32_t i = (*state)++;
		if (i == 0) {
			v = 0;
			st = 100;
		} else if (i <= 200) {
			v = (201 - i) * 50; /* 10000 -> 0 */
			st = 5;
		} else {
			/* self-clears: on the receiver this only means "shut down all
			 * trackers" and the receiver stays alive -> back to normal cues */
			led_oneshot_done(p);
			v = 0;
			st = 100;
		}
		break;
	}

	case SYS_LED_PATTERN_ONESHOT_PROGRESS: { /* green triangle 1.2s, peak 7000 */
		uint32_t i = (*state)++;
		if (i <= 60) {
			v = (i <= 30) ? 7000 * i / 30 : 7000 * (60 - i) / 30;
			st = 20;
		} else {
			led_oneshot_done(p);
			st = 100;
		}
		break;
	}

	case SYS_LED_PATTERN_ONESHOT_COMPLETE: { /* green triangle 1.2s, peak 10000 */
		uint32_t i = (*state)++;
		if (i <= 60) {
			v = (i <= 30) ? 10000 * i / 30 : 10000 * (60 - i) / 30;
			st = 20;
		} else {
			led_oneshot_done(p);
			st = 100;
		}
		break;
	}

	case SYS_LED_PATTERN_ONESHOT_FULL_COLOR: { /* hit: full-colour 1.2s triangle */
		uint32_t i = (*state)++;
		if (i <= 60) {
			v = (i <= 30) ? 10000 * i / 30 : 10000 * (60 - i) / 30;
			st = 20;
		} else {
			led_oneshot_done(p);
			st = 100;
		}
		break;
	}

	case SYS_LED_PATTERN_ONESHOT_FAIL: { /* red double blink: 200ms on / 200ms off x 2 */
		uint32_t i = (*state)++;
		if (i < 4) {
			v = (i % 2 == 0) ? 10000 : 0;
			st = 200;
		} else {
			led_oneshot_done(p);
			st = 100;
		}
		break;
	}

	case SYS_LED_PATTERN_PRESS_FLASH: { /* SW0 held (2026-12-19): blue/red dark, green 150ms flash
		  * every second — an unambiguous "press seen" cue and hold-timing beat */
		if (ch == LED_CH_G && (now % 1000U) < 150U) {
			v = 10000;
			st = 25;
		} else {
			v = 0;
			st = 100;
		}
		break;
	}

	case SYS_LED_PATTERN_ERROR_B: /* fault: red steady (blue/green forced dark) */
		v = (ch == LED_CH_R) ? 10000 : 0;
		st = 100;
		break;

	default:
		v = 0;
		st = 100;
		break;
	}

	*step_ms = st;
	return v;
}

/* Channel's current pattern: scan slots top-down; OFF yields; mask decides. */
static enum sys_led_pattern resolve_channel(const enum sys_led_pattern *slots, enum led_ch ch)
{
	for (int prio = 0; prio < SYS_LED_PATTERN_DEPTH; prio++) {
		enum sys_led_pattern p = slots[prio];
		if (p == SYS_LED_PATTERN_OFF) {
			continue;
		}
		if (pattern_mask(p) & (1u << ch)) {
			return p;
		}
	}
	return SYS_LED_PATTERN_OFF;
}

/* Blue/green hand-over on the 20s grid (2026-12-19, replaces v25's value
 * crossfade): blue fades out 18.3-19.5s, dark 19.5-20.0 (0.5s), green swells
 * 0-2.4s, dark 2.4-2.9 (0.5s), blue fades back 2.9-4.1s. Applied only while
 * blue renders a blue-only cue (mask CH_B, pairing SHORT excluded) and green a
 * green-only cue (CH_G); full-colour cues (pair hit, shutdown confirmation,
 * fade, press flash: CH_ALL) are intentional and pass through untouched.
 * Pairing (SHORT) takes priority: the green swell is suppressed instead. */
#define NINI_GATE_FADE_MS 1200U
#define NINI_GATE_GAP_MS 500U
static uint32_t nini_blue_gate(uint32_t phase)
{
	uint32_t green_end = 2U * NINI_GATE_FADE_MS;          /* 2400 */
	uint32_t blue_in_start = green_end + NINI_GATE_GAP_MS; /* 2900 */
	uint32_t blue_in_end = blue_in_start + NINI_GATE_FADE_MS; /* 4100 */
	uint32_t blue_out_end = 20000U - NINI_GATE_GAP_MS;  /* 19500 */
	uint32_t blue_out_start = blue_out_end - NINI_GATE_FADE_MS; /* 18300 */

	if (phase < blue_in_start) {
		return 0;
	}
	if (phase < blue_in_end) {
		return 10000U * (phase - blue_in_start) / NINI_GATE_FADE_MS;
	}
	if (phase < blue_out_start) {
		return 10000U;
	}
	if (phase < blue_out_end) {
		return 10000U * (blue_out_end - phase) / NINI_GATE_FADE_MS;
	}
	return 0;
}

static void led_gate_blue_for_green(void)
{
	/* Pairing wins (2026-12-19): the blue 20Hz search blink must never be
	 * interrupted, so the green keep-alive swell yields instead (one-shot green
	 * confirm triangles are not affected). */
	if (chans[LED_CH_B].pattern == SYS_LED_PATTERN_SHORT) {
		if (chans[LED_CH_G].pattern == SYS_LED_PATTERN_ACTIVE_PERSIST) {
			chans[LED_CH_G].last_value = 0;
		}
		return;
	}
	if (pattern_mask(chans[LED_CH_B].pattern) != CH_B || pattern_mask(chans[LED_CH_G].pattern) != CH_G) {
		return;
	}
	uint32_t gate = nini_blue_gate(k_uptime_get_32() % 20000U);
	if (gate < 10000U) {
		chans[LED_CH_B].last_value = chans[LED_CH_B].last_value * gate / 10000U;
	}
}

/* Value -> PWM duty with brightness multiplier; routed via the binding table. */
static void led_channels_apply(void)
{
	const uint32_t br = led_brightness_pptt;
	for (int sem = 0; sem < LED_CH_COUNT; sem++) {
		uint32_t v = chans[sem].last_value * br / 10000U;
		if (v > 10000U) {
			v = 10000U;
		}
		uint8_t phys = bind_of_semantic((enum led_ch)sem);
		if (phys >= LED_CH_COUNT) {
			phys = (uint8_t)sem; /* defensive: identity when table corrupt */
		}
		const struct pwm_dt_spec *spec = led_pwms[phys];
		(void)pwm_set_pulse_dt(spec, spec->period / 10000U * v);
	}
}

/* Boot settings validation (pure): 0xFF sentinels -> defaults. */
static void led_nini_settings_validate(uint8_t saved_bright, const uint8_t saved_bind[LED_CH_COUNT],
	uint16_t *bright_pptt, uint8_t bind[LED_CH_COUNT])
{
	static const uint8_t identity[LED_CH_COUNT] = {LED_CH_R, LED_CH_G, LED_CH_B};

	*bright_pptt = (saved_bright <= 100U) ? (uint16_t)(saved_bright * 100U) : 8000U;
	bool seen[LED_CH_COUNT] = {false, false, false};
	bool perm = true;
	for (int i = 0; i < LED_CH_COUNT; i++) {
		if (saved_bind[i] >= LED_CH_COUNT || seen[saved_bind[i]]) {
			perm = false;
			break;
		}
		seen[saved_bind[i]] = true;
	}
	memcpy(bind, perm ? saved_bind : identity, LED_CH_COUNT);
}

static void led_thread(void)
{
	/* NVS restore: 0xFF sentinels; sys_read_checked leaves the buffer alone
	 * on any error (unlike sys_read, which clears it). */
	uint8_t saved_bright = 0xFF;
	uint8_t saved_bind[LED_CH_COUNT] = {0xFF, 0xFF, 0xFF};
	(void)sys_read_checked(LED_BRIGHT_NVS, &saved_bright, sizeof(saved_bright));
	(void)sys_read_checked(LED_BIND_NVS, saved_bind, sizeof(saved_bind));
	uint16_t bright_pptt;
	uint8_t bind[LED_CH_COUNT];
	led_nini_settings_validate(saved_bright, saved_bind, &bright_pptt, bind);
	led_brightness_pptt = bright_pptt;
	memcpy(led_phys_color, bind, LED_CH_COUNT);
	for (int i = 0; i < LED_CH_COUNT; i++) {
		if (!device_is_ready(led_pwms[i]->dev)) {
			LOG_ERR("LED pwm device %d not ready", i);
		}
	}
	led_resume(); /* PWM devices must be ACTIVE before any output */

	while (1) {
		enum sys_led_pattern slots[SYS_LED_PATTERN_DEPTH];
		k_spinlock_key_t key = k_spin_lock(&led_state_lock);
		memcpy(slots, led_patterns, sizeof(slots));
		uint32_t generation = led_generation;
		k_spin_unlock(&led_state_lock, key);

		uint32_t min_step = 100;
		for (int ch = 0; ch < LED_CH_COUNT; ch++) {
			enum sys_led_pattern p = resolve_channel(slots, (enum led_ch)ch);
			if (p != chans[ch].pattern) {
				chans[ch].pattern = p;
				chans[ch].state = 0; /* phase reset on pattern change */
			}
			uint32_t step = 100;
			uint32_t v = led_compute((enum led_ch)ch, p, &chans[ch].state, &step);
			chans[ch].last_value = v;
			if (step < min_step) {
				min_step = step;
			}
		}
		led_gate_blue_for_green();
		led_channels_apply();

		const bool on = chans[LED_CH_R].pattern > SYS_LED_PATTERN_OFF ||
				chans[LED_CH_G].pattern > SYS_LED_PATTERN_OFF ||
				chans[LED_CH_B].pattern > SYS_LED_PATTERN_OFF;
		if (!on) {
			led_suspend();
			key = k_spin_lock(&led_state_lock);
			if (generation == led_generation) {
				led_off_generation = generation; /* black frame applied */
			}
			k_spin_unlock(&led_state_lock, key);
			(void)k_sem_take(&led_wake_sem, K_FOREVER);
			led_resume(); /* PWM devices must be ACTIVE again after sleep */
			continue;
		}
		k_msleep(min_step);
	}
}

void set_led(enum sys_led_pattern led_pattern, int priority)
{
	LOG_DBG("set_led: pattern %d, priority %d", led_pattern, priority);
	if (priority < 0 || priority >= SYS_LED_PATTERN_DEPTH) {
		return;
	}
	k_spinlock_key_t key = k_spin_lock(&led_state_lock);
	bool from_led_thread = (k_current_get() == led_thread_id);
	if (from_led_thread && led_pattern == SYS_LED_PATTERN_OFF_FORCE) {
		/* OFF_FORCE semantics: suppress everything (clear all slots, write slot 0) */
		for (int prio = 0; prio < SYS_LED_PATTERN_DEPTH; prio++) {
			led_patterns[prio] = SYS_LED_PATTERN_OFF;
		}
		led_patterns[SYS_LED_PRIORITY_HIGHEST] = led_pattern;
	} else {
		led_patterns[priority] = led_pattern;
	}
	led_generation++;
	uint32_t generation = led_generation;
	k_spin_unlock(&led_state_lock, key);

	k_sem_give(&led_wake_sem); /* wake the all-dark sleep (counting, no lost wakeup) */
	k_wakeup(led_thread_id);   /* cut a render-step sleep short */

	/* Thread requesting forced-off waits (bounded) for the worker's black
	 * frame, mirroring the legacy engine's reboot contract. Never wait from
	 * an ISR or from the hardware-owning thread. */
	if (led_pattern == SYS_LED_PATTERN_OFF_FORCE && !from_led_thread && !k_is_in_isr()) {
		int64_t deadline = k_uptime_get() + LED_OFF_WAIT_MS;
		while (true) {
			key = k_spin_lock(&led_state_lock);
			bool applied = led_off_generation == generation;
			bool superseded = led_generation != generation;
			k_spin_unlock(&led_state_lock, key);
			if (applied || superseded || k_uptime_get() >= deadline) {
				break;
			}
			k_msleep(1);
		}
	}
}

void led_set_tracker_count(uint8_t count)
{
	if (count < 1U) {
		count = 1U;
	} else if (count > 10U) {
		count = 10U;
	}
	led_tracker_count = count;
}

void set_led_brightness(uint8_t percent)
{
	if (percent > 100U) {
		percent = 100U;
	}
	led_brightness_pptt = (uint16_t)(percent * 100U); /* 0-100 (0 = all dark) */
	(void)sys_write_checked(LED_BRIGHT_NVS, &percent, sizeof(percent));
}

uint8_t get_led_brightness(void)
{
	return (uint8_t)(led_brightness_pptt / 100U);
}

/* Binding: phys_colors[3] = colour (0=R 1=G 2=B) on physical LED1/2/3;
 * must be a permutation of R/G/B (defensively re-checked here). */
bool set_led_binding(const uint8_t phys_colors[LED_CH_COUNT])
{
	if (!phys_colors) {
		return false;
	}
	bool seen[LED_CH_COUNT] = {false, false, false};
	for (int i = 0; i < LED_CH_COUNT; i++) {
		if (phys_colors[i] >= LED_CH_COUNT || seen[phys_colors[i]]) {
			return false;
		}
		seen[phys_colors[i]] = true;
	}
	memcpy(led_phys_color, phys_colors, LED_CH_COUNT);
	(void)sys_write_checked(LED_BIND_NVS, phys_colors, LED_CH_COUNT);
	return true;
}

void get_led_binding(uint8_t phys_colors[LED_CH_COUNT])
{
	if (!phys_colors) {
		return;
	}
	memcpy(phys_colors, led_phys_color, LED_CH_COUNT);
}

void reset_led_binding(void)
{
	static const uint8_t identity[LED_CH_COUNT] = {LED_CH_R, LED_CH_G, LED_CH_B};
	(void)set_led_binding(identity);
}
