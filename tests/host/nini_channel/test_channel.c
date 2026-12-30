/* H1b0 receiver migration state machine host tests (v29 semantics). */
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "nini_channel.h"

#define CHECK(cond) \
	do { \
		if (!(cond)) { \
			fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
			return 1; \
		} \
	} while (0)

#define DEF_HOME 84U

static struct nini_channel_request make_request(uint32_t generation, uint8_t command,
						uint8_t target, uint8_t expected_home,
						uint8_t old_stored, uint32_t required,
						uint8_t origin)
{
	const struct nini_channel_quad quad = command == NINI_CHANNEL_SET
		? nini_quad_set(target, DEF_HOME)
		: nini_quad_clear(DEF_HOME);
	return (struct nini_channel_request){
		.generation = generation,
		.roster_revision = 7,
		.required_mask = required,
		.command = quad.command,
		.encoded_target = quad.encoded_target,
		.wire_channel = quad.wire_channel,
		.expected_home = expected_home,
		.resolved_target = quad.resolved_target,
		.old_stored = old_stored,
		.default_home = DEF_HOME,
		.kind = NINI_CHANNEL_FORWARD,
		.origin = origin,
	};
}

static struct nini_channel_commit make_commit(const struct nini_channel_request *r,
					      uint8_t outcome, int error, uint8_t actual_home,
					      int64_t committed_at)
{
	return (struct nini_channel_commit){
		.generation = r->generation,
		.roster_revision = r->roster_revision,
		.reset_epoch = 3,
		.layout_epoch = 4,
		.kind = r->kind,
		.expected_home = r->expected_home,
		.resolved_target = r->resolved_target,
		.actual_home = actual_home,
		.outcome = outcome,
		.commit_errno = error,
		.committed_at_ms = committed_at,
		.radio_fault = false,
	};
}

static struct nini_channel_snapshot make_snapshot(uint8_t home, uint32_t ready,
						  uint32_t active)
{
	return (struct nini_channel_snapshot){
		.active_mask = active,
		.ready_mask = ready,
		.reset_epoch = 3,
		.layout_epoch = 4,
		.roster_revision = 7,
		.home = home,
		.eligible = true,
	};
}

/* begin + registered + announce 到期进入 APPLY_WAIT。返回当前时刻。 */
static int drive_to_apply_wait(struct nini_channel *channel,
			       const struct nini_channel_request *request,
			       int64_t t0, int64_t *now)
{
	if (nini_channel_begin(channel, request, t0) != 0) {
		return -1;
	}
	nini_channel_esb_registered(channel, request->generation, t0);
	int64_t at = t0 + NINI_CHANNEL_ANNOUNCE_MS;
	if (nini_channel_tick(channel, NULL, at - 1) != NINI_CHANNEL_ACTION_NONE) {
		return -1;
	}
	if (nini_channel_tick(channel, NULL, at) != NINI_CHANNEL_ACTION_APPLY_WAIT) {
		return -1;
	}
	*now = at;
	return 0;
}

static int drive_to_recover(struct nini_channel *channel,
			    const struct nini_channel_request *request,
			    int64_t committed_at)
{
	int64_t now;
	if (drive_to_apply_wait(channel, request, committed_at - 3100, &now) != 0) {
		return -1;
	}
	struct nini_channel_commit commit =
		make_commit(request, NINI_CHANNEL_ESB_COMMIT, 0,
			    request->resolved_target, committed_at);
	if (!nini_channel_on_commit(channel, &commit, committed_at)) {
		return -1;
	}
	return channel->state == NINI_CHANNEL_RECOVER ? 0 : -1;
}

static int drive_to_rollback_announce(struct nini_channel *channel,
				      uint8_t old_stored, uint32_t required,
				      int64_t *out_now)
{
	struct nini_channel_request request =
		make_request(1, NINI_CHANNEL_SET, 52, DEF_HOME, old_stored, required,
			     NINI_CHANNEL_TEST);
	if (drive_to_recover(channel, &request, 4000) != 0) {
		return -1;
	}
	struct nini_channel_snapshot snap =
		make_snapshot(request.resolved_target, 0, required);
	if (nini_channel_tick(channel, &snap, 4000 + NINI_CHANNEL_RECOVER_MS)
	    != NINI_CHANNEL_ACTION_ROLLBACK) {
		return -1;
	}
	*out_now = 4000 + NINI_CHANNEL_RECOVER_MS;
	return channel->state == NINI_CHANNEL_ROLLBACK_ANNOUNCE ? 0 : -1;
}

static int test_begin_validation_and_fixed_announce(void)
{
	struct nini_channel channel;
	nini_channel_init(&channel);

	struct nini_channel_request bad = make_request(1, NINI_CHANNEL_SET, 101, 84, 0xFF, 1,
						       NINI_CHANNEL_TEST);
	CHECK(nini_channel_begin(&channel, &bad, 0) == -EINVAL);
	bad = make_request(1, NINI_CHANNEL_SET, 52, 84, 0xFF, 1, NINI_CHANNEL_TEST);
	bad.encoded_target = 0xFF; /* SET + bad quad */
	CHECK(nini_channel_begin(&channel, &bad, 0) == -EINVAL);
	bad.encoded_target = 52;
	bad.wire_channel = 51;
	CHECK(nini_channel_begin(&channel, &bad, 0) == -EINVAL);
	bad = make_request(1, NINI_CHANNEL_CLEAR, 0, 84, 0xFF, 1, NINI_CHANNEL_TEST);
	bad.resolved_target = 52;
	CHECK(nini_channel_begin(&channel, &bad, 0) == -EINVAL);
	bad = make_request(1, NINI_CHANNEL_SET, 52, 84, 0xFF, 1, NINI_CHANNEL_TEST);
	bad.required_mask = 1u << 16;
	CHECK(nini_channel_begin(&channel, &bad, 0) == -EINVAL);
	bad.required_mask = 1;
	bad.default_home = 101;
	CHECK(nini_channel_begin(&channel, &bad, 0) == -EINVAL);
	bad.default_home = DEF_HOME;
	bad.required_mask = 0;
	CHECK(nini_channel_begin(&channel, &bad, 0) == -EINVAL);
	/* ch0 合法四元组：encoded=128, wire=0, resolved=0 */
	bad = make_request(1, NINI_CHANNEL_SET, 0, 84, 0xFF, 0, NINI_CHANNEL_MANUAL);
	CHECK(bad.encoded_target == 128 && bad.wire_channel == 0 && bad.resolved_target == 0);
	CHECK(nini_channel_begin(&channel, &bad, 10) == 0);
	CHECK(channel.state == NINI_CHANNEL_ANNOUNCE && nini_channel_is_active(&channel));
	/* 未登记：5000ms 防御后 ADMISSION_REJECTED 回 IDLE */
	CHECK(nini_channel_tick(&channel, NULL, 10 + NINI_CHANNEL_UNREGISTERED_GUARD_MS - 1)
	      == NINI_CHANNEL_ACTION_NONE);
	CHECK(nini_channel_tick(&channel, NULL, 10 + NINI_CHANNEL_UNREGISTERED_GUARD_MS)
	      == NINI_CHANNEL_ACTION_NONE);
	CHECK(channel.state == NINI_CHANNEL_IDLE
	      && channel.last_result == NINI_CHANNEL_RESULT_ADMISSION_REJECTED
	      && !nini_channel_is_active(&channel));

	/* 登记后固定 3000ms 通告；重复/错代登记不刷新 announce 起点 */
	struct nini_channel_request request =
		make_request(2, NINI_CHANNEL_SET, 52, 84, 0xFF, 1, NINI_CHANNEL_TEST);
	CHECK(nini_channel_begin(&channel, &request, 1000) == 0);
	nini_channel_esb_registered(&channel, request.generation, 1500);
	CHECK(channel.esb_registered && channel.announced_at_ms == 1500
	      && channel.state_since_ms == 1500);
	nini_channel_esb_registered(&channel, request.generation, 1800);
	CHECK(channel.announced_at_ms == 1500);
	nini_channel_esb_registered(&channel, request.generation + 1, 1900);
	CHECK(channel.announced_at_ms == 1500);
	CHECK(nini_channel_tick(&channel, NULL, 4499) == NINI_CHANNEL_ACTION_NONE);
	CHECK(nini_channel_tick(&channel, NULL, 4500) == NINI_CHANNEL_ACTION_APPLY_WAIT);
	CHECK(channel.state == NINI_CHANNEL_APPLY_WAIT);
	struct nini_channel_request second =
		make_request(3, NINI_CHANNEL_SET, 60, 52, 52, 1, NINI_CHANNEL_TEST);
	CHECK(nini_channel_begin(&channel, &second, 4501) == -EBUSY);

	/* 从 RADIO_FAULT 可直接 begin（残留软件态不锁死；真硬件 fault 由 ESB 拒） */
	nini_channel_init(&channel);
	nini_channel_radio_fault(&channel);
	CHECK(channel.state == NINI_CHANNEL_RADIO_FAULT && !nini_channel_is_active(&channel));
	CHECK(nini_channel_begin(&channel, &request, 5000) == 0);
	CHECK(channel.state == NINI_CHANNEL_ANNOUNCE);
	return 0;
}

