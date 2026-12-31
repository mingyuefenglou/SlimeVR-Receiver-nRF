#!/usr/bin/env python3
"""Compile the production NINI adapter against minimal stub headers and test it."""
from pathlib import Path
import os
import shlex
import subprocess
import sys
import tempfile

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]

STUB_KERNEL = r'''
#ifndef STUB_KERNEL_H
#define STUB_KERNEL_H
#include <stdint.h>
#include <stdbool.h>
typedef struct { int dummy; } k_timeout_t;
#define K_FOREVER ((k_timeout_t){0})
#define K_MSEC(x) ((k_timeout_t){x})
#define K_NO_WAIT ((k_timeout_t){0})
struct k_mutex { int dummy; };
struct k_sem { int dummy; };
#define K_MUTEX_DEFINE(name) struct k_mutex name
#define K_SEM_DEFINE(name, initial, maximum) struct k_sem name
#define K_THREAD_DEFINE(...) int stub_k_thread_decl
#define ARG_UNUSED(x) (void)(x)
void stub_k_mutex_lock(struct k_mutex *m);
void stub_k_mutex_unlock(struct k_mutex *m);
int stub_k_sem_take(struct k_sem *s, k_timeout_t timeout);
void stub_k_sem_give(struct k_sem *s);
void stub_k_msleep(int ms);
int64_t stub_k_uptime_get(void);
static inline void k_mutex_lock(struct k_mutex *m, k_timeout_t t)
{
	(void)t;
	stub_k_mutex_lock(m);
}
static inline void k_mutex_unlock(struct k_mutex *m) { stub_k_mutex_unlock(m); }
static inline int k_sem_take(struct k_sem *s, k_timeout_t t)
{
	return stub_k_sem_take(s, t);
}
static inline void k_sem_give(struct k_sem *s) { stub_k_sem_give(s); }
static inline void k_msleep(int ms) { stub_k_msleep(ms); }
static inline int64_t k_uptime_get(void) { return stub_k_uptime_get(); }
#endif
'''

STUB_PRINTK = r'''
#ifndef STUB_PRINTK_H
#define STUB_PRINTK_H
int printk(const char *fmt, ...);
#endif
'''

STUB_LOG = r'''
#ifndef STUB_LOG_H
#define STUB_LOG_H
#define LOG_MODULE_DECLARE(...)
void stub_log(int level, const char *fmt, ...);
#define LOG_INF(...) stub_log(0, __VA_ARGS__)
#define LOG_WRN(...) stub_log(1, __VA_ARGS__)
#define LOG_ERR(...) stub_log(2, __VA_ARGS__)
#endif
'''

STUB_UTIL = r'''
#ifndef STUB_UTIL_H
#define STUB_UTIL_H
#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#endif
'''

STUB_PRIORITY = r'''
#ifndef STUB_THREAD_PRIORITY_H
#define STUB_THREAD_PRIORITY_H
#define AUTO_CHANNEL_THREAD_PRIORITY 8
#endif
'''

STUB_ESB = r'''
#ifndef STUB_ESB_H
#define STUB_ESB_H
#include <stdbool.h>
#include <stdint.h>
#include "nini_channel.h"

#define ESB_RF_CHANNEL_DEFAULT 0xFF
#define CONFIG_RADIO_RF_CHANNEL 84
enum esb_radio_startup {
	ESB_RADIO_STARTING,
	ESB_RADIO_READY,
	ESB_RADIO_STARTUP_FAILED,
};
static inline uint8_t esb_rf_channel_encode(uint8_t channel)
{
	return channel == 0 ? 128 : channel;
}
static inline uint8_t esb_rf_channel_decode(uint8_t stored)
{
	if (stored == 128) { return 0; }
	if (stored == ESB_RF_CHANNEL_DEFAULT || stored == 0 || stored > 100) {
		return ESB_RF_CHANNEL_DEFAULT;
	}
	return stored;
}
static inline uint8_t esb_rf_channel_resolve(uint8_t channel)
{
	return channel == ESB_RF_CHANNEL_DEFAULT ? CONFIG_RADIO_RF_CHANNEL : channel;
}
struct esb_auto_loss_snapshot {
	struct { uint32_t received, gaps, restarts; } tracker[16];
	uint32_t active_mask, reset_epoch, ready_mask;
	uint8_t layout_epoch, home;
	bool cap_pending, eligible, relay_eligible;
};
struct esb_nini_migration_request {
	uint32_t generation;
	uint32_t roster_revision;
	uint32_t required_mask;
	enum nini_channel_kind kind;
	enum nini_channel_origin origin;
	enum nini_channel_command command;
	uint8_t encoded_target;
	uint8_t expected_home;
	uint8_t resolved_target;
};
struct esb_nini_migration_result {
	uint32_t generation;
	uint32_t roster_revision;
	uint32_t required_mask;
	uint32_t reset_epoch;
	enum nini_channel_kind kind;
	uint8_t expected_home;
	uint8_t resolved_target;
	uint8_t actual_home;
	uint8_t layout_epoch;
	uint8_t outcome;
	int commit_errno;
	int64_t committed_at_ms;
	bool radio_fault;
};
typedef void (*esb_nini_migration_result_cb_t)(const struct esb_nini_migration_result *result);
void esb_get_auto_loss_snapshot(struct esb_auto_loss_snapshot *out);
void esb_auto_loss_rebase(struct esb_auto_loss_snapshot *out);
void esb_set_nini_migration_result_cb(esb_nini_migration_result_cb_t cb);
int esb_nini_channel_request(const struct esb_nini_migration_request *request,
			     struct esb_nini_reject_info *reject_out);
bool esb_nini_channel_cancel(uint32_t generation);
uint32_t esb_nini_roster_revision(void);
bool esb_nini_migration_business_active(void);
void esb_nini_set_migration_hold(bool hold);
void esb_nini_set_relay_auto_pause(bool pause);
bool esb_nini_relay_force_active(void);
bool esb_nini_radio_fault(void);
uint8_t esb_nini_radio_startup_state(void);
uint8_t esb_get_receiver_channel_stored(void);
void esb_nini_get_diag_info(struct esb_nini_diag_info *out);
int esb_get_rf_channel(uint32_t *channel);
uint8_t esb_get_receiver_channel(void);
#endif
'''


def write_file(path, text):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(text)


def main():
    with tempfile.TemporaryDirectory(prefix="receiver-nini-adapter-") as directory:
        base = Path(directory)
        stubs = base / "stubs"
        write_file(stubs / "zephyr/kernel.h", STUB_KERNEL)
        write_file(stubs / "zephyr/sys/printk.h", STUB_PRINTK)
        write_file(stubs / "zephyr/logging/log.h", STUB_LOG)
        write_file(stubs / "zephyr/sys/util.h", STUB_UTIL)
        write_file(stubs / "thread_priority.h", STUB_PRIORITY)
        write_file(stubs / "connection/esb.h", STUB_ESB)
        binary = base / "test"
        compiler = shlex.split(os.environ.get("CC", "cc"))
        flags = [
            "-std=c11", "-O1", "-g", "-Wall", "-Wextra", "-Werror",
            "-Wno-unused-function", "-Wno-unused-variable", "-Wno-unused-parameter",
            "-I", str(stubs),
            "-I", str(ROOT / "src/connection"),
            str(HERE / "test_adapter.c"),
            str(ROOT / "src/connection/nini_channel.c"),
            "-o", str(binary),
        ]
        subprocess.run(compiler + flags, check=True)
        subprocess.run([str(binary)], check=True)


if __name__ == "__main__":
    main()
