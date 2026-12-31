#!/usr/bin/env python3
"""Extract receiver ESB NINI request/poll/hold bodies and run fixture tests."""
from pathlib import Path
import os
import re
import shlex
import subprocess
import sys
import tempfile

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
sys.path.insert(0, str(HERE.parent / "harness"))
from c_extract import extract_block  # noqa: E402
from relay_config import select_relay  # noqa: E402


def function(source, name):
    pattern = r'^[\w \t*]+\b' + re.escape(name) + r'\s*\([^;{}]*\)\s*\{'
    matches = list(re.finditer(pattern, source, re.MULTILINE))
    if len(matches) != 1:
        raise ValueError(f'Expected one production function {name}, found {len(matches)}')
    return extract_block(source, pattern)


FUNCTIONS = (
    'nini_fill_reject',
    'nini_deliver_result',
    'esb_set_nini_migration_result_cb',
    'esb_nini_roster_revision',
    'esb_nini_migration_business_active',
    'esb_nini_set_migration_hold',
    'esb_nini_set_relay_auto_pause',
    'esb_nini_relay_force_active',
    'esb_nini_radio_fault',
    'esb_nini_radio_startup_state',
    'esb_get_receiver_channel_stored',
    'esb_nini_get_diag_info',
    'esb_nini_channel_request',
    'esb_nini_channel_cancel',
    'channel_change_start',
    'channel_change_poll',
    'channel_apply',
    'channel_command_for_tracker',
    'radio_operation_begin',
    'esb_radio_operation_begin',
    'esb_radio_tracker_ota_begin',
    'esb_radio_self_ota_begin',
    'esb_radio_operation_end',
    'nini_channel_radio_begin',
    'esb_rf_channel_resolve',
)

