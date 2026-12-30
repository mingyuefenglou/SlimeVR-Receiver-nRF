#include "nini_channel.h"

#include <errno.h>
#include <string.h>

static uint32_t next_generation(uint32_t generation)
{
	generation++;
	return generation ? generation : 1U;
}

static void set_state(struct nini_channel *channel, enum nini_channel_state state,
		      int64_t now)
{
	channel->state = state;
	channel->state_since_ms = now;
}

static void reset_postcheck_accumulators(struct nini_channel *channel)
{
	channel->postcheck_need_baseline = false;
	channel->postcheck_count = 0;
	channel->postcheck_sampled_ms = 0;
	channel->postcheck_last_tick_ms = 0;
	channel->postcheck_invalid_ms = 0;
	channel->pc_received_total = 0;
	channel->pc_gaps_total = 0;
	memset(channel->postcheck_hits, 0, sizeof(channel->postcheck_hits));
	memset(&channel->postcheck_previous, 0, sizeof(channel->postcheck_previous));
}

static uint8_t rollback_home_hint(const struct nini_channel *channel)
{
	return channel->last_observed_home <= 100 ? channel->last_observed_home
						  : channel->active.resolved_target;
}

void nini_channel_init(struct nini_channel *channel)
{
	*channel = (struct nini_channel){0};
}

bool nini_channel_is_active(const struct nini_channel *channel)
{
	return channel->state != NINI_CHANNEL_IDLE
		&& channel->state != NINI_CHANNEL_RADIO_FAULT;
}

int nini_channel_begin(struct nini_channel *channel,
		       const struct nini_channel_request *request, int64_t now)
{
	if (!request || (request->required_mask >> 16)
	    || request->resolved_target > 100 || request->expected_home > 100
	    || request->default_home > 100 || request->kind > NINI_CHANNEL_ROLLBACK
	    || request->origin > NINI_CHANNEL_AUTO) {
		return -EINVAL;
	}
	const struct nini_channel_quad quad = {
		.command = request->command,
		.encoded_target = request->encoded_target,
		.wire_channel = request->wire_channel,
		.resolved_target = request->resolved_target,
	};
	if (!nini_quad_valid(&quad, request->default_home)) {
		return -EINVAL;
	}
	if (channel->state != NINI_CHANNEL_IDLE
	    && channel->state != NINI_CHANNEL_RADIO_FAULT) {
		return -EBUSY;
	}
	if (request->origin == NINI_CHANNEL_AUTO && channel->latched_auto) {
		return -EBUSY;
	}
	if (request->origin == NINI_CHANNEL_TEST && request->required_mask == 0) {
		return -EINVAL;
	}
	channel->active = *request;
	set_state(channel, NINI_CHANNEL_ANNOUNCE, now);
	channel->announced_at_ms = now;
	channel->last_result = NINI_CHANNEL_RESULT_NONE;
	channel->root_result = NINI_CHANNEL_RESULT_NONE;
	channel->cancel_origin = NINI_CHANNEL_CANCEL_NONE;
	channel->esb_registered = false;
	channel->watchdog_timeout_active = false;
	channel->committed_at_ms = 0;
	channel->recovered_at_ms = 0;
	channel->recovered_mask = 0;
	channel->cancel_requested = false;
	channel->commit_roster_revision = request->roster_revision;
	channel->commit_reset_epoch = 0;
	channel->commit_layout_epoch = 0;
	channel->last_observed_home = 0xFF;
	channel->rollback_retry_ms = 0;
	channel->rollback_first_attempt_ms = 0;
	channel->rollback_start_attempts = 0;
	reset_postcheck_accumulators(channel);
	return 0;
}

void nini_channel_esb_registered(struct nini_channel *channel, uint32_t generation,
				 int64_t now)
{
	if (channel->active.generation != generation || channel->esb_registered) {
		return;
	}
	if (channel->state == NINI_CHANNEL_ANNOUNCE
	    || channel->state == NINI_CHANNEL_ROLLBACK_ANNOUNCE) {
		channel->esb_registered = true;
		channel->announced_at_ms = now;
		channel->state_since_ms = now;
	} else if (channel->state == NINI_CHANNEL_CANCELLING) {
		/* 锁外登记窗口内收到 off：只补记登记，供补偿 cancel；不刷新宽限起点 */
		channel->esb_registered = true;
	}
}