static int test_cancel_origins_and_compensation(void)
{
	struct nini_channel channel;
	nini_channel_init(&channel);
	struct nini_channel_request request =
		make_request(1, NINI_CHANNEL_SET, 52, 84, 0xFF, 1, NINI_CHANNEL_TEST);
	int64_t now;
	CHECK(drive_to_apply_wait(&channel, &request, 0, &now) == 0);

	/* 已登记：cancel_ex 返回 true 进入 CANCELLING；重复 cancel 不刷新宽限 */
	CHECK(nini_channel_cancel_ex(&channel, 4000, NINI_CHANNEL_CANCEL_USER_OFF));
	CHECK(channel.state == NINI_CHANNEL_CANCELLING && channel.cancel_requested);
	CHECK(channel.cancel_origin == NINI_CHANNEL_CANCEL_USER_OFF
	      && channel.state_since_ms == 4000);
	CHECK(nini_channel_cancel_ex(&channel, 4500, NINI_CHANNEL_CANCEL_BUSINESS));
	CHECK(channel.state_since_ms == 4000
	      && channel.cancel_origin == NINI_CHANNEL_CANCEL_USER_OFF);
	CHECK(nini_channel_tick(&channel, NULL, 4000 + NINI_CHANNEL_CANCEL_GRACE_MS - 1)
	      == NINI_CHANNEL_ACTION_NONE);
	CHECK(nini_channel_tick(&channel, NULL, 4000 + NINI_CHANNEL_CANCEL_GRACE_MS)
	      == NINI_CHANNEL_ACTION_NONE);
	CHECK(channel.state == NINI_CHANNEL_IDLE
	      && channel.last_result == NINI_CHANNEL_RESULT_CANCELLED);

	/* 未登记窗口内 off：返回 false（等锁外登记补发 cancel） */
	nini_channel_init(&channel);
	request.generation = 5;
	CHECK(nini_channel_begin(&channel, &request, 0) == 0);
	CHECK(!nini_channel_cancel_ex(&channel, 50, NINI_CHANNEL_CANCEL_USER_OFF));
	CHECK(channel.state == NINI_CHANNEL_CANCELLING && channel.cancel_requested
	      && !channel.esb_registered && channel.state_since_ms == 50);
	nini_channel_esb_registered(&channel, request.generation, 60);
	CHECK(channel.esb_registered && channel.state_since_ms == 50);
	struct nini_channel_commit commit =
		make_commit(&request, NINI_CHANNEL_ESB_CANCEL_USER, -ECANCELED, 84, 0);
	CHECK(nini_channel_on_commit(&channel, &commit, 70));
	CHECK(channel.state == NINI_CHANNEL_IDLE
	      && channel.last_result == NINI_CHANNEL_RESULT_CANCELLED
	      && channel.cancel_origin == NINI_CHANNEL_CANCEL_USER_OFF);

	/* ESB roster 中止在 apply 前：CANCELLED + cancel_origin=ROSTER（不是 COMMIT_FAILED） */
	nini_channel_init(&channel);
	request.generation = 6;
	CHECK(drive_to_apply_wait(&channel, &request, 0, &now) == 0);
	commit = make_commit(&request, NINI_CHANNEL_ESB_ABORT_ROSTER, -ECANCELED, 84, 0);
	CHECK(nini_channel_on_commit(&channel, &commit, now + 1));
	CHECK(channel.state == NINI_CHANNEL_IDLE
	      && channel.last_result == NINI_CHANNEL_RESULT_CANCELLED
	      && channel.cancel_origin == NINI_CHANNEL_CANCEL_ROSTER);

	/* commit 窗口内 off 但物理 commit 已落地 → APPLIED_UNVERIFIED + USER_OFF */
	nini_channel_init(&channel);
	request.generation = 7;
	CHECK(drive_to_apply_wait(&channel, &request, 0, &now) == 0);
	CHECK(nini_channel_cancel_ex(&channel, now + 1, NINI_CHANNEL_CANCEL_USER_OFF));
	commit = make_commit(&request, NINI_CHANNEL_ESB_COMMIT, 0, request.resolved_target,
			     now + 2);
	CHECK(nini_channel_on_commit(&channel, &commit, now + 3));
	CHECK(channel.state == NINI_CHANNEL_IDLE
	      && channel.last_result == NINI_CHANNEL_RESULT_APPLIED_UNVERIFIED
	      && channel.cancel_origin == NINI_CHANNEL_CANCEL_USER_OFF);

	/* RECOVER off → APPLIED_UNVERIFIED；ROLLBACK_RECOVER off → ROLLBACK_UNVERIFIED */
	nini_channel_init(&channel);
	request.generation = 8;
	CHECK(drive_to_recover(&channel, &request, 4000) == 0);
	CHECK(!nini_channel_cancel_ex(&channel, 4100, NINI_CHANNEL_CANCEL_BUSINESS));
	CHECK(channel.state == NINI_CHANNEL_IDLE
	      && channel.last_result == NINI_CHANNEL_RESULT_APPLIED_UNVERIFIED
	      && channel.cancel_origin == NINI_CHANNEL_CANCEL_BUSINESS);

	/* RADIO_FAULT 下 off 清软件态、root 保留历史 RADIO_FAULT */
	nini_channel_init(&channel);
	nini_channel_radio_fault(&channel);
	channel.last_result = NINI_CHANNEL_RESULT_RADIO_FAULT;
	CHECK(!nini_channel_cancel_ex(&channel, 9000, NINI_CHANNEL_CANCEL_USER_OFF));
	CHECK(channel.state == NINI_CHANNEL_IDLE
	      && channel.last_result == NINI_CHANNEL_RESULT_CANCELLED
	      && channel.root_result == NINI_CHANNEL_RESULT_RADIO_FAULT
	      && channel.cancel_origin == NINI_CHANNEL_CANCEL_USER_OFF);
	return 0;
}

