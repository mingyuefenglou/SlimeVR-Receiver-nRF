#include "nini_channel_esb.h"
#include "connection/esb.h"
#include "thread_priority.h"

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/printk.h>
#include <zephyr/sys/util.h>
#include <errno.h>
#include <string.h>

LOG_MODULE_DECLARE(esb_event, LOG_LEVEL_INF);

static struct nini_channel channel;
static K_MUTEX_DEFINE(channel_lock);
static K_SEM_DEFINE(channel_started, 0, 1);
static uint32_t channel_generation;
static int last_begin_err;
static struct esb_nini_reject_info last_begin_reject;
static int last_rollback_err;
static int last_commit_errno;
static int64_t last_rollback_log_ms;
static uint32_t last_rollback_log_bits;

#define NINI_DEFER_TIMEOUT_MS 20000
#define NINI_DEFER_RETRY_MS 400

/* 瞬态忙（relay 布局切换/降级/roster 抖动等）时的排队请求：不占 FSM，
 * 期间只暂停 relay AUTO 并持有迁移软闸；20s 未放行或遇到硬拒绝则终止。 */
struct nini_defer_state {
	bool active;
	uint8_t origin;
	bool clear;
	uint8_t target;
	const char *src;
	int64_t started_ms;
	int64_t next_attempt_ms;
	int last_err;
	struct esb_nini_reject_info last_rej;
};
static struct nini_defer_state nini_defer;

#define NINI_DEFER_BITS (ESB_NINI_R_RELAY_GUARD | ESB_NINI_R_CAP_PENDING \
	| ESB_NINI_R_RADIO_OP_BUSY | ESB_NINI_R_MASK_TRANSIENT \
	| ESB_NINI_R_ROSTER_CHANGED | ESB_NINI_R_INELIGIBLE)

struct nini_terminal_report {
	bool needed;
	enum nini_channel_state state;
	enum nini_channel_result result;
	enum nini_channel_result root;
	uint8_t cancel_origin;
	uint32_t generation;
	uint8_t kind;
	uint8_t target;
	int64_t dur_ms;
};

struct nini_after_result {
	bool cancel;
	uint32_t cancel_gen;
	bool terminal;
	struct nini_terminal_report rep;
};

struct nini_attempt {
	bool skipped;
	int err;
	uint32_t generation;
	struct esb_nini_reject_info rej;
	struct nini_after_result after;
};

/* 调用方持 channel_lock。只在状态从活动态落到终态（IDLE/RADIO_FAULT）时置 needed。 */
static void fill_terminal_locked(struct nini_channel *ch, int64_t now,
				 struct nini_terminal_report *rep, bool reset)
{
	if (reset) {
		memset(rep, 0, sizeof(*rep));
	}
	rep->needed = true;
	rep->state = ch->state;
	rep->result = ch->last_result;
	rep->root = ch->root_result;
	rep->cancel_origin = ch->cancel_origin;
	rep->generation = ch->active.generation;
	rep->kind = ch->active.kind;
	rep->target = ch->active.resolved_target;
	int64_t base = ch->committed_at_ms > 0 ? ch->committed_at_ms : ch->announced_at_ms;
	rep->dur_ms = base > 0 && now >= base ? now - base : 0;
}

/* 锁外打印：每次事务回到终态只输出一条 NINI result。 */
static void nini_report_terminal(const struct nini_terminal_report *rep)
{
	if (!rep->needed) {
		return;
	}
	uint8_t home = esb_rf_channel_resolve(esb_get_receiver_channel());
	const char *result_name = nini_channel_result_name(rep->result);
	const char *root_name = nini_channel_result_name(rep->root);
	const char *cancel_name = nini_channel_cancel_origin_name(
		(enum nini_channel_cancel_origin)rep->cancel_origin);
	printk("NINI result: state=%s result=%s root=%s cancel=%s gen=%u kind=%u home=%u target=%u dur_ms=%lld\n",
	       nini_channel_state_name(rep->state), result_name, root_name, cancel_name,
	       rep->generation, rep->kind, home, rep->target,
	       (long long)rep->dur_ms);
	const bool success = rep->result == NINI_CHANNEL_RESULT_POSTCHECK_PASSED
		|| rep->result == NINI_CHANNEL_RESULT_ROLLBACK_RECOVERED
		|| rep->result == NINI_CHANNEL_RESULT_APPLIED_NO_PEERS;
	if (success) {
		LOG_INF("NINI result: result=%s root=%s gen=%u home=%u target=%u",
			result_name, root_name, rep->generation, home, rep->target);
	} else {
		LOG_WRN("NINI result: state=%s result=%s root=%s cancel=%s gen=%u",
			nini_channel_state_name(rep->state), result_name, root_name,
			cancel_name, rep->generation);
	}
}

/* 软互斥闸与纯状态同步：短锁读 is_active/defer，锁外写 atomic。
 * 迁移进行或排队等待期间暂停 relay AUTO（不改用户模式）；释放期由 ESB
 * 既有 native 4s 重入栅栏兜底。 */