PRELUDE = r'''
#include <assert.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "nini_channel.h"

#define MAX_TRACKERS 16
#define BIT(n) (1u << (n))
#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#define BUILD_ASSERT(x) _Static_assert(x, #x)
#define ARG_UNUSED(x) (void)(x)
#define MIN(a, b) ((a) < (b) ? (a) : (b))
#define CONFIG_RADIO_RF_CHANNEL 84
#define ESB_RF_CHANNEL_DEFAULT 0xFF
#define ESB_RF_CHANNEL_ZERO_ENC 128
#define ESB_PONG_FLAG_NORMAL 0x00
#define ESB_PONG_FLAG_SET_CHANNEL 0x0A
#define ESB_PONG_FLAG_CLEAR_CHANNEL 0x0B
#define CHANNEL_CHANGE_ANNOUNCE_MS 3000
#define SYS_STATUS_CONNECTION_ERROR 0
#define RF_CHANNEL 0
#define K_FOREVER 0
#define LOG_INF(...) ((void)0)
#define LOG_WRN(...) ((void)0)
#define LOG_ERR(...) ((void)0)

typedef int atomic_t;
typedef int atomic_val_t;
struct k_mutex { int x; };
#define K_MUTEX_DEFINE(name) struct k_mutex name
static inline atomic_val_t atomic_get(const atomic_t *p) { return *p; }
static inline void atomic_set(atomic_t *p, atomic_val_t v) { *p = v; }
static inline bool atomic_cas(atomic_t *p, atomic_val_t o, atomic_val_t n)
{
	if (*p != o) { return false; }
	*p = n;
	return true;
}
static inline int irq_lock(void) { return 0; }
static inline void irq_unlock(int k) { (void)k; }
static inline void k_mutex_lock(struct k_mutex *m, int t) { (void)m; (void)t; }
static inline void k_mutex_unlock(struct k_mutex *m) { (void)m; }
static inline void k_sem_give(int *s) { (void)s; }
static int64_t fixture_now = 1000;
static inline int64_t k_uptime_get(void) { return fixture_now; }
static inline void set_status(int s, bool v) { (void)s; (void)v; }

static inline uint8_t esb_rf_channel_encode(uint8_t channel)
{
	return channel == 0 ? ESB_RF_CHANNEL_ZERO_ENC : channel;
}
static inline uint8_t esb_rf_channel_decode(uint8_t stored)
{
	if (stored == ESB_RF_CHANNEL_ZERO_ENC) { return 0; }
	if (stored == ESB_RF_CHANNEL_DEFAULT || stored == 0 || stored > 100) {
		return ESB_RF_CHANNEL_DEFAULT;
	}
	return stored;
}
static uint8_t esb_rf_channel_resolve(uint8_t channel);

enum esb_radio_startup {
	ESB_RADIO_STARTING,
	ESB_RADIO_READY,
	ESB_RADIO_STARTUP_FAILED,
};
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
typedef void (*esb_channel_change_done_cb_t)(bool success);

static atomic_t radio_operation_busy, radio_startup_state, nini_migration_hold;
static atomic_t nini_relay_auto_pause;
static atomic_t tdma_shadow_desired_mask, tdma_shadow_pending_join_mask;
static atomic_t tdma_shadow_pending_leave_mask;
static atomic_t test_all_state_valid, test_all_enabled;
static bool esb_radio_fault;
static uint8_t tdma_cap_level, tdma_published_cap_level, tdma_config_epoch;
static uint32_t tdma_active_mask, auto_loss_reset_epoch, decision_ready_mask;
static uint32_t tracker_roster_revision;
static bool esb_pairing, esb_clearing;
static uint8_t receiver_rf_channel = 0xFF;
static uint8_t stored_trackers;
static uint64_t stored_tracker_addr[MAX_TRACKERS];
static struct k_mutex tracker_store_lock;
static esb_nini_migration_result_cb_t nini_migration_result_cb;
static esb_channel_change_done_cb_t channel_change_done_cb;
static uint8_t pending_channel, channel_command;
static uint32_t channel_target_mask;
static bool channel_change_automatic, channel_change_nini;
static uint32_t channel_change_required_mask, channel_change_roster_revision;
static uint8_t channel_change_nini_origin, channel_change_nini_kind;
static uint8_t channel_change_resolved_target;
static uint32_t channel_change_cancel_generation;
static int64_t channel_change_committed_at_ms;
static uint32_t channel_change_generation;
static uint8_t channel_change_old_home;
static atomic_t channel_change_pending;
static int64_t channel_change_timeout;
static bool fixture_rx_running, fixture_ota_relay, fixture_receiver_ota;
static bool fixture_collect, fixture_batch, fixture_abort_pending;
static bool fixture_loss_idle = true;
static uint8_t fixture_physical = 84;
static uint8_t fixture_durable = 0xFF;
static bool fixture_fail_store;
static bool fixture_auto_enabled;
static struct esb_auto_loss_snapshot fixture_snap;

static bool esb_ota_relay_is_active(void) { return fixture_ota_relay; }
static bool receiver_ota_is_active(void) { return fixture_receiver_ota; }
static bool data_collect_is_active(void) { return fixture_collect; }
static bool data_collect_batch_is_active(void) { return fixture_batch; }
static bool esb_ota_relay_abort_pending(uint8_t id) { (void)id; return fixture_abort_pending; }
static bool esb_loss_operations_idle(void) { return fixture_loss_idle; }
static bool esb_channel_is_busy(void) { return false; }
static void esb_get_auto_loss_snapshot(struct esb_auto_loss_snapshot *out) { *out = fixture_snap; }
static void esb_auto_loss_invalidate(void) { auto_loss_reset_epoch++; }
static void auto_channel_set_enabled(bool enabled) { fixture_auto_enabled = enabled; }
static bool auto_channel_decision_valid(uint32_t generation) { (void)generation; return false; }
static void auto_channel_migration_complete(uint32_t gen, uint8_t old_home, uint8_t home,
					    bool success)
{
	(void)gen; (void)old_home; (void)home; (void)success;
}
static int esb_stop_rx(void) { fixture_rx_running = false; return 0; }
static int esb_flush_rx(void) { return 0; }
static void esb_rx_discontinuity(void) {}
static int esb_set_rf_channel(uint32_t ch) { fixture_physical = (uint8_t)ch; return 0; }
static int esb_start_rx(void) { fixture_rx_running = true; return 0; }
static int sys_write_checked(int key, const void *data, size_t len)
{
	(void)key;
	if (fixture_fail_store) { return -EIO; }
	if (len == 1) { fixture_durable = *(const uint8_t *)data; }
	return 0;
}
'''


def main():
    source = select_relay((ROOT / "src/connection/esb.c").read_text(), enabled=False)
    struct_spec = extract_block(source, r'^struct channel_change_spec\s*\{', True)
    bodies = '\n'.join(function(source, name) for name in FUNCTIONS)
    test = (HERE / "test_esb.c").read_text()
    with tempfile.TemporaryDirectory(prefix="receiver-nini-esb-") as directory:
        generated = Path(directory) / "test.c"
        generated.write_text(
            PRELUDE + "\n" + struct_spec + "\n"
            + "static int channel_apply(uint8_t encoded);\n"
            + "void esb_radio_operation_end(void);\n"
            + "static int nini_channel_radio_begin(void);\n"
            + "static int channel_change_start(const struct channel_change_spec *spec);\n"
            + "static int esb_radio_operation_begin(void);\n"
            + "static int radio_operation_begin(bool replace_collection, bool require_radio);\n"
            + bodies + "\n" + test
        )
        binary = Path(directory) / "test"
        compiler = shlex.split(os.environ.get("CC", "cc"))
        flags = [
            "-std=c11", "-O1", "-g", "-Wall", "-Wextra", "-Werror",
            "-Wno-unused-function", "-Wno-unused-variable", "-Wno-unused-parameter",
            "-DCONFIG_NINI_CHANNELAUTO=1",
            "-I", str(ROOT / "src/connection"),
            str(generated), "-o", str(binary),
        ]
        subprocess.run(compiler + flags, check=True)
        subprocess.run([str(binary)], check=True)


if __name__ == "__main__":
    main()