void nini_channel_radio_fault(struct nini_channel *channel)
{
	channel->state = NINI_CHANNEL_RADIO_FAULT;
	channel->last_result = NINI_CHANNEL_RESULT_RADIO_FAULT;
	if (channel->root_result == NINI_CHANNEL_RESULT_NONE) {
		channel->root_result = NINI_CHANNEL_RESULT_RADIO_FAULT;
	}
	channel->cancel_requested = false;
	channel->esb_registered = false;
	channel->watchdog_timeout_active = false;
}

static enum nini_channel_action start_rollback(struct nini_channel *channel, int64_t now,
					       uint8_t expected_home_hint)
{
	uint8_t old_stored = channel->active.old_stored;
	uint8_t default_home = channel->active.default_home;
	uint32_t required_mask = channel->active.required_mask;
	uint8_t origin = channel->active.origin;
	uint32_t generation = next_generation(channel->active.generation);
	uint8_t forward_target = channel->active.resolved_target;
	const struct nini_channel_quad quad = nini_quad_from_stored(old_stored, default_home);

	struct nini_channel_request rollback = {
		.generation = generation,
		.roster_revision = 0,
		.required_mask = required_mask,
		.command = quad.command,
		.encoded_target = quad.encoded_target,
		.wire_channel = quad.wire_channel,
		.expected_home = expected_home_hint <= 100 ? expected_home_hint
							   : forward_target,
		.resolved_target = quad.resolved_target,
		.old_stored = old_stored,
		.default_home = default_home,
		.kind = NINI_CHANNEL_ROLLBACK,
		.origin = origin,
	};
	channel->active = rollback;
	set_state(channel, NINI_CHANNEL_ROLLBACK_ANNOUNCE, now);
	channel->announced_at_ms = now;
	channel->esb_registered = false;
	channel->cancel_requested = false;
	channel->watchdog_timeout_active = false;
	channel->committed_at_ms = 0;
	channel->recovered_mask = 0;
	channel->rollback_retry_ms = now;
	channel->rollback_first_attempt_ms = now;
	channel->rollback_start_attempts = 0;
	return NINI_CHANNEL_ACTION_ROLLBACK;
}