static void sync_hold(void)
{
	k_mutex_lock(&channel_lock, K_FOREVER);
	bool hold = nini_channel_is_active(&channel);
	bool pause = hold || nini_defer.active;
	k_mutex_unlock(&channel_lock);
	esb_nini_set_migration_hold(hold);
	esb_nini_set_relay_auto_pause(pause);
}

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
		.outcome = result->outcome,
		.commit_errno = result->commit_errno,
		.committed_at_ms = result->committed_at_ms,
		.radio_fault = result->radio_fault,
	};
	int64_t now = k_uptime_get();
	struct nini_terminal_report rep;
	rep.needed = false;
	k_mutex_lock(&channel_lock, K_FOREVER);
	enum nini_channel_state prev_state = channel.state;
	bool accepted = nini_channel_on_commit(&channel, &commit, now);
	if (accepted) {
		last_commit_errno = commit.commit_errno;
	}
	if (prev_state != NINI_CHANNEL_IDLE && prev_state != NINI_CHANNEL_RADIO_FAULT
	    && (channel.state == NINI_CHANNEL_IDLE
		|| channel.state == NINI_CHANNEL_RADIO_FAULT)) {
		fill_terminal_locked(&channel, now, &rep, true);
	}
	k_mutex_unlock(&channel_lock);
	if (!accepted) {
		LOG_WRN("nini: ignored stale commit gen=%u kind=%u outcome=%u err=%d state=%u",
			commit.generation, (unsigned)commit.kind, (unsigned)commit.outcome,
			commit.commit_errno, (unsigned)prev_state);
		return;
	}
	sync_hold();
	nini_report_terminal(&rep);
}

/* 调用方不持 channel_lock。采一份一致的纯快照（含 roster revision 与硬件 fault）。 */
static void sample_pure_snapshot(struct nini_channel_snapshot *dst)
{
	struct esb_auto_loss_snapshot esb_s;
	esb_get_auto_loss_snapshot(&esb_s);
	memset(dst, 0, sizeof(*dst));
	for (unsigned i = 0; i < 16; i++) {
		dst->received[i] = esb_s.tracker[i].received;
		dst->gaps[i] = esb_s.tracker[i].gaps;
	}
	dst->active_mask = esb_s.active_mask;
	dst->ready_mask = esb_s.ready_mask;
	dst->reset_epoch = esb_s.reset_epoch;
	dst->layout_epoch = esb_s.layout_epoch;
	dst->home = esb_s.home;
	dst->cap_pending = esb_s.cap_pending;
	dst->eligible = esb_s.eligible;
	dst->roster_revision = esb_nini_roster_revision();
	dst->radio_fault = esb_nini_radio_fault();
}

/* ESB 请求返回后的统一收口：同代登记确认、off 补偿 cancel、admission_failed、
 * 终态边沿捕获。不打印（打印由调用者一次性完成）。 */
static void nini_after_request_result(uint32_t generation, int err,
				      const struct esb_nini_reject_info *rej,
				      struct nini_after_result *out)
{
	memset(out, 0, sizeof(*out));
	int64_t now = k_uptime_get();
	k_mutex_lock(&channel_lock, K_FOREVER);
	enum nini_channel_state prev_state = channel.state;
	bool same_gen = channel.active.generation == generation;
	bool forward = same_gen && channel.active.kind == NINI_CHANNEL_FORWARD;
	if (err == 0) {
		if (same_gen && !channel.esb_registered
		    && (channel.state == NINI_CHANNEL_ANNOUNCE
			|| channel.state == NINI_CHANNEL_ROLLBACK_ANNOUNCE
			|| channel.state == NINI_CHANNEL_CANCELLING)) {
			nini_channel_esb_registered(&channel, generation, now);
		}
		if (same_gen
		    && (channel.cancel_requested
			|| channel.state == NINI_CHANNEL_CANCELLING)) {
			out->cancel = true;
			out->cancel_gen = generation;
		}
	} else if (forward) {
		last_begin_err = err;
		if (rej) {
			last_begin_reject = *rej;
		} else {
			memset(&last_begin_reject, 0, sizeof(last_begin_reject));
		}
		nini_channel_admission_failed(&channel, generation);
	} else if (same_gen && channel.active.kind == NINI_CHANNEL_ROLLBACK) {
		last_rollback_err = err;
	}
	if (prev_state != NINI_CHANNEL_IDLE && prev_state != NINI_CHANNEL_RADIO_FAULT
	    && (channel.state == NINI_CHANNEL_IDLE
		|| channel.state == NINI_CHANNEL_RADIO_FAULT)) {
		fill_terminal_locked(&channel, now, &out->rep, true);
		out->terminal = true;
	}
	k_mutex_unlock(&channel_lock);
}

static void nini_build_adapter_reject(struct esb_nini_reject_info *rej, uint8_t stage,
				      int err, uint32_t bits,
				      const struct esb_nini_diag_info *diag)
{
	memset(rej, 0, sizeof(*rej));
	rej->stage = stage;
	rej->start_err = err;
	rej->reason_bits = bits;
	if (diag) {
		rej->home = diag->home;
		rej->active_mask = diag->active_mask;
		rej->ready_mask = diag->ready_mask;
		rej->desired_mask = diag->desired_mask;
		rej->pending_join_mask = diag->pending_join_mask;
		rej->pending_leave_mask = diag->pending_leave_mask;
		rej->cap_level = diag->cap_level;
		rej->published_cap_level = diag->published_cap_level;
	}
}

