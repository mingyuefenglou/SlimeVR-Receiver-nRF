#include "nini_channel.h"

#include <errno.h>
#include <string.h>

void nini_channel_init(struct nini_channel *channel)
{
	*channel = (struct nini_channel){0};
}

bool nini_channel_is_active(const struct nini_channel *channel)
{
	return channel->state != NINI_CHANNEL_IDLE;
}

int nini_channel_begin(struct nini_channel *channel,
		       const struct nini_channel_request *request, int64_t now)
{
	if (!request || request->resolved_target > 100 || request->expected_home > 100
	    || (request->announce_mask >> 16) || (request->required_mask >> 16)
	    || (request->required_mask & ~request->announce_mask)) {
		return -EINVAL;
	}
	if (channel->state != NINI_CHANNEL_IDLE) {
		return -EBUSY;
	}
	if (request->origin == NINI_CHANNEL_AUTO && channel->latched_auto) {
		return -EBUSY;
	}
	channel->active = *request;
	channel->state = NINI_CHANNEL_ANNOUNCE;
	channel->last_result = NINI_CHANNEL_RESULT_NONE;
	channel->announced_at_ms = now;
	channel->committed_at_ms = 0;
	channel->recovered_at_ms = 0;
	channel->recovered_mask = 0;
	channel->cancel_requested = false;
	channel->postcheck_need_baseline = false;
	channel->postcheck_count = 0;
	channel->postcheck_sampled_ms = 0;
	return 0;
}

void nini_channel_radio_fault(struct nini_channel *channel)
{
	channel->state = NINI_CHANNEL_RADIO_FAULT;
	channel->last_result = NINI_CHANNEL_RESULT_RADIO_FAULT;
	channel->cancel_requested = false;
}

void nini_channel_on_commit(struct nini_channel *channel,
			    const struct nini_channel_commit *commit)
{
	if (!commit || channel->state == NINI_CHANNEL_IDLE
	    || channel->state == NINI_CHANNEL_RADIO_FAULT
	    || commit->generation != channel->active.generation
	    || commit->roster_revision != channel->active.roster_revision
	    || commit->kind != channel->active.kind
	    || commit->expected_home != channel->active.expected_home
	    || commit->resolved_target != channel->active.resolved_target) {
		return;
	}

	if (channel->cancel_requested || channel->state == NINI_CHANNEL_CANCELLING) {
		channel->state = NINI_CHANNEL_IDLE;
		channel->cancel_requested = false;
		if (commit->commit_errno) {
			channel->last_result = commit->kind == NINI_CHANNEL_FORWARD
				? NINI_CHANNEL_RESULT_CANCELLED
				: NINI_CHANNEL_RESULT_ROLLBACK_FAILED;
		} else {
			channel->last_result = commit->kind == NINI_CHANNEL_FORWARD
				? NINI_CHANNEL_RESULT_APPLIED_UNVERIFIED
				: NINI_CHANNEL_RESULT_ROLLBACK_UNVERIFIED;
		}
		channel->latched_auto = channel->active.origin == NINI_CHANNEL_AUTO;
		return;
	}

	if (commit->commit_errno) {
		if (commit->radio_fault) {
			nini_channel_radio_fault(channel);
		} else {
			channel->state = NINI_CHANNEL_IDLE;
			channel->last_result = commit->kind == NINI_CHANNEL_FORWARD
				? NINI_CHANNEL_RESULT_COMMIT_FAILED
				: NINI_CHANNEL_RESULT_ROLLBACK_FAILED;
			channel->latched_auto = channel->active.origin == NINI_CHANNEL_AUTO;
		}
		return;
	}

	if (channel->active.required_mask == 0) {
		channel->state = NINI_CHANNEL_IDLE;
		channel->last_result = channel->active.kind == NINI_CHANNEL_FORWARD
			? NINI_CHANNEL_RESULT_APPLIED_NO_PEERS
			: NINI_CHANNEL_RESULT_ROLLBACK_RECOVERED;
		return;
	}

	channel->state = channel->active.kind == NINI_CHANNEL_FORWARD
		? NINI_CHANNEL_RECOVER : NINI_CHANNEL_ROLLBACK_RECOVER;
	channel->last_result = NINI_CHANNEL_RESULT_APPLIED;
	channel->committed_at_ms = commit->committed_at_ms;
	channel->commit_reset_epoch = commit->reset_epoch;
	channel->commit_layout_epoch = commit->layout_epoch;
	channel->recovered_mask = 0;
	channel->postcheck_need_baseline = false;
	channel->postcheck_count = 0;
	channel->postcheck_sampled_ms = 0;
}