bool nini_channel_on_commit(struct nini_channel *channel,
			    const struct nini_channel_commit *commit, int64_t now_ms)
{
	if (!commit || channel->state == NINI_CHANNEL_RADIO_FAULT) {
		return false;
	}
	if (commit->generation != channel->active.generation
	    || commit->kind != channel->active.kind) {
		return false;
	}
	if (channel->state == NINI_CHANNEL_IDLE) {
		/* 唯一例外：超时回 IDLE 后物理已真切成功的迟到同代 commit 仍须监管。 */
		if (commit->outcome != NINI_CHANNEL_ESB_COMMIT
		    || commit->commit_errno != 0) {
			return false;
		}
	}
	const enum nini_channel_kind kind = channel->active.kind;

	if (commit->outcome != NINI_CHANNEL_ESB_COMMIT) {
		/* 分支 1：apply 之前被取消/中止，射频未移动 */
		if (channel->cancel_origin == NINI_CHANNEL_CANCEL_NONE) {
			if (commit->outcome == NINI_CHANNEL_ESB_ABORT_ROSTER) {
				channel->cancel_origin = NINI_CHANNEL_CANCEL_ROSTER;
			} else if (commit->outcome == NINI_CHANNEL_ESB_CANCEL_USER) {
				channel->cancel_origin = NINI_CHANNEL_CANCEL_USER_OFF;
			}
		}
		channel->esb_registered = false;
		const bool watchdog = channel->watchdog_timeout_active;
		channel->cancel_requested = false;
		channel->watchdog_timeout_active = false;
		set_state(channel, NINI_CHANNEL_IDLE, now_ms);
		if (watchdog) {
			if (kind == NINI_CHANNEL_FORWARD) {
				channel->last_result = NINI_CHANNEL_RESULT_COMMIT_TIMEOUT;
				if (channel->root_result == NINI_CHANNEL_RESULT_NONE) {
					channel->root_result = NINI_CHANNEL_RESULT_COMMIT_TIMEOUT;
				}
			} else {
				channel->last_result = NINI_CHANNEL_RESULT_ROLLBACK_FAILED;
				if (channel->root_result == NINI_CHANNEL_RESULT_NONE) {
					channel->root_result = NINI_CHANNEL_RESULT_ROLLBACK_FAILED;
				}
			}
			if (channel->active.origin == NINI_CHANNEL_AUTO) {
				channel->latched_auto = true;
			}
		} else {
			channel->last_result = NINI_CHANNEL_RESULT_CANCELLED;
		}
		return true;
	}

	if (commit->commit_errno != 0) {
		/* 分支 2：apply 执行失败 */
		channel->last_observed_home = commit->actual_home;
		channel->esb_registered = false;
		channel->cancel_requested = false;
		channel->watchdog_timeout_active = false;
		if (commit->radio_fault) {
			nini_channel_radio_fault(channel);
			return true;
		}
		set_state(channel, NINI_CHANNEL_IDLE, now_ms);
		channel->last_result = kind == NINI_CHANNEL_FORWARD
			? NINI_CHANNEL_RESULT_COMMIT_FAILED
			: NINI_CHANNEL_RESULT_ROLLBACK_FAILED;
		if (channel->active.origin == NINI_CHANNEL_AUTO) {
			channel->latched_auto = true;
		}
		return true;
	}

	/* 分支 3：物理 commit 成功 */
	channel->last_observed_home = commit->actual_home;
	channel->esb_registered = false;
	if (commit->actual_home != channel->active.resolved_target) {
		if (kind == NINI_CHANNEL_FORWARD) {
			if (channel->root_result == NINI_CHANNEL_RESULT_NONE) {
				channel->root_result = NINI_CHANNEL_RESULT_COMMIT_HOME_MISMATCH;
			}
			channel->last_result = channel->root_result;
			channel->cancel_requested = false;
			channel->watchdog_timeout_active = false;
			(void)start_rollback(channel, now_ms, commit->actual_home);
			return true;
		}
		channel->cancel_requested = false;
		channel->watchdog_timeout_active = false;
		set_state(channel, NINI_CHANNEL_IDLE, now_ms);
		channel->last_result = NINI_CHANNEL_RESULT_ROLLBACK_FAILED;
		if (channel->root_result == NINI_CHANNEL_RESULT_NONE) {
			channel->root_result = NINI_CHANNEL_RESULT_ROLLBACK_FAILED;
		}
		return true;
	}

	const bool watchdog_late = channel->watchdog_timeout_active;
	if (watchdog_late) {
		/* 看门狗取消窗口内物理 commit 迟到成功：RF 已真切过去，继续监管。 */
		channel->watchdog_timeout_active = false;
		channel->cancel_requested = false;
	} else if (channel->cancel_requested || channel->state == NINI_CHANNEL_CANCELLING) {
		if (channel->cancel_origin == NINI_CHANNEL_CANCEL_NONE) {
			channel->cancel_origin = NINI_CHANNEL_CANCEL_USER_OFF;
		}
		channel->cancel_requested = false;
		channel->watchdog_timeout_active = false;
		set_state(channel, NINI_CHANNEL_IDLE, now_ms);
		channel->last_result = kind == NINI_CHANNEL_FORWARD
			? NINI_CHANNEL_RESULT_APPLIED_UNVERIFIED
			: NINI_CHANNEL_RESULT_ROLLBACK_UNVERIFIED;
		if (channel->active.origin == NINI_CHANNEL_AUTO) {
			channel->latched_auto = true;
		}
		return true;
	}

	channel->committed_at_ms = commit->committed_at_ms > 0 ? commit->committed_at_ms
							       : now_ms;
	channel->commit_roster_revision = commit->roster_revision;
	channel->commit_reset_epoch = commit->reset_epoch;
	channel->commit_layout_epoch = commit->layout_epoch;
	channel->recovered_mask = 0;
	channel->cancel_requested = false;
	channel->watchdog_timeout_active = false;
	reset_postcheck_accumulators(channel);

	if (channel->active.required_mask == 0) {
		set_state(channel, NINI_CHANNEL_IDLE, now_ms);
		channel->last_result = kind == NINI_CHANNEL_FORWARD
			? NINI_CHANNEL_RESULT_APPLIED_NO_PEERS
			: NINI_CHANNEL_RESULT_ROLLBACK_RECOVERED;
		return true;
	}
	set_state(channel, kind == NINI_CHANNEL_FORWARD
		  ? NINI_CHANNEL_RECOVER : NINI_CHANNEL_ROLLBACK_RECOVER, now_ms);
	if (kind == NINI_CHANNEL_FORWARD) {
		channel->last_result = NINI_CHANNEL_RESULT_APPLIED;
	} else {
		channel->last_result = channel->root_result != NINI_CHANNEL_RESULT_NONE
			? channel->root_result : NINI_CHANNEL_RESULT_APPLIED;
	}
	return true;
}