/* 锁外调用：判断本次 ESB 拒绝是否属于可排队的瞬态忙。 */
static bool nini_defer_eligible(int err, const struct esb_nini_reject_info *rej)
{
	if (esb_nini_relay_force_active()) {
		return false;
	}
	if ((err != -EBUSY && err != -EAGAIN) || !rej) {
		return false;
	}
	uint32_t bits = rej->reason_bits;
	return (bits & NINI_DEFER_BITS) != 0 && (bits & ~NINI_DEFER_BITS) == 0;
}

/* 单次前向迁移尝试：每次锁外重采现场，短锁建请求，锁外发 ESB 请求并收口。
 * 不打印 reject/terminal；from_defer 时若排队已被取消返回 skipped。 */
static int start_forward_try(uint8_t origin, bool clear, uint8_t channel_number,
			     bool from_defer, struct nini_attempt *out)
{
	const uint8_t default_home = CONFIG_RADIO_RF_CHANNEL;
	struct esb_nini_diag_info diag;
	esb_nini_get_diag_info(&diag);
	const uint32_t required_mask = diag.active_mask & 0xffffu;
	const uint32_t roster_now = esb_nini_roster_revision();
	const uint8_t old_stored_now = esb_get_receiver_channel_stored();
	struct nini_channel_quad quad;
	if (clear) {
		quad = nini_quad_clear(default_home);
	} else {
		quad = nini_quad_set(channel_number, default_home);
	}

	memset(out, 0, sizeof(*out));
	uint32_t generation;
	struct nini_channel_request request;
	int err;
	k_mutex_lock(&channel_lock, K_FOREVER);
	if (from_defer && !nini_defer.active) {
		out->skipped = true;
		out->err = -ECANCELED;
		k_mutex_unlock(&channel_lock);
		return -ECANCELED;
	}
	if (nini_channel_is_active(&channel)) {
		nini_build_adapter_reject(&out->rej, NINI_REJECT_STAGE_ADAPTER, -EBUSY,
					  ESB_NINI_R_STATE_ACTIVE, &diag);
		last_begin_err = -EBUSY;
		last_begin_reject = out->rej;
		out->err = -EBUSY;
		k_mutex_unlock(&channel_lock);
		return -EBUSY;
	}
	if (origin == NINI_CHANNEL_TEST && required_mask == 0) {
		nini_build_adapter_reject(&out->rej, NINI_REJECT_STAGE_ADAPTER, -EBUSY,
					  ESB_NINI_R_NO_ACTIVE_PEERS, &diag);
		last_begin_err = -EBUSY;
		last_begin_reject = out->rej;
		if (channel.state == NINI_CHANNEL_IDLE) {
			channel.last_result = NINI_CHANNEL_RESULT_ADMISSION_REJECTED;
		}
		out->err = -EBUSY;
		k_mutex_unlock(&channel_lock);
		return -EBUSY;
	}
	if (channel_generation <= channel.active.generation) {
		channel_generation = channel.active.generation;
	}
	generation = ++channel_generation;
	request = (struct nini_channel_request){
		.generation = generation,
		.roster_revision = roster_now,
		.required_mask = required_mask,
		.command = quad.command,
		.encoded_target = quad.encoded_target,
		.wire_channel = quad.wire_channel,
		.expected_home = diag.home,
		.resolved_target = quad.resolved_target,
		.old_stored = old_stored_now,
		.default_home = default_home,
		.kind = NINI_CHANNEL_FORWARD,
		.origin = origin,
	};
	last_begin_err = 0;
	memset(&last_begin_reject, 0, sizeof(last_begin_reject));
	err = nini_channel_begin(&channel, &request, k_uptime_get());
	if (err != 0) {
		uint32_t bits = err == -EINVAL ? ESB_NINI_R_BAD_TUPLE : ESB_NINI_R_STATE_ACTIVE;
		nini_build_adapter_reject(&out->rej, NINI_REJECT_STAGE_PARAM, err, bits, &diag);
		last_begin_err = err;
		last_begin_reject = out->rej;
		if (channel.state == NINI_CHANNEL_IDLE) {
			channel.last_result = NINI_CHANNEL_RESULT_ADMISSION_REJECTED;
		}
		out->err = err;
		k_mutex_unlock(&channel_lock);
		return err;
	}
	k_mutex_unlock(&channel_lock);
	sync_hold();

	struct esb_nini_migration_request esb_req = {
		.generation = request.generation,
		.roster_revision = esb_nini_roster_revision(),
		.required_mask = request.required_mask,
		.kind = NINI_CHANNEL_FORWARD,
		.origin = origin,
		.command = (enum nini_channel_command)request.command,
		.encoded_target = request.encoded_target,
		.expected_home = request.expected_home,
		.resolved_target = request.resolved_target,
	};
	struct esb_nini_reject_info rej;
	memset(&rej, 0, sizeof(rej));
	err = esb_nini_channel_request(&esb_req, &rej);
	out->generation = generation;
	out->err = err;
	out->rej = rej;
	nini_after_request_result(generation, err, &rej, &out->after);
	if (out->after.cancel) {
		if (!esb_nini_channel_cancel(out->after.cancel_gen)) {
			LOG_WRN("nini: cancel gen=%u not pending after register",
				out->after.cancel_gen);
		}
	}
	if (err == 0 && from_defer) {
		k_mutex_lock(&channel_lock, K_FOREVER);
		nini_defer.active = false;
		k_mutex_unlock(&channel_lock);
	}
	sync_hold();
	return err;
}