bool nini_channel_cancel(struct nini_channel *channel, int64_t now)
{
	(void)now;
	switch (channel->state) {
	case NINI_CHANNEL_ANNOUNCE:
	case NINI_CHANNEL_APPLY_WAIT:
	case NINI_CHANNEL_ROLLBACK_ANNOUNCE:
	case NINI_CHANNEL_ROLLBACK_APPLY:
	case NINI_CHANNEL_CANCELLING:
		channel->state = NINI_CHANNEL_CANCELLING;
		channel->cancel_requested = true;
		return true;
	case NINI_CHANNEL_RECOVER:
	case NINI_CHANNEL_POSTCHECK:
		channel->state = NINI_CHANNEL_IDLE;
		channel->cancel_requested = false;
		channel->last_result = NINI_CHANNEL_RESULT_APPLIED_UNVERIFIED;
		channel->latched_auto = channel->active.origin == NINI_CHANNEL_AUTO;
		return false;
	case NINI_CHANNEL_ROLLBACK_RECOVER:
		channel->state = NINI_CHANNEL_IDLE;
		channel->cancel_requested = false;
		channel->last_result = NINI_CHANNEL_RESULT_ROLLBACK_UNVERIFIED;
		channel->latched_auto = channel->active.origin == NINI_CHANNEL_AUTO;
		return false;
	default:
		return false;
	}
}

static enum nini_channel_action start_rollback(struct nini_channel *channel, int64_t now)
{
	struct nini_channel_request request = channel->active;

	request.generation++;
	request.kind = NINI_CHANNEL_ROLLBACK;
	request.encoded_target = request.old_encoded;
	request.expected_home = request.resolved_target;
	request.resolved_target = channel->active.expected_home;
	request.old_encoded = channel->active.encoded_target;
	channel->active = request;
	channel->state = NINI_CHANNEL_ROLLBACK_ANNOUNCE;
	channel->announced_at_ms = now;
	channel->cancel_requested = false;
	channel->committed_at_ms = 0;
	channel->recovered_mask = 0;
	return NINI_CHANNEL_ACTION_ROLLBACK;
}

static bool snapshot_ready_for_required(const struct nini_channel_snapshot *snapshot,
					uint32_t required_mask)
{
	return snapshot && snapshot->eligible && !snapshot->cap_pending
	       && (snapshot->active_mask & required_mask) == required_mask
	       && (snapshot->ready_mask & required_mask) == required_mask;
}

static bool postcheck_discontinuity(const struct nini_channel *channel,
				    const struct nini_channel_snapshot *snapshot)
{
	const struct nini_channel_snapshot *previous = &channel->postcheck_previous;
	if (snapshot->active_mask != previous->active_mask
	    || snapshot->reset_epoch != previous->reset_epoch
	    || snapshot->layout_epoch != previous->layout_epoch
	    || snapshot->cap_pending != previous->cap_pending
	    || snapshot->home != previous->home
	    || snapshot->eligible != previous->eligible) {
		return true;
	}
	for (uint8_t i = 0; i < 16; i++) {
		if (!(channel->active.required_mask & (1u << i))) {
			continue;
		}
		if (snapshot->received[i] < previous->received[i]
		    || snapshot->gaps[i] < previous->gaps[i]) {
			return true;
		}
	}
	return false;
}

static enum nini_channel_action postcheck_failed(struct nini_channel *channel, int64_t now,
						  enum nini_channel_result result)
{
	channel->last_result = result;
	channel->latched_auto = channel->active.origin == NINI_CHANNEL_AUTO;
	return start_rollback(channel, now);
}