struct quad_expect {
	uint8_t old_stored;
	uint8_t command;
	uint8_t encoded;
	uint8_t wire;
	uint8_t resolved;
};

static int check_rollback_combo(const struct quad_expect *e, uint8_t forward_command)
{
	struct nini_channel channel;
	nini_channel_init(&channel);
	uint8_t start_home = nini_rf_resolve(nini_rf_decode(e->old_stored), DEF_HOME);
	uint8_t target = forward_command == NINI_CHANNEL_SET
		? (start_home == 52 ? 60 : 52) : DEF_HOME;
	struct nini_channel_request request =
		make_request(10, forward_command, target, start_home, e->old_stored, 1,
			     NINI_CHANNEL_TEST);
	CHECK(drive_to_recover(&channel, &request, 4000) == 0);
	struct nini_channel_snapshot snap =
		make_snapshot(request.resolved_target, 0, 1);
	CHECK(nini_channel_tick(&channel, &snap, 4000 + NINI_CHANNEL_RECOVER_MS)
	      == NINI_CHANNEL_ACTION_ROLLBACK);
	CHECK(channel.state == NINI_CHANNEL_ROLLBACK_ANNOUNCE);
	CHECK(channel.root_result == NINI_CHANNEL_RESULT_RECOVERY_TIMEOUT
	      && channel.last_result == NINI_CHANNEL_RESULT_RECOVERY_TIMEOUT);
	const struct nini_channel_request *rb = &channel.active;
	CHECK(rb->kind == NINI_CHANNEL_ROLLBACK);
	CHECK(rb->generation == request.generation + 1);
	CHECK(rb->old_stored == e->old_stored);
	CHECK(rb->required_mask == 1);
	CHECK(rb->command == e->command && rb->encoded_target == e->encoded
	      && rb->wire_channel == e->wire && rb->resolved_target == e->resolved);
	const struct nini_channel_quad q = {
		.command = rb->command,
		.encoded_target = rb->encoded_target,
		.wire_channel = rb->wire_channel,
		.resolved_target = rb->resolved_target,
	};
	CHECK(nini_quad_valid(&q, DEF_HOME));
	CHECK(nini_rf_resolve(nini_rf_decode(rb->encoded_target), DEF_HOME)
	      == rb->resolved_target);
	if (rb->command == NINI_CHANNEL_SET) {
		CHECK(rb->encoded_target != 0xFF && rb->wire_channel <= 100);
	}
	int64_t t = 4000 + NINI_CHANNEL_RECOVER_MS;
	/* 回滚期间 roster 变化不取消回滚（rollback 豁免） */
	struct nini_channel_snapshot rb_snap = make_snapshot(rb->expected_home, 0, 1);
	rb_snap.roster_revision = 99;
	CHECK(nini_channel_tick(&channel, &rb_snap, t + 1) == NINI_CHANNEL_ACTION_ROLLBACK);
	CHECK(channel.state == NINI_CHANNEL_ROLLBACK_ANNOUNCE);
	nini_channel_esb_registered(&channel, rb->generation, t + 2);
	CHECK(nini_channel_tick(&channel, NULL, t + 2 + NINI_CHANNEL_ANNOUNCE_MS - 1)
	      == NINI_CHANNEL_ACTION_NONE);
	CHECK(nini_channel_tick(&channel, NULL, t + 2 + NINI_CHANNEL_ANNOUNCE_MS)
	      == NINI_CHANNEL_ACTION_APPLY_WAIT);
	CHECK(channel.state == NINI_CHANNEL_ROLLBACK_APPLY);
	struct nini_channel_commit rb_commit =
		make_commit(&channel.active, NINI_CHANNEL_ESB_COMMIT, 0,
			    channel.active.resolved_target, t + 3100);
	rb_commit.roster_revision = 123;
	CHECK(nini_channel_on_commit(&channel, &rb_commit, t + 3100));
	CHECK(channel.state == NINI_CHANNEL_ROLLBACK_RECOVER);
	CHECK(channel.last_result == NINI_CHANNEL_RESULT_RECOVERY_TIMEOUT);
	struct nini_channel_snapshot rb_ready =
		make_snapshot(rb_commit.resolved_target, 1, 1);
	rb_ready.roster_revision = 456;
	CHECK(nini_channel_tick(&channel, &rb_ready, t + 3101) == NINI_CHANNEL_ACTION_NONE);
	CHECK(channel.state == NINI_CHANNEL_IDLE
	      && channel.last_result == NINI_CHANNEL_RESULT_ROLLBACK_RECOVERED
	      && channel.root_result == NINI_CHANNEL_RESULT_RECOVERY_TIMEOUT
	      && !nini_channel_is_active(&channel));
	/* 回滚成功后可立即开始新事务 */
	CHECK(nini_channel_begin(&channel, &request, t + 3200) == 0);
	return 0;
}

static int test_rollback_quad_matrix(void)
{
	static const struct quad_expect cases[] = {
		{0xFF, NINI_CHANNEL_CLEAR, 0xFF, 0, DEF_HOME},
		{84, NINI_CHANNEL_SET, 84, 84, 84},
		{128, NINI_CHANNEL_SET, 128, 0, 0},
		{52, NINI_CHANNEL_SET, 52, 52, 52},
		{0, NINI_CHANNEL_CLEAR, 0xFF, 0, DEF_HOME},
	};
	for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
		if (check_rollback_combo(&cases[i], NINI_CHANNEL_SET) != 0) {
			return 1;
		}
		if (check_rollback_combo(&cases[i], NINI_CHANNEL_CLEAR) != 0) {
			return 1;
		}
	}
	return 0;
}