static int begin_migration(uint8_t origin, bool clear, uint8_t channel_number,
			   const char *src)
{
	struct esb_nini_diag_info diag0;
	esb_nini_get_diag_info(&diag0);

	if (!clear && channel_number > 100) {
		struct esb_nini_reject_info rej;
		nini_build_adapter_reject(&rej, NINI_REJECT_STAGE_PARAM, -EINVAL,
					  ESB_NINI_R_BAD_PARAM, &diag0);
		k_mutex_lock(&channel_lock, K_FOREVER);
		last_begin_err = -EINVAL;
		last_begin_reject = rej;
		if (channel.state == NINI_CHANNEL_IDLE) {
			channel.last_result = NINI_CHANNEL_RESULT_ADMISSION_REJECTED;
		}
		k_mutex_unlock(&channel_lock);
		nini_channel_esb_print_reject(src, -EINVAL, &rej);
		return -EINVAL;
	}

	const uint32_t required_mask = diag0.active_mask & 0xffffu;
	bool busy_fsm;
	bool busy_defer;
	k_mutex_lock(&channel_lock, K_FOREVER);
	busy_fsm = nini_channel_is_active(&channel);
	busy_defer = nini_defer.active;
	if (busy_fsm || busy_defer) {
		struct esb_nini_reject_info rej;
		nini_build_adapter_reject(&rej, NINI_REJECT_STAGE_ADAPTER, -EBUSY,
					  ESB_NINI_R_STATE_ACTIVE, &diag0);
		last_begin_err = -EBUSY;
		last_begin_reject = rej;
		k_mutex_unlock(&channel_lock);
		nini_channel_esb_print_reject(src, -EBUSY, &rej);
		if (busy_defer && !busy_fsm) {
			printk(" hint: a migration is queued; run 'channelauto status' or 'channelauto off'\n");
		}
		return -EBUSY;
	}
	if (origin == NINI_CHANNEL_TEST && required_mask == 0) {
		struct esb_nini_reject_info rej;
		nini_build_adapter_reject(&rej, NINI_REJECT_STAGE_ADAPTER, -EBUSY,
					  ESB_NINI_R_NO_ACTIVE_PEERS, &diag0);
		last_begin_err = -EBUSY;
		last_begin_reject = rej;
		if (channel.state == NINI_CHANNEL_IDLE) {
			channel.last_result = NINI_CHANNEL_RESULT_ADMISSION_REJECTED;
		}
		k_mutex_unlock(&channel_lock);
		nini_channel_esb_print_reject(src, -EBUSY, &rej);
		return -EBUSY;
	}
	k_mutex_unlock(&channel_lock);

	struct nini_attempt att;
	int err = start_forward_try(origin, clear, channel_number, false, &att);
	if (err == 0) {
		return 0;
	}
	if (nini_defer_eligible(err, &att.rej)) {
		int64_t now = k_uptime_get();
		k_mutex_lock(&channel_lock, K_FOREVER);
		nini_defer.active = true;
		nini_defer.origin = origin;
		nini_defer.clear = clear;
		nini_defer.target = channel_number;
		nini_defer.src = src;
		nini_defer.started_ms = now;
		nini_defer.next_attempt_ms = now + NINI_DEFER_RETRY_MS;
		nini_defer.last_err = err;
		nini_defer.last_rej = att.rej;
		last_begin_err = 0;
		memset(&last_begin_reject, 0, sizeof(last_begin_reject));
		if (channel.state == NINI_CHANNEL_IDLE) {
			channel.last_result = NINI_CHANNEL_RESULT_NONE;
		}
		k_mutex_unlock(&channel_lock);
		sync_hold();
		uint32_t bits = att.rej.reason_bits;
		printk("NINI defer: queued src=%s target=%u clear=%u max_ms=%u bits=0x%05lx\n",
		       src ? src : "?", channel_number, clear ? 1u : 0u,
		       (unsigned)NINI_DEFER_TIMEOUT_MS, (unsigned long)bits);
		LOG_WRN("NINI defer: queued src=%s target=%u err=%d bits=0x%05lx",
			src ? src : "?", channel_number, err, (unsigned long)bits);
		return -EAGAIN;
	}
	nini_channel_esb_print_reject(src, err, &att.rej);
	if (att.after.terminal) {
		nini_report_terminal(&att.after.rep);
	}
	return err;
}

int nini_channel_esb_manual(uint8_t channel_number, bool clear)
{
	return begin_migration(NINI_CHANNEL_MANUAL, clear, channel_number, "manual");
}