bool nini_channel_cancel_ex(struct nini_channel *channel, int64_t now, uint8_t origin)
{
	if (channel->state == NINI_CHANNEL_IDLE) {
		return false;
	}
	if (channel->cancel_origin == NINI_CHANNEL_CANCEL_NONE
	    && origin != NINI_CHANNEL_CANCEL_NONE) {
		channel->cancel_origin = origin;
	}
	switch (channel->state) {
	case NINI_CHANNEL_ANNOUNCE:
	case NINI_CHANNEL_ROLLBACK_ANNOUNCE:
		channel->cancel_requested = true;
		set_state(channel, NINI_CHANNEL_CANCELLING, now);
		return channel->esb_registered;
	case NINI_CHANNEL_APPLY_WAIT:
	case NINI_CHANNEL_ROLLBACK_APPLY:
		channel->cancel_requested = true;
		set_state(channel, NINI_CHANNEL_CANCELLING, now);
		return channel->esb_registered;
	case NINI_CHANNEL_CANCELLING:
		channel->cancel_requested = true;
		/* 重复 off 不刷新 state_since_ms，防无限续宽限 */
		return channel->esb_registered;
	case NINI_CHANNEL_RECOVER:
	case NINI_CHANNEL_POSTCHECK:
		set_state(channel, NINI_CHANNEL_IDLE, now);
		channel->cancel_requested = false;
		channel->esb_registered = false;
		channel->last_result = NINI_CHANNEL_RESULT_APPLIED_UNVERIFIED;
		if (channel->active.origin == NINI_CHANNEL_AUTO) {
			channel->latched_auto = true;
		}
		return false;
	case NINI_CHANNEL_ROLLBACK_RECOVER:
		set_state(channel, NINI_CHANNEL_IDLE, now);
		channel->cancel_requested = false;
		channel->esb_registered = false;
		channel->last_result = NINI_CHANNEL_RESULT_ROLLBACK_UNVERIFIED;
		if (channel->active.origin == NINI_CHANNEL_AUTO) {
			channel->latched_auto = true;
		}
		return false;
	case NINI_CHANNEL_RADIO_FAULT:
		/* 软件态随时可清；若硬件 esb_radio_fault 仍真，后续由 ESB 返回 -EIO */
		set_state(channel, NINI_CHANNEL_IDLE, now);
		channel->last_result = NINI_CHANNEL_RESULT_CANCELLED;
		channel->cancel_requested = false;
		channel->esb_registered = false;
		channel->watchdog_timeout_active = false;
		return false;
	default:
		return false;
	}
}

bool nini_channel_cancel(struct nini_channel *channel, int64_t now)
{
	return nini_channel_cancel_ex(channel, now, NINI_CHANNEL_CANCEL_USER_OFF);
}

void nini_channel_admission_failed(struct nini_channel *channel, uint32_t generation)
{
	if (channel->active.generation != generation) {
		return;
	}
	if (channel->active.kind == NINI_CHANNEL_ROLLBACK) {
		/* 回滚登记失败由纯 tick 200ms 重试驱动，不走 admission_failed。 */
		return;
	}
	if (channel->state != NINI_CHANNEL_ANNOUNCE
	    && !(channel->state == NINI_CHANNEL_CANCELLING && channel->cancel_requested)) {
		return;
	}
	if (channel->cancel_requested) {
		channel->last_result = NINI_CHANNEL_RESULT_CANCELLED;
	} else {
		channel->last_result = NINI_CHANNEL_RESULT_ADMISSION_REJECTED;
	}
	channel->cancel_requested = false;
	channel->esb_registered = false;
	channel->state = NINI_CHANNEL_IDLE;
}