static int test_recover_new_criteria(void)
{
	struct nini_channel channel;
	nini_channel_init(&channel);
	struct nini_channel_request request =
		make_request(1, NINI_CHANNEL_SET, 52, 84, 0xFF, 1, NINI_CHANNEL_TEST);
	CHECK(drive_to_recover(&channel, &request, 4000) == 0);
	CHECK(channel.state == NINI_CHANNEL_RECOVER
	      && channel.last_result == NINI_CHANNEL_RESULT_APPLIED);

	/* eligible=false / cap_pending=true / epoch 变化 / active 不等于 desired：
	 * 当前拍 ready 覆盖 required 即通过进入 POSTCHECK。 */
	struct nini_channel_snapshot odd = make_snapshot(52, 1, 0xffff);
	odd.eligible = false;
	odd.cap_pending = true;
	odd.reset_epoch = 99;
	odd.layout_epoch = 77;
	CHECK(nini_channel_tick(&channel, &odd, 4001) == NINI_CHANNEL_ACTION_NONE);
	CHECK(channel.state == NINI_CHANNEL_POSTCHECK
	      && channel.last_result == NINI_CHANNEL_RESULT_RECOVERED
	      && channel.recovered_at_ms == 4001);

	/* commit 后 roster 变化：仅 forward RECOVER 取消并保留可再用 */
	nini_channel_init(&channel);
	request.generation = 2;
	CHECK(drive_to_recover(&channel, &request, 4000) == 0);
	struct nini_channel_snapshot change = make_snapshot(52, 0, 1);
	change.roster_revision = request.roster_revision + 1;
	CHECK(nini_channel_tick(&channel, &change, 4100) == NINI_CHANNEL_ACTION_NONE);
	CHECK(channel.state == NINI_CHANNEL_IDLE
	      && channel.last_result == NINI_CHANNEL_RESULT_CANCELLED
	      && channel.cancel_origin == NINI_CHANNEL_CANCEL_ROSTER
	      && channel.root_result == NINI_CHANNEL_RESULT_NONE
	      && !nini_channel_is_active(&channel));
	request.generation = 3;
	CHECK(nini_channel_begin(&channel, &request, 4200) == 0);

	/* 10s 未覆盖 required 才 RECOVERY_TIMEOUT */
	nini_channel_init(&channel);
	request.generation = 4;
	CHECK(drive_to_recover(&channel, &request, 4000) == 0);
	struct nini_channel_snapshot missing = make_snapshot(52, 0, 1);
	CHECK(nini_channel_tick(&channel, &missing, 4000 + NINI_CHANNEL_RECOVER_MS - 1)
	      == NINI_CHANNEL_ACTION_NONE);
	CHECK(nini_channel_tick(&channel, &missing, 4000 + NINI_CHANNEL_RECOVER_MS)
	      == NINI_CHANNEL_ACTION_ROLLBACK);
	CHECK(channel.root_result == NINI_CHANNEL_RESULT_RECOVERY_TIMEOUT);

	/* RECOVER 中外部改 home：HOME_CHANGED_ABORT 回 IDLE，不进 RADIO_FAULT */
	nini_channel_init(&channel);
	request.generation = 5;
	CHECK(drive_to_recover(&channel, &request, 4000) == 0);
	struct nini_channel_snapshot moved = make_snapshot(84, 0, 1);
	CHECK(nini_channel_tick(&channel, &moved, 4100) == NINI_CHANNEL_ACTION_NONE);
	CHECK(channel.state == NINI_CHANNEL_IDLE
	      && channel.last_result == NINI_CHANNEL_RESULT_HOME_CHANGED_ABORT
	      && channel.root_result == NINI_CHANNEL_RESULT_HOME_CHANGED_ABORT
	      && channel.cancel_origin == NINI_CHANNEL_CANCEL_HOME_CHANGED
	      && !nini_channel_is_active(&channel));
	request.generation = 6;
	CHECK(nini_channel_begin(&channel, &request, 4200) == 0);

	/* ROLLBACK_RECOVER 超时：ROLLBACK_RECOVER_TIMEOUT 回 IDLE（不锁死、root 保留） */
	nini_channel_init(&channel);
	int64_t now;
	CHECK(drive_to_rollback_announce(&channel, 0xFF, 1, &now) == 0);
	uint32_t gen = channel.active.generation;
	nini_channel_esb_registered(&channel, gen, now);
	CHECK(nini_channel_tick(&channel, NULL, now + NINI_CHANNEL_ANNOUNCE_MS)
	      == NINI_CHANNEL_ACTION_APPLY_WAIT);
	int64_t committed = now + NINI_CHANNEL_ANNOUNCE_MS + 50;
	struct nini_channel_commit rb =
		make_commit(&channel.active, NINI_CHANNEL_ESB_COMMIT, 0, DEF_HOME, committed);
	CHECK(nini_channel_on_commit(&channel, &rb, committed));
	CHECK(channel.state == NINI_CHANNEL_ROLLBACK_RECOVER);
	struct nini_channel_snapshot no_ready = make_snapshot(DEF_HOME, 0, 1);
	CHECK(nini_channel_tick(&channel, &no_ready,
				 committed + NINI_CHANNEL_RECOVER_MS - 1)
	      == NINI_CHANNEL_ACTION_NONE);
	CHECK(nini_channel_tick(&channel, &no_ready, committed + NINI_CHANNEL_RECOVER_MS)
	      == NINI_CHANNEL_ACTION_NONE);
	CHECK(channel.state == NINI_CHANNEL_IDLE
	      && channel.last_result == NINI_CHANNEL_RESULT_ROLLBACK_RECOVER_TIMEOUT
	      && channel.root_result == NINI_CHANNEL_RESULT_RECOVERY_TIMEOUT
	      && !nini_channel_is_active(&channel));
	struct nini_channel_request next =
		make_request(50, NINI_CHANNEL_SET, 60, DEF_HOME, 0xFF, 1, NINI_CHANNEL_TEST);
	CHECK(nini_channel_begin(&channel, &next, committed + NINI_CHANNEL_RECOVER_MS + 10) == 0);
	return 0;
}