int nini_channel_esb_test(uint8_t channel_number, bool clear)
{
	return begin_migration(NINI_CHANNEL_TEST, clear, channel_number, "test");
}

int nini_channel_esb_on(void)
{
	/* H1b0 is migration-only. Do not pretend that automatic policy is built. */
	return -ENOTSUP;
}

void nini_channel_esb_off(void)
{
	bool defer_cancelled = false;
	int64_t now = k_uptime_get();
	k_mutex_lock(&channel_lock, K_FOREVER);
	if (nini_defer.active && channel.state == NINI_CHANNEL_IDLE) {
		nini_defer.active = false;
		channel.last_result = NINI_CHANNEL_RESULT_CANCELLED;
		channel.cancel_origin = NINI_CHANNEL_CANCEL_USER_OFF;
		last_begin_err = 0;
		memset(&last_begin_reject, 0, sizeof(last_begin_reject));
		defer_cancelled = true;
	}
	k_mutex_unlock(&channel_lock);
	if (defer_cancelled) {
		sync_hold();
		printk("NINI defer: cancelled by off\n");
		return;
	}
	struct nini_terminal_report rep;
	rep.needed = false;
	bool cancel_esb = false;
	uint32_t generation = 0;
	enum nini_channel_state prev_state;
	k_mutex_lock(&channel_lock, K_FOREVER);
	prev_state = channel.state;
	cancel_esb = nini_channel_cancel_ex(&channel, now, NINI_CHANNEL_CANCEL_USER_OFF);
	generation = channel.active.generation;
	if (prev_state != NINI_CHANNEL_IDLE && prev_state != NINI_CHANNEL_RADIO_FAULT
	    && (channel.state == NINI_CHANNEL_IDLE
		|| channel.state == NINI_CHANNEL_RADIO_FAULT)) {
		fill_terminal_locked(&channel, now, &rep, true);
	}
	k_mutex_unlock(&channel_lock);
	if (cancel_esb) {
		if (!esb_nini_channel_cancel(generation)) {
			LOG_WRN("nini: off cancel gen=%u not pending (race)", generation);
		}
	}
	sync_hold();
	nini_report_terminal(&rep);
	if (prev_state == NINI_CHANNEL_RADIO_FAULT) {
		LOG_WRN("nini: software RADIO_FAULT cleared to IDLE (hw fault may still refuse radio ops)");
	}
}

bool nini_channel_esb_is_active(void)
{
	k_mutex_lock(&channel_lock, K_FOREVER);
	bool active = nini_channel_is_active(&channel) || nini_defer.active;
	k_mutex_unlock(&channel_lock);
	return active;
}

struct nini_channel_status nini_channel_esb_status(void)
{
	struct nini_channel_status st;
	memset(&st, 0, sizeof(st));
	struct esb_nini_diag_info diag;
	esb_nini_get_diag_info(&diag);
	uint32_t hw = 0xFFU;
	if (esb_get_rf_channel(&hw) != 0) {
		hw = 0xFFU;
	}
	uint8_t stored = esb_get_receiver_channel_stored();
	int64_t now = k_uptime_get();
	k_mutex_lock(&channel_lock, K_FOREVER);
	st.state = channel.state;
	st.result = channel.last_result;
	st.root_result = channel.root_result;
	st.cancel_origin = channel.cancel_origin;
	st.active = channel.active;
	st.announced_at_ms = channel.announced_at_ms;
	st.committed_at_ms = channel.committed_at_ms;
	st.recovered_at_ms = channel.recovered_at_ms;
	st.state_since_ms = channel.state_since_ms;
	st.recovered_mask = channel.recovered_mask;
	st.commit_reset_epoch = channel.commit_reset_epoch;
	st.commit_layout_epoch = channel.commit_layout_epoch;
	st.commit_roster_revision = channel.commit_roster_revision;
	st.postcheck_count = channel.postcheck_count;
	st.cancel_requested = channel.cancel_requested;
	st.latched_auto = channel.latched_auto;
	st.esb_registered = channel.esb_registered;
	st.last_observed_home = channel.last_observed_home;
	st.postcheck_invalid_ms = channel.postcheck_invalid_ms;
	st.rollback_attempts = channel.rollback_start_attempts;
	st.last_begin_err = last_begin_err;
	st.last_rollback_err = last_rollback_err;
	st.last_commit_errno = last_commit_errno;
	st.last_begin_reject = last_begin_reject;
	st.deferred = nini_defer.active;
	st.defer_target = nini_defer.target;
	st.defer_last_err = nini_defer.last_err;
	st.defer_last_bits = nini_defer.last_rej.reason_bits;
	k_mutex_unlock(&channel_lock);
	st.now_ms = now;
	st.diag = diag;
	st.hw_rf = (uint8_t)hw;
	st.stored_rf = stored;
	return st;
}