static enum nini_channel_action postcheck_failed(struct nini_channel *channel, int64_t now,
						 enum nini_channel_result result)
{
	if (channel->root_result == NINI_CHANNEL_RESULT_NONE) {
		channel->root_result = result;
	}
	channel->last_result = channel->root_result;
	if (channel->active.origin == NINI_CHANNEL_AUTO) {
		channel->latched_auto = true;
	}
	return start_rollback(channel, now, rollback_home_hint(channel));
}

static enum nini_channel_action postcheck_sample(struct nini_channel *channel,
						 const struct nini_channel_snapshot *snapshot,
						 int64_t now)
{
	int64_t dt = now - channel->postcheck_last_tick_ms;
	if (dt < 0) {
		dt = 0;
	}
	channel->postcheck_last_tick_ms = now;

	if (now - channel->recovered_at_ms > NINI_CHANNEL_POSTCHECK_WALL_MS) {
		return postcheck_failed(channel, now,
					NINI_CHANNEL_RESULT_POSTCHECK_INCONCLUSIVE);
	}
	if (!snapshot) {
		channel->postcheck_invalid_ms += dt;
		if (channel->postcheck_invalid_ms
		    > NINI_CHANNEL_POSTCHECK_MAX_INVALID_MS) {
			return postcheck_failed(channel, now,
						NINI_CHANNEL_RESULT_POSTCHECK_INCONCLUSIVE);
		}
		channel->postcheck_need_baseline = true;
		return NINI_CHANNEL_ACTION_NONE;
	}
	if (snapshot->home != channel->active.resolved_target) {
		if (channel->root_result == NINI_CHANNEL_RESULT_NONE) {
			channel->root_result = NINI_CHANNEL_RESULT_HOME_CHANGED_ABORT;
		}
		channel->last_result = NINI_CHANNEL_RESULT_HOME_CHANGED_ABORT;
		if (channel->cancel_origin == NINI_CHANNEL_CANCEL_NONE) {
			channel->cancel_origin = NINI_CHANNEL_CANCEL_HOME_CHANGED;
		}
		channel->cancel_requested = false;
		set_state(channel, NINI_CHANNEL_IDLE, now);
		return NINI_CHANNEL_ACTION_NONE;
	}

	const bool clean = !snapshot->cap_pending
		&& (snapshot->ready_mask & channel->active.required_mask)
			   == channel->active.required_mask;
	bool counters_back = false;
	for (uint8_t i = 0; i < 16; i++) {
		if (!(channel->active.required_mask & (1u << i))) {
			continue;
		}
		if (snapshot->received[i] < channel->postcheck_previous.received[i]
		    || snapshot->gaps[i] < channel->postcheck_previous.gaps[i]) {
			counters_back = true;
			break;
		}
	}
	if (!clean || counters_back) {
		channel->postcheck_invalid_ms += dt;
		if (channel->postcheck_invalid_ms
		    > NINI_CHANNEL_POSTCHECK_MAX_INVALID_MS) {
			return postcheck_failed(channel, now,
						NINI_CHANNEL_RESULT_POSTCHECK_INCONCLUSIVE);
		}
		channel->postcheck_need_baseline = true;
		return NINI_CHANNEL_ACTION_NONE;
	}
	/* 布局发布/重置 epoch 变化或需要重锚：更新基线 epoch 并 REBASE，不丢已攒
	 * 有效区间、不计入 invalid_ms（否则 epoch 变化会永久挡住基线分支）。 */
	const bool epoch_changed = snapshot->reset_epoch != channel->commit_reset_epoch
		|| snapshot->layout_epoch != channel->commit_layout_epoch;
	if (channel->postcheck_need_baseline || epoch_changed) {
		channel->postcheck_previous = *snapshot;
		channel->commit_reset_epoch = snapshot->reset_epoch;
		channel->commit_layout_epoch = snapshot->layout_epoch;
		channel->postcheck_sampled_ms = now;
		channel->postcheck_need_baseline = false;
		return NINI_CHANNEL_ACTION_REBASE;
	}
	const int64_t elapsed = now - channel->postcheck_sampled_ms;
	if (elapsed < NINI_CHANNEL_POSTCHECK_SAMPLE_MIN_MS) {
		return NINI_CHANNEL_ACTION_NONE;
	}
	if (elapsed > NINI_CHANNEL_POSTCHECK_SAMPLE_MAX_MS) {
		channel->postcheck_invalid_ms += elapsed;
		if (channel->postcheck_invalid_ms
		    > NINI_CHANNEL_POSTCHECK_MAX_INVALID_MS) {
			return postcheck_failed(channel, now,
						NINI_CHANNEL_RESULT_POSTCHECK_INCONCLUSIVE);
		}
		channel->postcheck_previous = *snapshot;
		channel->postcheck_sampled_ms = now;
		channel->postcheck_need_baseline = true;
		return NINI_CHANNEL_ACTION_NONE;
	}

	for (uint8_t i = 0; i < 16; i++) {
		const uint32_t bit = 1u << i;
		if (!(channel->active.required_mask & bit)) {
			continue;
		}
		const uint32_t r_delta =
			snapshot->received[i] - channel->postcheck_previous.received[i];
		const uint32_t g_delta =
			snapshot->gaps[i] - channel->postcheck_previous.gaps[i];
		channel->pc_received_total += r_delta;
		channel->pc_gaps_total += g_delta;
		if (r_delta > 0 && channel->postcheck_hits[i] < UINT16_MAX) {
			channel->postcheck_hits[i]++;
		}
	}
	if (channel->postcheck_count < 10) {
		channel->postcheck_count++;
	}
	channel->postcheck_previous = *snapshot;
	channel->postcheck_sampled_ms = now;
	if (channel->postcheck_count < 10) {
		return NINI_CHANNEL_ACTION_NONE;
	}

	const uint32_t total = channel->pc_received_total + channel->pc_gaps_total;
	bool enough_hits = true;
	for (uint8_t i = 0; i < 16; i++) {
		if ((channel->active.required_mask & (1u << i))
		    && channel->postcheck_hits[i] < NINI_CHANNEL_POSTCHECK_HITS_REQUIRED) {
			enough_hits = false;
			break;
		}
	}
	if (total < NINI_CHANNEL_POSTCHECK_MIN_FRAMES || !enough_hits) {
		return postcheck_failed(channel, now,
					NINI_CHANNEL_RESULT_POSTCHECK_INCONCLUSIVE);
	}
	if ((uint64_t)channel->pc_gaps_total * 100ULL
	    > (uint64_t)total * NINI_CHANNEL_POSTCHECK_MAX_LOSS_PCT) {
		return postcheck_failed(channel, now,
					NINI_CHANNEL_RESULT_POSTCHECK_FAILED);
	}
	set_state(channel, NINI_CHANNEL_IDLE, now);
	channel->last_result = NINI_CHANNEL_RESULT_POSTCHECK_PASSED;
	return NINI_CHANNEL_ACTION_NONE;
}