static int test_postcheck_sliding_and_decisions(void)
{
	struct nini_channel channel;
	nini_channel_init(&channel);
	struct nini_channel_request request =
		make_request(1, NINI_CHANNEL_SET, 52, 84, 0xFF, 1, NINI_CHANNEL_TEST);
	CHECK(drive_to_recover(&channel, &request, 4000) == 0);
	struct nini_channel_snapshot snap = make_snapshot(52, 1, 1);
	snap.received[0] = 100;
	snap.gaps[0] = 0;
	CHECK(nini_channel_tick(&channel, &snap, 4001) == NINI_CHANNEL_ACTION_NONE);
	CHECK(channel.state == NINI_CHANNEL_POSTCHECK && channel.postcheck_need_baseline);
	/* 建基线返回 REBASE，并锚定 epoch */
	snap.received[0] = 110;
	snap.reset_epoch = 9;
	snap.layout_epoch = 12;
	CHECK(nini_channel_tick(&channel, &snap, 4101) == NINI_CHANNEL_ACTION_REBASE);
	CHECK(!channel.postcheck_need_baseline && channel.commit_reset_epoch == 9
	      && channel.commit_layout_epoch == 12 && channel.postcheck_sampled_ms == 4101);
	int64_t t = 4101;
	for (int i = 0; i < 10; i++) {
		snap.received[0] += 20;
		snap.gaps[0] += 1;
		t += 1000;
		CHECK(nini_channel_tick(&channel, &snap, t) == NINI_CHANNEL_ACTION_NONE);
	}
	CHECK(channel.state == NINI_CHANNEL_IDLE
	      && channel.last_result == NINI_CHANNEL_RESULT_POSTCHECK_PASSED);

	/* hold/rebase：瞬时 cap_pending/epoch/非 required bit 变化只跳过累计 invalid */
	nini_channel_init(&channel);
	request.generation = 2;
	CHECK(drive_to_recover(&channel, &request, 4000) == 0);
	snap = make_snapshot(52, 1, 1);
	snap.received[0] = 100;
	CHECK(nini_channel_tick(&channel, &snap, 4001) == NINI_CHANNEL_ACTION_NONE);
	snap.received[0] = 110;
	CHECK(nini_channel_tick(&channel, &snap, 4101) == NINI_CHANNEL_ACTION_REBASE);
	int64_t base = 4101;
	/* 第一段有效区间 1000ms */
	snap.received[0] = 130;
	CHECK(nini_channel_tick(&channel, &snap, base + 1000) == NINI_CHANNEL_ACTION_NONE);
	CHECK(channel.postcheck_count == 1 && channel.pc_received_total == 20);
	/* 200ms 后瞬态：cap_pending=true + 非 required active bit + epoch 变化 */
	struct nini_channel_snapshot jitter = snap;
	jitter.cap_pending = true;
	jitter.eligible = false;
	jitter.active_mask = 0xffff;
	jitter.layout_epoch = 20;
	jitter.reset_epoch = 30;
	CHECK(nini_channel_tick(&channel, &jitter, base + 1200) == NINI_CHANNEL_ACTION_NONE);
	CHECK(channel.state == NINI_CHANNEL_POSTCHECK
	      && channel.postcheck_need_baseline
	      && channel.postcheck_count == 1 && channel.pc_received_total == 20
	      && channel.postcheck_invalid_ms == 200);
	/* 下一干净拍重建基线（新 epoch），保留已攒有效累计 */
	jitter.cap_pending = false;
	jitter.eligible = true;
	jitter.ready_mask = 1;
	CHECK(nini_channel_tick(&channel, &jitter, base + 1300) == NINI_CHANNEL_ACTION_REBASE);
	CHECK(!channel.postcheck_need_baseline && channel.commit_layout_epoch == 20
	      && channel.commit_reset_epoch == 30 && channel.postcheck_count == 1);
	/* 再攒 9 个 1200ms 抖动区间（900..1800 都算有效） */
	t = base + 1300;
	struct nini_channel_snapshot cur = jitter;
	for (int i = 0; i < 9; i++) {
		cur.received[0] += 20;
		t += 1200;
		CHECK(nini_channel_tick(&channel, &cur, t) == NINI_CHANNEL_ACTION_NONE);
	}
	CHECK(channel.state == NINI_CHANNEL_IDLE
	      && channel.last_result == NINI_CHANNEL_RESULT_POSTCHECK_PASSED);

	/* 无效段累计 >3000ms → INCONCLUSIVE 回滚，root 记录 */
	nini_channel_init(&channel);
	request.generation = 3;
	CHECK(drive_to_recover(&channel, &request, 4000) == 0);
	snap = make_snapshot(52, 1, 1);
	snap.received[0] = 100;
	CHECK(nini_channel_tick(&channel, &snap, 4001) == NINI_CHANNEL_ACTION_NONE);
	snap.received[0] = 110;
	CHECK(nini_channel_tick(&channel, &snap, 4101) == NINI_CHANNEL_ACTION_REBASE);
	CHECK(nini_channel_tick(&channel, NULL, 4601) == NINI_CHANNEL_ACTION_NONE);
	CHECK(nini_channel_tick(&channel, NULL, 5101) == NINI_CHANNEL_ACTION_NONE);
	CHECK(nini_channel_tick(&channel, NULL, 5601) == NINI_CHANNEL_ACTION_NONE);
	CHECK(nini_channel_tick(&channel, NULL, 6101) == NINI_CHANNEL_ACTION_NONE);
	CHECK(nini_channel_tick(&channel, NULL, 6601) == NINI_CHANNEL_ACTION_NONE);
	CHECK(nini_channel_tick(&channel, NULL, 7101) == NINI_CHANNEL_ACTION_NONE);
	CHECK(channel.state == NINI_CHANNEL_POSTCHECK);
	CHECK(nini_channel_tick(&channel, NULL, 7601) == NINI_CHANNEL_ACTION_ROLLBACK);
	CHECK(channel.state == NINI_CHANNEL_ROLLBACK_ANNOUNCE
	      && channel.root_result == NINI_CHANNEL_RESULT_POSTCHECK_INCONCLUSIVE
	      && channel.last_result == NINI_CHANNEL_RESULT_POSTCHECK_INCONCLUSIVE);

	/* hits<9：2 台 required，其中一台只有 8 个区间有接收 → INCONCLUSIVE */
	nini_channel_init(&channel);
	request.generation = 4;
	request.required_mask = 3;
	CHECK(drive_to_recover(&channel, &request, 4000) == 0);
	snap = make_snapshot(52, 3, 3);
	snap.received[0] = 100;
	snap.received[1] = 100;
	CHECK(nini_channel_tick(&channel, &snap, 4001) == NINI_CHANNEL_ACTION_NONE);
	snap.received[0] = 110;
	snap.received[1] = 110;
	CHECK(nini_channel_tick(&channel, &snap, 4101) == NINI_CHANNEL_ACTION_REBASE);
	int64_t th = 4101;
	enum nini_channel_action last = NINI_CHANNEL_ACTION_NONE;
	for (int i = 0; i < 10; i++) {
		snap.received[0] += 20;
		if (i < 8) {
			snap.received[1] += 20;
		}
		th += 1000;
		last = nini_channel_tick(&channel, &snap, th);
		if (i < 9) {
			CHECK(last == NINI_CHANNEL_ACTION_NONE);
		}
	}
	CHECK(last == NINI_CHANNEL_ACTION_ROLLBACK
	      && channel.root_result == NINI_CHANNEL_RESULT_POSTCHECK_INCONCLUSIVE);

	/* gaps >20% → POSTCHECK_FAILED 回滚，root 保留直到 ROLLBACK_RECOVERED */
	nini_channel_init(&channel);
	request.generation = 5;
	request.required_mask = 1;
	CHECK(drive_to_recover(&channel, &request, 4000) == 0);
	snap = make_snapshot(52, 1, 1);
	snap.received[0] = 100;
	snap.gaps[0] = 0;
	CHECK(nini_channel_tick(&channel, &snap, 4001) == NINI_CHANNEL_ACTION_NONE);
	snap.received[0] = 110;
	CHECK(nini_channel_tick(&channel, &snap, 4101) == NINI_CHANNEL_ACTION_REBASE);
	int64_t tf = 4101;
	last = NINI_CHANNEL_ACTION_NONE;
	for (int i = 0; i < 10; i++) {
		snap.received[0] += 70;
		snap.gaps[0] += 30;
		tf += 1000;
		last = nini_channel_tick(&channel, &snap, tf);
		if (i < 9) {
			CHECK(last == NINI_CHANNEL_ACTION_NONE);
		}
	}
	CHECK(last == NINI_CHANNEL_ACTION_ROLLBACK
	      && channel.root_result == NINI_CHANNEL_RESULT_POSTCHECK_FAILED
	      && channel.last_result == NINI_CHANNEL_RESULT_POSTCHECK_FAILED);
	CHECK(channel.active.kind == NINI_CHANNEL_ROLLBACK
	      && channel.active.command == NINI_CHANNEL_CLEAR);
	uint32_t rb_gen = channel.active.generation;
	nini_channel_esb_registered(&channel, rb_gen, tf + 10);
	CHECK(nini_channel_tick(&channel, NULL, tf + 10 + NINI_CHANNEL_ANNOUNCE_MS)
	      == NINI_CHANNEL_ACTION_APPLY_WAIT);
	int64_t rbt = tf + 10 + NINI_CHANNEL_ANNOUNCE_MS;
	struct nini_channel_commit rb =
		make_commit(&channel.active, NINI_CHANNEL_ESB_COMMIT, 0, DEF_HOME, rbt + 50);
	CHECK(nini_channel_on_commit(&channel, &rb, rbt + 50));
	CHECK(channel.state == NINI_CHANNEL_ROLLBACK_RECOVER
	      && channel.root_result == NINI_CHANNEL_RESULT_POSTCHECK_FAILED);
	struct nini_channel_snapshot ready = make_snapshot(DEF_HOME, 1, 1);
	CHECK(nini_channel_tick(&channel, &ready, rbt + 51) == NINI_CHANNEL_ACTION_NONE);
	CHECK(channel.state == NINI_CHANNEL_IDLE
	      && channel.last_result == NINI_CHANNEL_RESULT_ROLLBACK_RECOVERED
	      && channel.root_result == NINI_CHANNEL_RESULT_POSTCHECK_FAILED);

	/* 墙钟 >20s → INCONCLUSIVE */
	nini_channel_init(&channel);
	request.generation = 6;
	request.required_mask = 1;
	CHECK(drive_to_recover(&channel, &request, 4000) == 0);
	snap = make_snapshot(52, 1, 1);
	snap.received[0] = 100;
	CHECK(nini_channel_tick(&channel, &snap, 4001) == NINI_CHANNEL_ACTION_NONE);
	snap.received[0] = 110;
	CHECK(nini_channel_tick(&channel, &snap, 4101) == NINI_CHANNEL_ACTION_REBASE);
	int64_t tw = 4101;
	for (int i = 0; i < 5; i++) {
		snap.received[0] += 20;
		tw += 1800;
		CHECK(nini_channel_tick(&channel, &snap, tw) == NINI_CHANNEL_ACTION_NONE);
	}
	tw += 2500;
	CHECK(nini_channel_tick(&channel, NULL, tw) == NINI_CHANNEL_ACTION_NONE);
	CHECK(channel.state == NINI_CHANNEL_POSTCHECK);
	CHECK(nini_channel_tick(&channel, &snap, tw + 100) == NINI_CHANNEL_ACTION_REBASE);
	tw += 100;
	enum nini_channel_action wall = NINI_CHANNEL_ACTION_NONE;
	for (int i = 0; i < 5 && channel.state == NINI_CHANNEL_POSTCHECK; i++) {
		snap.received[0] += 20;
		tw += 1800;
		wall = nini_channel_tick(&channel, &snap, tw);
	}
	CHECK(wall == NINI_CHANNEL_ACTION_ROLLBACK
	      && channel.root_result == NINI_CHANNEL_RESULT_POSTCHECK_INCONCLUSIVE);
	return 0;
}