void nini_channel_esb_print_reject(const char *src, int err,
				   const struct esb_nini_reject_info *rej)
{
	if (!rej) {
		return;
	}
	static const struct {
		uint32_t bit;
		const char *name;
	} tags[] = {
		{ESB_NINI_R_BAD_PARAM, "BAD_PARAM"},
		{ESB_NINI_R_BAD_TUPLE, "BAD_TUPLE"},
		{ESB_NINI_R_RADIO_FAULT, "RADIO_FAULT"},
		{ESB_NINI_R_STARTUP, "STARTUP"},
		{ESB_NINI_R_RADIO_OP_BUSY, "RADIO_OP_BUSY"},
		{ESB_NINI_R_MIGRATION_HOLD, "MIGRATION_HOLD"},
		{ESB_NINI_R_PAIRING, "PAIRING"},
		{ESB_NINI_R_OTA_RAW, "OTA_RAW"},
		{ESB_NINI_R_TEST_ALL, "TEST_ALL"},
		{ESB_NINI_R_CAP_PENDING, "CAP_PENDING"},
		{ESB_NINI_R_HOME_MISMATCH, "HOME_MISMATCH"},
		{ESB_NINI_R_ROSTER_CHANGED, "ROSTER_CHANGED"},
		{ESB_NINI_R_MASK_TRANSIENT, "MASK_TRANSIENT"},
		{ESB_NINI_R_NO_ACTIVE_PEERS, "NO_ACTIVE_PEERS"},
		{ESB_NINI_R_RELAY_GUARD, "RELAY_GUARD"},
		{ESB_NINI_R_STATE_ACTIVE, "STATE_ACTIVE"},
		{ESB_NINI_R_AUTO_LIMIT, "AUTO_LIMIT"},
		{ESB_NINI_R_START_REFUSED, "START_REFUSED"},
		{ESB_NINI_R_INELIGIBLE, "INELIGIBLE"},
	};
	const char *source = src ? src : "?";
	printk("NINI reject: src=%s err=%d stage=%u bits=0x%05lx\n", source, err,
	       (unsigned)rej->stage, (unsigned long)rej->reason_bits);
	printk(" reasons:");
	for (size_t i = 0; i < ARRAY_SIZE(tags); i++) {
		if (rej->reason_bits & tags[i].bit) {
			printk(" %s", tags[i].name);
		}
	}
	printk("\n");
	printk(" home=%u cap=%u/%u op_busy=%u relay=%u pair=%u\n", rej->home,
	       rej->cap_level, rej->published_cap_level, rej->radio_op_busy,
	       rej->relay_busy, rej->pairing);
	printk(" masks active=%04x desired=%04x ready=%04x pj=%04x pl=%04x\n",
	       rej->active_mask, rej->desired_mask, rej->ready_mask,
	       rej->pending_join_mask, rej->pending_leave_mask);
	if (rej->reason_bits & ESB_NINI_R_TEST_ALL) {
		printk(" hint: run 'send all test off' first\n");
	}
	if (rej->reason_bits & ESB_NINI_R_STATE_ACTIVE) {
		printk(" hint: query 'channelauto status', wait or run 'channelauto off'\n");
	}
	if (rej->reason_bits & ESB_NINI_R_RELAY_GUARD) {
		if (esb_nini_relay_force_active()) {
			printk(" hint: relay force active; run 'relay auto' or 'relay off' first\n");
		} else {
			printk(" hint: relay auto layout busy; migration queues up to 20s\n");
		}
	}
	LOG_WRN("NINI reject: src=%s err=%d stage=%u bits=0x%05lx", source, err,
		(unsigned)rej->stage, (unsigned long)rej->reason_bits);
}

static bool nini_rollback_log_due(uint32_t bits)
{
	int64_t now = k_uptime_get();
	if (now - last_rollback_log_ms < 1000 && bits == last_rollback_log_bits) {
		return false;
	}
	last_rollback_log_ms = now;
	last_rollback_log_bits = bits;
	return true;
}

