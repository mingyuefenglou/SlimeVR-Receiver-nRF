#include "nini_channel_esb.h"
#include "connection/esb.h"
#include "thread_priority.h"

#include <zephyr/kernel.h>
#include <errno.h>

static struct nini_channel channel;
static K_MUTEX_DEFINE(channel_lock);
static K_SEM_DEFINE(channel_started, 0, 1);
static uint32_t channel_generation;

static void nini_channel_commit(const struct esb_nini_migration_result *result)
{
	struct nini_channel_commit commit = {
		.generation = result->generation,
		.roster_revision = result->roster_revision,
		.reset_epoch = result->reset_epoch,
		.layout_epoch = result->layout_epoch,
		.kind = result->kind,
		.expected_home = result->expected_home,
		.resolved_target = result->resolved_target,
		.actual_home = result->actual_home,
		.commit_errno = result->commit_errno,
		.committed_at_ms = result->committed_at_ms,
		.radio_fault = result->radio_fault,
	};
	k_mutex_lock(&channel_lock, K_FOREVER);
	nini_channel_on_commit(&channel, &commit);
	k_mutex_unlock(&channel_lock);
}

static int snapshot_to_channel(struct esb_auto_loss_snapshot *snapshot, uint8_t *home,
			       uint32_t *required_mask)
{
	esb_get_auto_loss_snapshot(snapshot);
	*home = snapshot->home;
	*required_mask = snapshot->active_mask & 0xffff;
	if (!snapshot->eligible || snapshot->cap_pending) {
		return -EBUSY;
	}
	return 0;
}

static int begin_migration(uint8_t origin, uint8_t command, uint8_t encoded,
			   uint8_t resolved_target)
{
	struct esb_auto_loss_snapshot snapshot;
	uint8_t expected_home;
	uint32_t required_mask;
	int err = snapshot_to_channel(&snapshot, &expected_home, &required_mask);
	if (err) {
		return err;
	}

	k_mutex_lock(&channel_lock, K_FOREVER);
	if (nini_channel_is_active(&channel)) {
		k_mutex_unlock(&channel_lock);
		return -EBUSY;
	}
	if (channel_generation <= channel.active.generation) {
		channel_generation = channel.active.generation;
	}
	struct nini_channel_request request = {
		.generation = ++channel_generation,
		.roster_revision = esb_nini_roster_revision(),
		.announce_mask = 0xffff,
		.required_mask = required_mask,
		.command = command,
		.encoded_target = encoded,
		.expected_home = expected_home,
		.resolved_target = resolved_target,
		.old_encoded = esb_get_receiver_channel(),
		.kind = NINI_CHANNEL_FORWARD,
		.origin = origin,
	};
	err = nini_channel_begin(&channel, &request, k_uptime_get());
	if (!err) {
		struct esb_nini_migration_request esb_request = {
			.generation = request.generation,
			.roster_revision = request.roster_revision,
			.required_mask = required_mask,
			.command = command,
			.encoded_target = encoded,
			.expected_home = expected_home,
			.resolved_target = resolved_target,
			.origin = origin,
			.kind = NINI_CHANNEL_FORWARD,
		};
		/* Keep state reserved until ESB has accepted the pending transaction;
		 * an off racing this registration must not be lost before cancel. */
		err = esb_nini_channel_request(&esb_request);
		if (err) {
			nini_channel_admission_failed(&channel, request.generation);
		}
	}
	k_mutex_unlock(&channel_lock);
	return err;
}

int nini_channel_esb_manual(uint8_t channel_number, bool clear)
{
	if (!clear && channel_number > 100) {
		return -EINVAL;
	}
	uint8_t encoded = clear ? ESB_RF_CHANNEL_DEFAULT : esb_rf_channel_encode(channel_number);
	uint8_t resolved = clear ? esb_rf_channel_resolve(esb_rf_channel_decode(ESB_RF_CHANNEL_DEFAULT))
				  : channel_number;
	return begin_migration(NINI_CHANNEL_MANUAL,
			       clear ? NINI_CHANNEL_CLEAR : NINI_CHANNEL_SET,
			       encoded, resolved);
}

int nini_channel_esb_test(uint8_t channel_number, bool clear)
{
	if (!clear && channel_number > 100) {
		return -EINVAL;
	}
	uint8_t encoded = clear ? ESB_RF_CHANNEL_DEFAULT : esb_rf_channel_encode(channel_number);
	uint8_t resolved = clear ? esb_rf_channel_resolve(esb_rf_channel_decode(ESB_RF_CHANNEL_DEFAULT))
				  : channel_number;
	return begin_migration(NINI_CHANNEL_TEST,
			       clear ? NINI_CHANNEL_CLEAR : NINI_CHANNEL_SET,
			       encoded, resolved);
}

int nini_channel_esb_on(void)
{
	/* H1b0 is migration-only. Do not pretend that automatic policy is built. */
	return -ENOTSUP;
}