static int test_watchdog_and_rollback_retry(void)
{
	struct nini_channel channel;
	nini_channel_init(&channel);
	struct nini_channel_request request =
		make_request(1, NINI_CHANNEL_SET, 52, 84, 0xFF, 1, NINI_CHANNEL_TEST);
	int64_t now;
	CHECK(drive_to_apply_wait(&channel, &request, 1000, &now) == 0);
	CHECK(nini_channel_tick(&channel, NULL, now + NINI_CHANNEL_APPLY_WATCHDOG_MS - 1)
	      == NINI_CHANNEL_ACTION_NONE);
	CHECK(nini_channel_tick(&channel, NULL, now + NINI_CHANNEL_APPLY_WATCHDOG_MS)
	      == NINI_CHANNEL_ACTION_CANCEL_ESB);
	CHECK(channel.state == NINI_CHANNEL_CANCELLING && channel.watchdog_timeout_active
	      && channel.cancel_origin == NINI_CHANNEL_CANCEL_WATCHDOG
	      && channel.cancel_requested);
	int64_t ws = now + NINI_CHANNEL_APPLY_WATCHDOG_MS;
	CHECK(nini_channel_tick(&channel, NULL, ws + NINI_CHANNEL_CANCEL_GRACE_MS - 1)
	      == NINI_CHANNEL_ACTION_NONE);
	CHECK(nini_channel_tick(&channel, NULL, ws + NINI_CHANNEL_CANCEL_GRACE_MS)
	      == NINI_CHANNEL_ACTION_NONE);
	CHECK(channel.state == NINI_CHANNEL_IDLE
	      && channel.last_result == NINI_CHANNEL_RESULT_COMMIT_TIMEOUT
	      && channel.root_result == NINI_CHANNEL_RESULT_COMMIT_TIMEOUT);

	/* CANCELLING 超时回 IDLE 后，迟到同代物理成功 commit 仍进入 RECOVER 监管 */
	struct nini_channel_commit late =
		make_commit(&request, NINI_CHANNEL_ESB_COMMIT, 0, request.resolved_target,
			    ws + NINI_CHANNEL_CANCEL_GRACE_MS - 500);
	CHECK(nini_channel_on_commit(&channel, &late, ws + NINI_CHANNEL_CANCEL_GRACE_MS + 5));
	CHECK(channel.state == NINI_CHANNEL_RECOVER);
	CHECK(channel.committed_at_ms == ws + NINI_CHANNEL_CANCEL_GRACE_MS - 500);

	/* 看门狗宽限内物理 commit 迟到成功：继续监管（不判 APPLIED_UNVERIFIED） */
	nini_channel_init(&channel);
	request.generation = 2;
	CHECK(drive_to_apply_wait(&channel, &request, 1000, &now) == 0);
	CHECK(nini_channel_tick(&channel, NULL, now + NINI_CHANNEL_APPLY_WATCHDOG_MS)
	      == NINI_CHANNEL_ACTION_CANCEL_ESB);
	ws = now + NINI_CHANNEL_APPLY_WATCHDOG_MS;
	struct nini_channel_commit late2 =
		make_commit(&request, NINI_CHANNEL_ESB_COMMIT, 0, request.resolved_target,
			    ws + 20);
	CHECK(nini_channel_on_commit(&channel, &late2, ws + 50));
	CHECK(channel.state == NINI_CHANNEL_RECOVER
	      && !channel.watchdog_timeout_active && !channel.cancel_requested
	      && channel.cancel_origin == NINI_CHANNEL_CANCEL_WATCHDOG);

	/* rollback 看门狗 → ROLLBACK_FAILED，root 保留 */
	nini_channel_init(&channel);
	int64_t t0;
	CHECK(drive_to_rollback_announce(&channel, 0xFF, 1, &t0) == 0);
	uint32_t rb_gen = channel.active.generation;
	nini_channel_esb_registered(&channel, rb_gen, t0 + 10);
	CHECK(nini_channel_tick(&channel, NULL, t0 + 10 + NINI_CHANNEL_ANNOUNCE_MS)
	      == NINI_CHANNEL_ACTION_APPLY_WAIT);
	int64_t ra0 = t0 + 10 + NINI_CHANNEL_ANNOUNCE_MS;
	CHECK(nini_channel_tick(&channel, NULL, ra0 + NINI_CHANNEL_APPLY_WATCHDOG_MS)
	      == NINI_CHANNEL_ACTION_CANCEL_ESB);
	int64_t rws = ra0 + NINI_CHANNEL_APPLY_WATCHDOG_MS;
	CHECK(nini_channel_tick(&channel, NULL, rws + NINI_CHANNEL_CANCEL_GRACE_MS)
	      == NINI_CHANNEL_ACTION_NONE);
	CHECK(channel.state == NINI_CHANNEL_IDLE
	      && channel.last_result == NINI_CHANNEL_RESULT_ROLLBACK_FAILED
	      && channel.root_result == NINI_CHANNEL_RESULT_RECOVERY_TIMEOUT);

	/* 回滚登记失败重试：200ms 节奏、5s 预算耗尽回 IDLE ROLLBACK_FAILED */
	nini_channel_init(&channel);
	CHECK(drive_to_rollback_announce(&channel, 0xFF, 1, &t0) == 0);
	CHECK(nini_channel_tick(&channel, NULL, t0) == NINI_CHANNEL_ACTION_ROLLBACK);
	CHECK(channel.rollback_retry_ms == t0 + NINI_CHANNEL_ROLLBACK_RETRY_MS
	      && channel.rollback_start_attempts == 1);
	CHECK(nini_channel_tick(&channel, NULL, t0 + NINI_CHANNEL_ROLLBACK_RETRY_MS - 1)
	      == NINI_CHANNEL_ACTION_NONE);
	CHECK(nini_channel_tick(&channel, NULL, t0 + NINI_CHANNEL_ROLLBACK_RETRY_MS)
	      == NINI_CHANNEL_ACTION_ROLLBACK);
	CHECK(channel.rollback_start_attempts == 2);
	CHECK(nini_channel_tick(&channel, NULL, t0 + NINI_CHANNEL_ROLLBACK_START_BUDGET_MS)
	      == NINI_CHANNEL_ACTION_NONE);
	CHECK(channel.state == NINI_CHANNEL_IDLE
	      && channel.last_result == NINI_CHANNEL_RESULT_ROLLBACK_FAILED
	      && channel.root_result == NINI_CHANNEL_RESULT_RECOVERY_TIMEOUT);

	/* 登记成功后的回滚通告 3s → ROLLBACK_APPLY */
	nini_channel_init(&channel);
	CHECK(drive_to_rollback_announce(&channel, 0xFF, 1, &t0) == 0);
	rb_gen = channel.active.generation;
	CHECK(nini_channel_tick(&channel, NULL, t0) == NINI_CHANNEL_ACTION_ROLLBACK);
	nini_channel_esb_registered(&channel, rb_gen, t0 + 5);
	CHECK(nini_channel_tick(&channel, NULL, t0 + 5 + NINI_CHANNEL_ANNOUNCE_MS - 1)
	      == NINI_CHANNEL_ACTION_NONE);
	CHECK(nini_channel_tick(&channel, NULL, t0 + 5 + NINI_CHANNEL_ANNOUNCE_MS)
	      == NINI_CHANNEL_ACTION_APPLY_WAIT);
	CHECK(channel.state == NINI_CHANNEL_ROLLBACK_APPLY);
	return 0;
}