enum nini_channel_action nini_channel_tick(struct nini_channel *channel,
					   const struct nini_channel_snapshot *snapshot,
					   int64_t now)
{
	struct nini_channel *c = channel;
	if (snapshot) {
		c->last_observed_home = snapshot->home;
		if (snapshot->radio_fault) {
			nini_channel_radio_fault(c);
			return NINI_CHANNEL_ACTION_NONE;
		}
	}
	if (c->state == NINI_CHANNEL_RECOVER || c->state == NINI_CHANNEL_ROLLBACK_RECOVER) {
		if (snapshot && snapshot->home != c->active.resolved_target) {
			const bool rollback = c->state == NINI_CHANNEL_ROLLBACK_RECOVER;
			c->last_result = rollback ? NINI_CHANNEL_RESULT_ROLLBACK_UNVERIFIED
						  : NINI_CHANNEL_RESULT_HOME_CHANGED_ABORT;
			if (c->root_result == NINI_CHANNEL_RESULT_NONE) {
				c->root_result = c->last_result;
			}
			if (c->cancel_origin == NINI_CHANNEL_CANCEL_NONE) {
				c->cancel_origin = NINI_CHANNEL_CANCEL_HOME_CHANGED;
			}
			c->cancel_requested = false;
			set_state(c, NINI_CHANNEL_IDLE, now);
			return NINI_CHANNEL_ACTION_NONE;
		}
	}
	if ((c->state == NINI_CHANNEL_RECOVER || c->state == NINI_CHANNEL_POSTCHECK)
	    && snapshot && snapshot->roster_revision != c->commit_roster_revision) {
		if (c->cancel_origin == NINI_CHANNEL_CANCEL_NONE) {
			c->cancel_origin = NINI_CHANNEL_CANCEL_ROSTER;
		}
		c->cancel_requested = false;
		set_state(c, NINI_CHANNEL_IDLE, now);
		c->last_result = NINI_CHANNEL_RESULT_CANCELLED;
		return NINI_CHANNEL_ACTION_NONE;
	}

	switch (c->state) {
	case NINI_CHANNEL_ANNOUNCE:
		if (!c->esb_registered) {
			if (now - c->state_since_ms >= NINI_CHANNEL_UNREGISTERED_GUARD_MS) {
				c->last_result = NINI_CHANNEL_RESULT_ADMISSION_REJECTED;
				set_state(c, NINI_CHANNEL_IDLE, now);
			}
			return NINI_CHANNEL_ACTION_NONE;
		}
		if (now - c->announced_at_ms >= NINI_CHANNEL_ANNOUNCE_MS) {
			set_state(c, NINI_CHANNEL_APPLY_WAIT, now);
			return NINI_CHANNEL_ACTION_APPLY_WAIT;
		}
		return NINI_CHANNEL_ACTION_NONE;
	case NINI_CHANNEL_ROLLBACK_ANNOUNCE:
		if (!c->esb_registered) {
			if (now - c->rollback_first_attempt_ms
			    >= NINI_CHANNEL_ROLLBACK_START_BUDGET_MS) {
				if (c->root_result == NINI_CHANNEL_RESULT_NONE) {
					c->root_result = NINI_CHANNEL_RESULT_ROLLBACK_FAILED;
				}
				c->last_result = NINI_CHANNEL_RESULT_ROLLBACK_FAILED;
				set_state(c, NINI_CHANNEL_IDLE, now);
				return NINI_CHANNEL_ACTION_NONE;
			}
			if (now >= c->rollback_retry_ms) {
				c->rollback_retry_ms = now + NINI_CHANNEL_ROLLBACK_RETRY_MS;
				if (c->rollback_start_attempts < UINT8_MAX) {
					c->rollback_start_attempts++;
				}
				return NINI_CHANNEL_ACTION_ROLLBACK;
			}
			return NINI_CHANNEL_ACTION_NONE;
		}
		if (now - c->announced_at_ms >= NINI_CHANNEL_ANNOUNCE_MS) {
			set_state(c, NINI_CHANNEL_ROLLBACK_APPLY, now);
			return NINI_CHANNEL_ACTION_APPLY_WAIT;
		}
		return NINI_CHANNEL_ACTION_NONE;
	case NINI_CHANNEL_APPLY_WAIT:
	case NINI_CHANNEL_ROLLBACK_APPLY:
		if (now - c->state_since_ms >= NINI_CHANNEL_APPLY_WATCHDOG_MS) {
			c->cancel_requested = true;
			c->watchdog_timeout_active = true;
			if (c->cancel_origin == NINI_CHANNEL_CANCEL_NONE) {
				c->cancel_origin = NINI_CHANNEL_CANCEL_WATCHDOG;
			}
			set_state(c, NINI_CHANNEL_CANCELLING, now);
			return NINI_CHANNEL_ACTION_CANCEL_ESB;
		}
		return NINI_CHANNEL_ACTION_NONE;
	case NINI_CHANNEL_CANCELLING:
		if (now - c->state_since_ms >= NINI_CHANNEL_CANCEL_GRACE_MS) {
			const bool watchdog = c->watchdog_timeout_active;
			const bool forward = c->active.kind == NINI_CHANNEL_FORWARD;
			c->esb_registered = false;
			c->cancel_requested = false;
			c->watchdog_timeout_active = false;
			set_state(c, NINI_CHANNEL_IDLE, now);
			if (watchdog) {
				c->last_result = forward ? NINI_CHANNEL_RESULT_COMMIT_TIMEOUT
							 : NINI_CHANNEL_RESULT_ROLLBACK_FAILED;
				if (c->root_result == NINI_CHANNEL_RESULT_NONE) {
					c->root_result = c->last_result;
				}
				if (c->active.origin == NINI_CHANNEL_AUTO) {
					c->latched_auto = true;
				}
			} else {
				c->last_result = NINI_CHANNEL_RESULT_CANCELLED;
			}
		}
		return NINI_CHANNEL_ACTION_NONE;
	case NINI_CHANNEL_RECOVER:
	case NINI_CHANNEL_ROLLBACK_RECOVER: {
		const bool rollback = c->state == NINI_CHANNEL_ROLLBACK_RECOVER;
		if (snapshot) {
			c->recovered_mask |= snapshot->ready_mask & c->active.required_mask;
			/* 单拍 ready 覆盖 required 即通过：绝不要求 eligible/epoch/cap 一致，
			 * 排除老机归队/离队、ladder 布局发布等瞬态造成的误回滚。 */
			if ((snapshot->ready_mask & c->active.required_mask)
			    == c->active.required_mask) {
				if (rollback) {
					set_state(c, NINI_CHANNEL_IDLE, now);
					c->last_result = NINI_CHANNEL_RESULT_ROLLBACK_RECOVERED;
					return NINI_CHANNEL_ACTION_NONE;
				}
				set_state(c, NINI_CHANNEL_POSTCHECK, now);
				c->recovered_at_ms = now;
				c->last_result = NINI_CHANNEL_RESULT_RECOVERED;
				c->postcheck_need_baseline = true;
				c->postcheck_count = 0;
				c->postcheck_invalid_ms = 0;
				c->postcheck_sampled_ms = now;
				c->postcheck_last_tick_ms = now;
				c->pc_received_total = 0;
				c->pc_gaps_total = 0;
				memset(c->postcheck_hits, 0, sizeof(c->postcheck_hits));
				return NINI_CHANNEL_ACTION_NONE;
			}
		}
		if (now - c->committed_at_ms >= NINI_CHANNEL_RECOVER_MS) {
			if (rollback) {
				set_state(c, NINI_CHANNEL_IDLE, now);
				c->last_result = NINI_CHANNEL_RESULT_ROLLBACK_RECOVER_TIMEOUT;
				if (c->active.origin == NINI_CHANNEL_AUTO) {
					c->latched_auto = true;
				}
				return NINI_CHANNEL_ACTION_NONE;
			}
			if (c->root_result == NINI_CHANNEL_RESULT_NONE) {
				c->root_result = NINI_CHANNEL_RESULT_RECOVERY_TIMEOUT;
			}
			c->last_result = c->root_result;
			if (c->active.origin == NINI_CHANNEL_AUTO) {
				c->latched_auto = true;
			}
			return start_rollback(c, now, snapshot ? snapshot->home
							       : rollback_home_hint(c));
		}
		return NINI_CHANNEL_ACTION_NONE;
	}
	case NINI_CHANNEL_POSTCHECK:
		return postcheck_sample(c, snapshot, now);
	case NINI_CHANNEL_RADIO_FAULT:
	case NINI_CHANNEL_IDLE:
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
	case NINI_CHANNEL_RESULT_ADMISSION_REJECTED: return "ADMISSION_REJECTED";
	case NINI_CHANNEL_RESULT_COMMIT_TIMEOUT: return "COMMIT_TIMEOUT";
	case NINI_CHANNEL_RESULT_COMMIT_HOME_MISMATCH: return "COMMIT_HOME_MISMATCH";
	case NINI_CHANNEL_RESULT_HOME_CHANGED_ABORT: return "HOME_CHANGED_ABORT";
	case NINI_CHANNEL_RESULT_ROLLBACK_RECOVER_TIMEOUT: return "ROLLBACK_RECOVER_TIMEOUT";
	default: return "UNKNOWN";
	}
}

const char *nini_channel_cancel_origin_name(enum nini_channel_cancel_origin origin)
{
	switch (origin) {
	case NINI_CHANNEL_CANCEL_NONE: return "NONE";
	case NINI_CHANNEL_CANCEL_USER_OFF: return "USER_OFF";
	case NINI_CHANNEL_CANCEL_BUSINESS: return "BUSINESS";
	case NINI_CHANNEL_CANCEL_ROSTER: return "ROSTER";
	case NINI_CHANNEL_CANCEL_WATCHDOG: return "WATCHDOG";
	case NINI_CHANNEL_CANCEL_HOME_CHANGED: return "HOME_CHANGED";
	default: return "UNKNOWN";
	}
}