void nini_channel_esb_off(void)
{
	bool cancel_esb = false;
	uint32_t generation = 0;
	k_mutex_lock(&channel_lock, K_FOREVER);
	cancel_esb = nini_channel_cancel(&channel, k_uptime_get());
	generation = channel.active.generation;
	k_mutex_unlock(&channel_lock);
	if (cancel_esb) {
		(void)esb_nini_channel_cancel(generation);
	}
}

bool nini_channel_esb_is_active(void)
{
	k_mutex_lock(&channel_lock, K_FOREVER);
	bool active = nini_channel_is_active(&channel);
	k_mutex_unlock(&channel_lock);
	return active;
}

struct nini_channel_status nini_channel_esb_status(void)
{
	struct nini_channel_status status;
	k_mutex_lock(&channel_lock, K_FOREVER);
	status.state = channel.state;
	status.result = channel.last_result;
	status.active = channel.active;
	status.announced_at_ms = channel.announced_at_ms;
	status.committed_at_ms = channel.committed_at_ms;
	status.recovered_at_ms = channel.recovered_at_ms;
	status.recovered_mask = channel.recovered_mask;
	status.postcheck_count = channel.postcheck_count;
	status.cancel_requested = channel.cancel_requested;
	status.latched_auto = channel.latched_auto;
	k_mutex_unlock(&channel_lock);
	return status;
}

static int channel_step(void)
{
	if (esb_nini_migration_business_active()) {
		/* OTA/raw/pairing/relay/radio-fault own recovery. Cancel pending
		 * work or mark a committed migration unverified; never leave a
		 * delayed rollback to reclaim the radio later. */
		nini_channel_esb_off();
	}
	struct nini_channel_snapshot snapshot = {0};
	struct esb_auto_loss_snapshot esb_snapshot;
	enum nini_channel_action action = NINI_CHANNEL_ACTION_NONE;
	struct nini_channel_request rollback;
	int delay = 100;

	k_mutex_lock(&channel_lock, K_FOREVER);
	if (channel.state == NINI_CHANNEL_IDLE
	    || channel.state == NINI_CHANNEL_CANCELLING
	    || channel.state == NINI_CHANNEL_RADIO_FAULT) {
		k_mutex_unlock(&channel_lock);
		return 100;
	}
	if (channel.state == NINI_CHANNEL_RECOVER
	    || channel.state == NINI_CHANNEL_ROLLBACK_RECOVER
	    || channel.state == NINI_CHANNEL_POSTCHECK) {
		esb_get_auto_loss_snapshot(&esb_snapshot);
		for (unsigned i = 0; i < 16; i++) {
			snapshot.received[i] = esb_snapshot.tracker[i].received;
			snapshot.gaps[i] = esb_snapshot.tracker[i].gaps;
		}
		snapshot.active_mask = esb_snapshot.active_mask;
		snapshot.ready_mask = esb_snapshot.ready_mask;
		snapshot.reset_epoch = esb_snapshot.reset_epoch;
		snapshot.layout_epoch = esb_snapshot.layout_epoch;
		snapshot.home = esb_snapshot.home;
		snapshot.cap_pending = esb_snapshot.cap_pending;
		snapshot.eligible = esb_snapshot.eligible;
		action = nini_channel_tick(&channel, &snapshot, k_uptime_get());
		if (channel.state == NINI_CHANNEL_POSTCHECK && !channel.postcheck_need_baseline) {
			delay = 1000;
		}
	} else {
		action = nini_channel_tick(&channel, NULL, k_uptime_get());
	}
	if (action == NINI_CHANNEL_ACTION_ROLLBACK) {
		rollback = channel.active;
		struct esb_nini_migration_request request = {
			.generation = rollback.generation,
			.roster_revision = rollback.roster_revision,
			.required_mask = rollback.required_mask,
			.command = rollback.command,
			.encoded_target = rollback.encoded_target,
			.expected_home = rollback.expected_home,
			.resolved_target = rollback.resolved_target,
			.origin = rollback.origin,
			.kind = rollback.kind,
		};
		if (esb_nini_channel_request(&request)) {
			nini_channel_admission_failed(&channel, rollback.generation);
		}
	}
	k_mutex_unlock(&channel_lock);

	if (action == NINI_CHANNEL_ACTION_REBASE) {
		esb_auto_loss_rebase(&esb_snapshot);
	}
	return delay;
}

static void channel_thread(void *a, void *b, void *c)
{
	ARG_UNUSED(a);
	ARG_UNUSED(b);
	ARG_UNUSED(c);
	k_sem_take(&channel_started, K_FOREVER);
	while (true) {
		int delay = channel_step();
		k_msleep(delay);
	}
}
K_THREAD_DEFINE(nini_channel_worker, 2048, channel_thread, NULL, NULL, NULL,
		AUTO_CHANNEL_THREAD_PRIORITY, 0, 0);

void nini_channel_esb_init(const uint8_t identity[6])
{
	ARG_UNUSED(identity);
	nini_channel_init(&channel);
	esb_set_nini_migration_result_cb(nini_channel_commit);
	k_sem_give(&channel_started);
}