static int test_on_commit_validation_and_admission(void)
{
	struct nini_channel channel;
	nini_channel_init(&channel);
	struct nini_channel_request request =
		make_request(5, NINI_CHANNEL_SET, 52, 84, 0xFF, 1, NINI_CHANNEL_TEST);
	CHECK(nini_channel_begin(&channel, &request, 0) == 0);

	/* 旧代 / 异类回调忽略且不改状态 */
	struct nini_channel_commit stale = make_commit(&request, NINI_CHANNEL_ESB_COMMIT, 0,
						       request.resolved_target, 3000);
	stale.generation--;
	CHECK(!nini_channel_on_commit(&channel, &stale, 3000));
	stale = make_commit(&request, NINI_CHANNEL_ESB_COMMIT, 0, request.resolved_target, 3000);
	stale.kind = NINI_CHANNEL_ROLLBACK;
	CHECK(!nini_channel_on_commit(&channel, &stale, 3000));
	CHECK(channel.state == NINI_CHANNEL_ANNOUNCE);

	/* ANNOUNCE 期间回调先到也受理（roster/expected 等字段不拒绝） */
	struct nini_channel_commit early =
		make_commit(&request, NINI_CHANNEL_ESB_COMMIT, 0, request.resolved_target, 3100);
	early.roster_revision = 999;
	early.expected_home = 77;
	CHECK(nini_channel_on_commit(&channel, &early, 3100));
	CHECK(channel.state == NINI_CHANNEL_RECOVER
	      && channel.committed_at_ms == 3100);

	/* IDLE 后的无关迟到回调返回 false；同代同 kind 物理成功例外受理 */
	nini_channel_init(&channel);
	CHECK(!nini_channel_on_commit(&channel, &early, 3200));
	nini_channel_init(&channel);
	CHECK(nini_channel_begin(&channel, &request, 0) == 0);
	nini_channel_esb_registered(&channel, request.generation, 0);
	CHECK(nini_channel_cancel(&channel, 10));
	CHECK(nini_channel_tick(&channel, NULL, 10 + NINI_CHANNEL_CANCEL_GRACE_MS)
	      == NINI_CHANNEL_ACTION_NONE);
	CHECK(channel.state == NINI_CHANNEL_IDLE
	      && channel.last_result == NINI_CHANNEL_RESULT_CANCELLED);
	struct nini_channel_commit late_phys =
		make_commit(&request, NINI_CHANNEL_ESB_COMMIT, 0, request.resolved_target, 1100);
	CHECK(nini_channel_on_commit(&channel, &late_phys, 1600));
	CHECK(channel.state == NINI_CHANNEL_RECOVER);
	/* IDLE 后同代但未 commit（cancel/error）回调不改变状态 */
	nini_channel_init(&channel);
	CHECK(nini_channel_begin(&channel, &request, 0) == 0);
	(void)nini_channel_cancel(&channel, 10);
	CHECK(nini_channel_tick(&channel, NULL, 10 + NINI_CHANNEL_CANCEL_GRACE_MS)
	      == NINI_CHANNEL_ACTION_NONE);
	struct nini_channel_commit late_cancel =
		make_commit(&request, NINI_CHANNEL_ESB_CANCEL_USER, -ECANCELED, 84, 0);
	CHECK(!nini_channel_on_commit(&channel, &late_cancel, 1600));
	CHECK(channel.state == NINI_CHANNEL_IDLE);

	/* actual_home 不匹配：forward → COMMIT_HOME_MISMATCH 回滚 */
	nini_channel_init(&channel);
	request.generation = 9;
	CHECK(nini_channel_begin(&channel, &request, 0) == 0);
	struct nini_channel_commit mismatch =
		make_commit(&request, NINI_CHANNEL_ESB_COMMIT, 0, 84, 3000);
	CHECK(nini_channel_on_commit(&channel, &mismatch, 3000));
	CHECK(channel.state == NINI_CHANNEL_ROLLBACK_ANNOUNCE
	      && channel.root_result == NINI_CHANNEL_RESULT_COMMIT_HOME_MISMATCH
	      && channel.last_result == NINI_CHANNEL_RESULT_COMMIT_HOME_MISMATCH
	      && channel.active.kind == NINI_CHANNEL_ROLLBACK
	      && channel.active.resolved_target == DEF_HOME
	      && channel.active.expected_home == 84);
	/* 回滚 commit 成功但 actual_home 仍不符 → ROLLBACK_FAILED（root 保留） */
	uint32_t rgen = channel.active.generation;
	nini_channel_esb_registered(&channel, rgen, 3010);
	CHECK(nini_channel_tick(&channel, NULL, 3010 + NINI_CHANNEL_ANNOUNCE_MS)
	      == NINI_CHANNEL_ACTION_APPLY_WAIT);
	struct nini_channel_commit rb_bad =
		make_commit(&channel.active, NINI_CHANNEL_ESB_COMMIT, 0, 52, 6100);
	CHECK(nini_channel_on_commit(&channel, &rb_bad, 6100));
	CHECK(channel.state == NINI_CHANNEL_IDLE
	      && channel.last_result == NINI_CHANNEL_RESULT_ROLLBACK_FAILED
	      && channel.root_result == NINI_CHANNEL_RESULT_COMMIT_HOME_MISMATCH);

	/* commit_errno != 0：forward COMMIT_FAILED */
	nini_channel_init(&channel);
	request.generation = 10;
	CHECK(nini_channel_begin(&channel, &request, 0) == 0);
	struct nini_channel_commit fail =
		make_commit(&request, NINI_CHANNEL_ESB_COMMIT, -EIO, 84, 3000);
	CHECK(nini_channel_on_commit(&channel, &fail, 3000));
	CHECK(channel.state == NINI_CHANNEL_IDLE
	      && channel.last_result == NINI_CHANNEL_RESULT_COMMIT_FAILED);

	/* 硬件 radio_fault：进入 RADIO_FAULT；is_active=false；off 可清 */
	nini_channel_init(&channel);
	request.generation = 11;
	CHECK(nini_channel_begin(&channel, &request, 0) == 0);
	fail = make_commit(&request, NINI_CHANNEL_ESB_COMMIT, -EIO, 84, 3000);
	fail.radio_fault = true;
	CHECK(nini_channel_on_commit(&channel, &fail, 3000));
	CHECK(channel.state == NINI_CHANNEL_RADIO_FAULT
	      && channel.last_result == NINI_CHANNEL_RESULT_RADIO_FAULT
	      && channel.root_result == NINI_CHANNEL_RESULT_RADIO_FAULT
	      && !nini_channel_is_active(&channel));
	CHECK(!nini_channel_cancel(&channel, 3100));
	CHECK(channel.state == NINI_CHANNEL_IDLE
	      && channel.last_result == NINI_CHANNEL_RESULT_CANCELLED
	      && channel.root_result == NINI_CHANNEL_RESULT_RADIO_FAULT);

	/* 快照 radio_fault 也进 RADIO_FAULT */
	nini_channel_init(&channel);
	request.generation = 12;
	CHECK(drive_to_recover(&channel, &request, 4000) == 0);
	struct nini_channel_snapshot hw = make_snapshot(52, 0, 1);
	hw.radio_fault = true;
	CHECK(nini_channel_tick(&channel, &hw, 4100) == NINI_CHANNEL_ACTION_NONE);
	CHECK(channel.state == NINI_CHANNEL_RADIO_FAULT
	      && channel.last_result == NINI_CHANNEL_RESULT_RADIO_FAULT);

	/* admission_failed：forward → ADMISSION_REJECTED；CANCELLING+Cancel → CANCELLED；
	 * rollback 忽略 */
	nini_channel_init(&channel);
	request.generation = 13;
	CHECK(nini_channel_begin(&channel, &request, 0) == 0);
	nini_channel_admission_failed(&channel, 13);
	CHECK(channel.state == NINI_CHANNEL_IDLE
	      && channel.last_result == NINI_CHANNEL_RESULT_ADMISSION_REJECTED);
	nini_channel_init(&channel);
	request.generation = 15;
	CHECK(nini_channel_begin(&channel, &request, 0) == 0);
	CHECK(!nini_channel_cancel(&channel, 5));
	nini_channel_admission_failed(&channel, 15);
	CHECK(channel.state == NINI_CHANNEL_IDLE
	      && channel.last_result == NINI_CHANNEL_RESULT_CANCELLED);
	nini_channel_init(&channel);
	int64_t t0;
	CHECK(drive_to_rollback_announce(&channel, 0xFF, 1, &t0) == 0);
	uint32_t rb_gen = channel.active.generation;
	nini_channel_admission_failed(&channel, rb_gen);
	CHECK(channel.state == NINI_CHANNEL_ROLLBACK_ANNOUNCE);

	/* MANUAL + required==0：commit 后 APPLIED_NO_PEERS；
	 * 0-peer 回滚路径（home mismatch 触发）不崩溃且 ROLLBACK_RECOVERED */
	nini_channel_init(&channel);
	struct nini_channel_request manual =
		make_request(20, NINI_CHANNEL_SET, 52, 84, 0xFF, 0, NINI_CHANNEL_MANUAL);
	CHECK(drive_to_apply_wait(&channel, &manual, 0, &t0) == 0);
	struct nini_channel_commit ok =
		make_commit(&manual, NINI_CHANNEL_ESB_COMMIT, 0, 52, 3000);
	CHECK(nini_channel_on_commit(&channel, &ok, 3000));
	CHECK(channel.state == NINI_CHANNEL_IDLE
	      && channel.last_result == NINI_CHANNEL_RESULT_APPLIED_NO_PEERS);

	nini_channel_init(&channel);
	manual.generation = 21;
	CHECK(drive_to_apply_wait(&channel, &manual, 0, &t0) == 0);
	struct nini_channel_commit mm =
		make_commit(&manual, NINI_CHANNEL_ESB_COMMIT, 0, 84, 3000);
	CHECK(nini_channel_on_commit(&channel, &mm, 3000));
	CHECK(channel.state == NINI_CHANNEL_ROLLBACK_ANNOUNCE
	      && channel.active.required_mask == 0);
	uint32_t zgen = channel.active.generation;
	nini_channel_esb_registered(&channel, zgen, 3010);
	CHECK(nini_channel_tick(&channel, NULL, 3010 + NINI_CHANNEL_ANNOUNCE_MS)
	      == NINI_CHANNEL_ACTION_APPLY_WAIT);
	struct nini_channel_commit zrb =
		make_commit(&channel.active, NINI_CHANNEL_ESB_COMMIT, 0, DEF_HOME, 6100);
	CHECK(nini_channel_on_commit(&channel, &zrb, 6100));
	CHECK(channel.state == NINI_CHANNEL_IDLE
	      && channel.last_result == NINI_CHANNEL_RESULT_ROLLBACK_RECOVERED
	      && channel.root_result == NINI_CHANNEL_RESULT_COMMIT_HOME_MISMATCH);
	return 0;
}