static enum nini_channel_action postcheck_sample(struct nini_channel *channel,
						 const struct nini_channel_snapshot *snapshot,
						 int64_t now)
{
	if (channel->postcheck_need_baseline) {
		if (!snapshot_ready_for_required(snapshot, channel->active.required_mask)
		    || snapshot->home != channel->active.resolved_target
		    || snapshot->reset_epoch != channel->commit_reset_epoch
		    || snapshot->layout_epoch != channel->commit_layout_epoch) {
			return postcheck_failed(channel, now,
						NINI_CHANNEL_RESULT_POSTCHECK_INCONCLUSIVE);
		}
		channel->postcheck_baseline = *snapshot;
		channel->postcheck_previous = *snapshot;
		channel->postcheck_sampled_ms = now;
		channel->postcheck_need_baseline = false;
		return NINI_CHANNEL_ACTION_NONE;
	}
	int64_t elapsed = now - channel->postcheck_sampled_ms;
	if (elapsed < NINI_CHANNEL_POSTCHECK_JITTER_MS) {
		return NINI_CHANNEL_ACTION_NONE;
	}
	if (elapsed > NINI_CHANNEL_POSTCHECK_INTERVAL_MS + NINI_CHANNEL_POSTCHECK_JITTER_MS
	    || !snapshot_ready_for_required(snapshot, channel->active.required_mask)
	    || snapshot->home != channel->active.resolved_target
	    || snapshot->reset_epoch != channel->commit_reset_epoch
	    || snapshot->layout_epoch != channel->commit_layout_epoch
	    || postcheck_discontinuity(channel, snapshot)) {
		return postcheck_failed(channel, now,
					NINI_CHANNEL_RESULT_POSTCHECK_INCONCLUSIVE);
	}

	struct nini_channel_postcheck_interval interval = {.elapsed = elapsed};
	for (uint8_t i = 0; i < 16; i++) {
		uint32_t bit = 1u << i;
		if (!(channel->active.required_mask & bit)) {
			continue;
		}
		uint32_t received = snapshot->received[i] - channel->postcheck_previous.received[i];
		uint32_t gaps = snapshot->gaps[i] - channel->postcheck_previous.gaps[i];
		interval.received += received;
		interval.gaps += gaps;
		if (received) {
			interval.contributors |= bit;
		}
	}
	unsigned index = channel->postcheck_count < 10 ? channel->postcheck_count : 9;
	channel->intervals[index] = interval;
	if (channel->postcheck_count < 10) {
		channel->postcheck_count++;
	}
	channel->postcheck_previous = *snapshot;
	channel->postcheck_sampled_ms = now;
	if (channel->postcheck_count < 10) {
		return NINI_CHANNEL_ACTION_NONE;
	}

	uint64_t received = 0;
	uint64_t gaps = 0;
	uint32_t contributors = 0;
	int64_t total_elapsed = 0;
	for (unsigned i = 0; i < 10; i++) {
		received += channel->intervals[i].received;
		gaps += channel->intervals[i].gaps;
		contributors |= channel->intervals[i].contributors;
		total_elapsed += channel->intervals[i].elapsed;
	}
	if (total_elapsed < 9500 || total_elapsed > 10500
	    || received + gaps < NINI_CHANNEL_POSTCHECK_MIN_FRAMES
	    || contributors != channel->active.required_mask) {
		return postcheck_failed(channel, now,
					NINI_CHANNEL_RESULT_POSTCHECK_INCONCLUSIVE);
	}
	if (gaps * 100 > (received + gaps) * NINI_CHANNEL_POSTCHECK_MAX_LOSS_PCT) {
		return postcheck_failed(channel, now,
					NINI_CHANNEL_RESULT_POSTCHECK_FAILED);
	}
	channel->state = NINI_CHANNEL_IDLE;
	channel->last_result = NINI_CHANNEL_RESULT_POSTCHECK_PASSED;
	return NINI_CHANNEL_ACTION_NONE;
}

void nini_channel_admission_failed(struct nini_channel *channel, uint32_t generation)
{
	if (channel->active.generation != generation
	    || (channel->state != NINI_CHANNEL_ANNOUNCE
		&& channel->state != NINI_CHANNEL_ROLLBACK_ANNOUNCE
		&& channel->state != NINI_CHANNEL_CANCELLING)) {
		return;
	}
	bool rollback = channel->active.kind == NINI_CHANNEL_ROLLBACK;
	channel->state = NINI_CHANNEL_IDLE;
	channel->cancel_requested = false;
	channel->last_result = rollback ? NINI_CHANNEL_RESULT_ROLLBACK_FAILED
					: NINI_CHANNEL_RESULT_NONE;
	channel->latched_auto = rollback && channel->active.origin == NINI_CHANNEL_AUTO;
}