/* 排队请求推进：超时/force 中止/400ms 重试；锁内只读写标量，锁外调 ESB 与打印。 */
static void nini_defer_step(void)
{
	k_mutex_lock(&channel_lock, K_FOREVER);
	bool active = nini_defer.active;
	int64_t started = nini_defer.started_ms;
	int64_t next_attempt = nini_defer.next_attempt_ms;
	uint8_t origin = nini_defer.origin;
	bool clear = nini_defer.clear;
	uint8_t target = nini_defer.target;
	const char *src = nini_defer.src;
	k_mutex_unlock(&channel_lock);
	if (!active) {
		return;
	}
	int64_t now = k_uptime_get();
	if (now - started >= NINI_DEFER_TIMEOUT_MS) {
		struct esb_nini_reject_info rej;
		const char *src_saved = NULL;
		int err_saved = 0;
		uint8_t target_saved = 0;
		bool did = false;
		k_mutex_lock(&channel_lock, K_FOREVER);
		if (nini_defer.active) {
			nini_defer.active = false;
			last_begin_err = 0;
			memset(&last_begin_reject, 0, sizeof(last_begin_reject));
			if (channel.state == NINI_CHANNEL_IDLE) {
				channel.last_result = NINI_CHANNEL_RESULT_ADMISSION_REJECTED;
			}
			rej = nini_defer.last_rej;
			err_saved = nini_defer.last_err;
			src_saved = nini_defer.src;
			target_saved = nini_defer.target;
			did = true;
		}
		k_mutex_unlock(&channel_lock);
		if (!did) {
			return;
		}
		sync_hold();
		printk("NINI defer: timeout max_ms=%u target=%u err=%d\n",
		       (unsigned)NINI_DEFER_TIMEOUT_MS, target_saved, err_saved);
		LOG_WRN("NINI defer: timeout target=%u err=%d bits=0x%05lx",
			target_saved, err_saved, (unsigned long)rej.reason_bits);
		nini_channel_esb_print_reject(src_saved, err_saved, &rej);
		return;
	}
	if (now < next_attempt) {
		return;
	}
	bool still_active = false;
	k_mutex_lock(&channel_lock, K_FOREVER);
	if (nini_defer.active) {
		nini_defer.next_attempt_ms = now + NINI_DEFER_RETRY_MS;
		still_active = true;
	}
	k_mutex_unlock(&channel_lock);
	if (!still_active) {
		return;
	}
	if (esb_nini_relay_force_active()) {
		struct esb_nini_reject_info rej;
		struct esb_nini_diag_info diag;
		esb_nini_get_diag_info(&diag);
		nini_build_adapter_reject(&rej, NINI_REJECT_STAGE_ADAPTER, -EBUSY,
					  ESB_NINI_R_RELAY_GUARD, &diag);
		bool did = false;
		k_mutex_lock(&channel_lock, K_FOREVER);
		if (nini_defer.active) {
			nini_defer.active = false;
			nini_defer.last_err = -EBUSY;
			nini_defer.last_rej = rej;
			last_begin_err = 0;
			memset(&last_begin_reject, 0, sizeof(last_begin_reject));
			if (channel.state == NINI_CHANNEL_IDLE) {
				channel.last_result = NINI_CHANNEL_RESULT_ADMISSION_REJECTED;
			}
			did = true;
		}
		k_mutex_unlock(&channel_lock);
		if (did) {
			sync_hold();
			printk("NINI defer: aborted (relay force) target=%u err=%d\n",
			       target, -EBUSY);
			LOG_WRN("NINI defer: aborted (relay force) target=%u bits=0x%05lx",
				target, (unsigned long)rej.reason_bits);
			nini_channel_esb_print_reject(src, -EBUSY, &rej);
		}
		return;
	}
	struct nini_attempt att;
	int err = start_forward_try(origin, clear, target, true, &att);
	if (att.skipped) {
		sync_hold();
		return;
	}
	if (err == 0) {
		int64_t elapsed = now - started;
		printk("NINI defer: starting after_ms=%lld target=%u gen=%u\n",
		       (long long)elapsed, target, att.generation);
		LOG_INF("NINI defer: starting target=%u gen=%u after_ms=%lld",
			target, att.generation, (long long)elapsed);
		return;
	}
	bool deferrable = nini_defer_eligible(err, &att.rej);
	bool cancelled = false;
	bool aborted = false;
	struct esb_nini_reject_info rej_out;
	uint8_t target_out = target;
	const char *src_out = src;
	memset(&rej_out, 0, sizeof(rej_out));
	k_mutex_lock(&channel_lock, K_FOREVER);
	if (!nini_defer.active) {
		cancelled = true;
	} else if (deferrable) {
		nini_defer.last_err = err;
		nini_defer.last_rej = att.rej;
		last_begin_err = 0;
		memset(&last_begin_reject, 0, sizeof(last_begin_reject));
		if (channel.state == NINI_CHANNEL_IDLE) {
			channel.last_result = NINI_CHANNEL_RESULT_NONE;
		}
	} else {
		nini_defer.active = false;
		nini_defer.last_err = err;
		nini_defer.last_rej = att.rej;
		last_begin_err = 0;
		memset(&last_begin_reject, 0, sizeof(last_begin_reject));
		if (channel.state == NINI_CHANNEL_IDLE) {
			channel.last_result = NINI_CHANNEL_RESULT_ADMISSION_REJECTED;
		}
		rej_out = att.rej;
		target_out = nini_defer.target;
		src_out = nini_defer.src;
		aborted = true;
	}
	k_mutex_unlock(&channel_lock);
	if (cancelled) {
		sync_hold();
		return;
	}
	sync_hold();
	if (deferrable) {
		LOG_WRN("NINI defer: retry err=%d bits=0x%05lx target=%u", err,
			(unsigned long)att.rej.reason_bits, target);
		return;
	}
	if (aborted) {
		printk("NINI defer: aborted target=%u err=%d\n", target_out, err);
		LOG_WRN("NINI defer: aborted target=%u err=%d bits=0x%05lx",
			target_out, err, (unsigned long)rej_out.reason_bits);
		nini_channel_esb_print_reject(src_out, err, &rej_out);
	}
}