static int test_rf_helpers(void)
{
	CHECK(nini_rf_encode(0) == 128 && nini_rf_encode(84) == 84);
	CHECK(nini_rf_decode(128) == 0 && nini_rf_decode(0xFF) == 0xFF
	      && nini_rf_decode(0) == 0xFF && nini_rf_decode(101) == 0xFF
	      && nini_rf_decode(52) == 52);
	CHECK(nini_rf_resolve(0xFF, 84) == 84 && nini_rf_resolve(0, 84) == 0);
	struct nini_channel_quad q = nini_quad_from_stored(0xFF, 84);
	CHECK(q.command == NINI_CHANNEL_CLEAR && q.encoded_target == 0xFF
	      && q.wire_channel == 0 && q.resolved_target == 84);
	q = nini_quad_from_stored(128, 84);
	CHECK(q.command == NINI_CHANNEL_SET && q.encoded_target == 128
	      && q.wire_channel == 0 && q.resolved_target == 0);
	CHECK(nini_quad_valid(&q, 84));
	q = nini_quad_set(52, 84);
	CHECK(nini_quad_valid(&q, 84));
	q = nini_quad_clear(84);
	CHECK(nini_quad_valid(&q, 84));
	return 0;
}

int main(void)
{
	if (test_rf_helpers() || test_begin_validation_and_fixed_announce()
	    || test_cancel_origins_and_compensation() || test_rollback_quad_matrix()
	    || test_recover_new_criteria() || test_postcheck_sliding_and_decisions()
	    || test_watchdog_and_rollback_retry()
	    || test_on_commit_validation_and_admission()) {
		return 1;
	}
	printf("nini_channel: all tests passed\n");
	return 0;
}