enum nini_channel_action nini_channel_tick(struct nini_channel *channel,
					   const struct nini_channel_snapshot *snapshot,
					   int64_t now)
{
	switch (channel->state) {
	case NINI_CHANNEL_ANNOUNCE:
		if (now - channel->announced_at_ms >= NINI_CHANNEL_ANNOUNCE_MS) {
			channel->state = NINI_CHANNEL_APPLY_WAIT;
			return NINI_CHANNEL_ACTION_APPLY_WAIT;
		}
		return NINI_CHANNEL_ACTION_NONE;
	case NINI_CHANNEL_ROLLBACK_ANNOUNCE:
		if (now - channel->announced_at_ms >= NINI_CHANNEL_ANNOUNCE_MS) {
			channel->state = NINI_CHANNEL_ROLLBACK_APPLY;
			return NINI_CHANNEL_ACTION_APPLY_WAIT;
		}
		return NINI_CHANNEL_ACTION_NONE;
	case NINI_CHANNEL_RECOVER:
	case NINI_CHANNEL_ROLLBACK_RECOVER: {
		if (!snapshot) {
			return NINI_CHANNEL_ACTION_NONE;
		}
		if (snapshot->home != channel->active.resolved_target) {
			nini_channel_radio_fault(channel);
			return NINI_CHANNEL_ACTION_NONE;
		}
		if (snapshot->eligible && !snapshot->cap_pending
		    && snapshot->reset_epoch == channel->commit_reset_epoch
		    && snapshot->layout_epoch == channel->commit_layout_epoch) {
			channel->recovered_mask |= snapshot->ready_mask & channel->active.required_mask;
		}
		if ((channel->recovered_mask & channel->active.required_mask)
		    == channel->active.required_mask) {
			if (channel->active.kind == NINI_CHANNEL_ROLLBACK) {
				channel->state = NINI_CHANNEL_IDLE;
				channel->last_result = NINI_CHANNEL_RESULT_ROLLBACK_RECOVERED;
				return NINI_CHANNEL_ACTION_NONE;
			}
			channel->state = NINI_CHANNEL_POSTCHECK;
			channel->recovered_at_ms = now;
			channel->last_result = NINI_CHANNEL_RESULT_RECOVERED;
			channel->postcheck_need_baseline = true;
			channel->postcheck_count = 0;
			channel->postcheck_sampled_ms = now;
			return NINI_CHANNEL_ACTION_REBASE;
		}
		if (now - channel->committed_at_ms >= NINI_CHANNEL_RECOVER_MS) {
			if (channel->active.kind == NINI_CHANNEL_ROLLBACK) {
				nini_channel_radio_fault(channel);
				return NINI_CHANNEL_ACTION_NONE;
			}
			channel->last_result = NINI_CHANNEL_RESULT_RECOVERY_TIMEOUT;
			channel->latched_auto = channel->active.origin == NINI_CHANNEL_AUTO;
			return start_rollback(channel, now);
		}
		return NINI_CHANNEL_ACTION_NONE;
	}
	case NINI_CHANNEL_POSTCHECK:
		return postcheck_sample(channel, snapshot, now);
	default:
		return NINI_CHANNEL_ACTION_NONE;
	}
}

const char *nini_channel_state_name(enum nini_channel_state state)
{
	static const char *const names[] = {
		"IDLE", "ANNOUNCE", "APPLY_WAIT", "RECOVER", "POSTCHECK",
		"ROLLBACK_ANNOUNCE", "ROLLBACK_APPLY", "ROLLBACK_RECOVER",
		"CANCELLING", "RADIO_FAULT",
	};
	return state <= NINI_CHANNEL_RADIO_FAULT ? names[state] : "UNKNOWN";
}

const char *nini_channel_result_name(enum nini_channel_result result)
{
	switch (result) {
	case NINI_CHANNEL_RESULT_NONE: return "NONE";
	case NINI_CHANNEL_RESULT_APPLIED: return "APPLIED";
	case NINI_CHANNEL_RESULT_APPLIED_NO_PEERS: return "APPLIED_NO_PEERS";
	case NINI_CHANNEL_RESULT_RECOVERED: return "RECOVERED";
	case NINI_CHANNEL_RESULT_POSTCHECK_PASSED: return "POSTCHECK_PASSED";
	case NINI_CHANNEL_RESULT_POSTCHECK_FAILED: return "POSTCHECK_FAILED";
	case NINI_CHANNEL_RESULT_POSTCHECK_INCONCLUSIVE: return "POSTCHECK_INCONCLUSIVE";
	case NINI_CHANNEL_RESULT_RECOVERY_TIMEOUT: return "RECOVERY_TIMEOUT";
	case NINI_CHANNEL_RESULT_ROLLBACK_RECOVERED: return "ROLLBACK_RECOVERED";
	case NINI_CHANNEL_RESULT_CANCELLED: return "CANCELLED";
	case NINI_CHANNEL_RESULT_APPLIED_UNVERIFIED: return "APPLIED_UNVERIFIED";
	case NINI_CHANNEL_RESULT_ROLLBACK_UNVERIFIED: return "ROLLBACK_UNVERIFIED";
	case NINI_CHANNEL_RESULT_COMMIT_FAILED: return "COMMIT_FAILED";
	case NINI_CHANNEL_RESULT_ROLLBACK_FAILED: return "ROLLBACK_FAILED";
	case NINI_CHANNEL_RESULT_RADIO_FAULT: return "RADIO_FAULT";
	default: return "UNKNOWN";
	}
}