/* 固定 100ms tick：锁外采现场→短锁纯 tick/取消/记录→锁外 ESB 请求与 rebase。 */
static void channel_step(void)
{
	k_mutex_lock(&channel_lock, K_FOREVER);
	enum nini_channel_state st0 = channel.state;
	k_mutex_unlock(&channel_lock);

	struct nini_channel_snapshot snap;
	struct nini_channel_snapshot *snap_ptr = NULL;
	if (st0 == NINI_CHANNEL_RECOVER || st0 == NINI_CHANNEL_ROLLBACK_RECOVER
	    || st0 == NINI_CHANNEL_POSTCHECK) {
		sample_pure_snapshot(&snap);
		snap_ptr = &snap;
	}
	bool business = esb_nini_migration_business_active();
	bool fault_hw = esb_nini_radio_fault();

	bool cancel_biz = false;
	uint32_t biz_cancel_gen = 0;
	bool cancel_wd = false;
	uint32_t wd_gen = 0;
	bool do_rollback = false;
	struct nini_channel_request action_req;
	struct nini_terminal_report rep;
	rep.needed = false;
	enum nini_channel_action action = NINI_CHANNEL_ACTION_NONE;
	int64_t now = k_uptime_get();

	k_mutex_lock(&channel_lock, K_FOREVER);
	enum nini_channel_state prev_state = channel.state;
	if (fault_hw && nini_channel_is_active(&channel)) {
		nini_channel_radio_fault(&channel);
	} else if (business && nini_channel_is_active(&channel)) {
		if (nini_channel_cancel_ex(&channel, now, NINI_CHANNEL_CANCEL_BUSINESS)) {
			cancel_biz = true;
			biz_cancel_gen = channel.active.generation;
		}
	}
	action = nini_channel_tick(&channel, snap_ptr, now);
	if (action == NINI_CHANNEL_ACTION_ROLLBACK) {
		do_rollback = true;
		action_req = channel.active;
	} else if (action == NINI_CHANNEL_ACTION_CANCEL_ESB) {
		cancel_wd = true;
		wd_gen = channel.active.generation;
	}
	if (prev_state != NINI_CHANNEL_IDLE && prev_state != NINI_CHANNEL_RADIO_FAULT
	    && (channel.state == NINI_CHANNEL_IDLE
		|| channel.state == NINI_CHANNEL_RADIO_FAULT)) {
		fill_terminal_locked(&channel, now, &rep, true);
	}
	k_mutex_unlock(&channel_lock);

	if (cancel_biz) {
		if (!esb_nini_channel_cancel(biz_cancel_gen)) {
			LOG_WRN("nini: business cancel gen=%u not pending", biz_cancel_gen);
		}
	}
	if (cancel_wd) {
		if (!esb_nini_channel_cancel(wd_gen)) {
			LOG_WRN("nini: watchdog cancel gen=%u not pending", wd_gen);
		}
	}
	if (do_rollback && !business) {
		uint8_t home_now = esb_rf_channel_resolve(esb_get_receiver_channel());
		if (home_now <= 100) {
			struct esb_nini_migration_request esb_req = {
				.generation = action_req.generation,
				.roster_revision = esb_nini_roster_revision(),
				.required_mask = action_req.required_mask,
				.kind = NINI_CHANNEL_ROLLBACK,
				.origin = action_req.origin,
				.command = (enum nini_channel_command)action_req.command,
				.encoded_target = action_req.encoded_target,
				.expected_home = home_now,
				.resolved_target = action_req.resolved_target,
			};
			struct esb_nini_reject_info rej;
			memset(&rej, 0, sizeof(rej));
			int err = esb_nini_channel_request(&esb_req, &rej);
			struct nini_after_result after;
			nini_after_request_result(action_req.generation, err, &rej, &after);
			if (after.cancel) {
				if (!esb_nini_channel_cancel(after.cancel_gen)) {
					LOG_WRN("nini: rollback cancel gen=%u not pending",
						after.cancel_gen);
				}
			}
			if (err != 0 && nini_rollback_log_due(rej.reason_bits)) {
				LOG_WRN("nini: rollback req retry err=%d bits=0x%05lx",
					err, (unsigned long)rej.reason_bits);
			}
			if (after.terminal) {
				nini_report_terminal(&after.rep);
			}
		}
	}
	if (action == NINI_CHANNEL_ACTION_REBASE) {
		struct esb_auto_loss_snapshot tmp;
		esb_auto_loss_rebase(&tmp);
	}
	sync_hold();
	nini_report_terminal(&rep);
	nini_defer_step();
}

static void channel_thread(void *a, void *b, void *c)
{
	ARG_UNUSED(a);
	ARG_UNUSED(b);
	ARG_UNUSED(c);
	k_sem_take(&channel_started, K_FOREVER);
	while (true) {
		channel_step();
		k_msleep(100);
	}
}
K_THREAD_DEFINE(nini_channel_worker, 2048, channel_thread, NULL, NULL, NULL,
		AUTO_CHANNEL_THREAD_PRIORITY, 0, 0);

void nini_channel_esb_init(const uint8_t identity[6])
{
	ARG_UNUSED(identity);
	k_mutex_lock(&channel_lock, K_FOREVER);
	nini_channel_init(&channel);
	last_begin_err = 0;
	memset(&last_begin_reject, 0, sizeof(last_begin_reject));
	last_rollback_err = 0;
	last_commit_errno = 0;
	memset(&nini_defer, 0, sizeof(nini_defer));
	k_mutex_unlock(&channel_lock);
	esb_set_nini_migration_result_cb(nini_channel_commit);
	sync_hold();
	k_sem_give(&channel_started);
}
