#include <assert.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "nini_channel_esb.c"

/* ---- kernel / logging stubs ---- */
static int lock_depth;
static int sem_gives;
static int64_t fixture_now = 1000;
static char log_text[16384];
static size_t log_len;
static char log2_text[16384];
static size_t log2_len;

void stub_k_mutex_lock(struct k_mutex *m)
{
	(void)m;
	lock_depth++;
}
void stub_k_mutex_unlock(struct k_mutex *m)
{
	(void)m;
	assert(lock_depth > 0);
	lock_depth--;
}
int stub_k_sem_take(struct k_sem *s, k_timeout_t timeout)
{
	(void)s;
	(void)timeout;
	assert(lock_depth == 0);
	return 0;
}
void stub_k_sem_give(struct k_sem *s)
{
	(void)s;
	sem_gives++;
}
void stub_k_msleep(int ms)
{
	fixture_now += ms;
}
int64_t stub_k_uptime_get(void)
{
	return fixture_now;
}

static void append_log(const char *fmt, va_list ap)
{
	if (log_len + 1 < sizeof(log_text)) {
		int n = vsnprintf(log_text + log_len, sizeof(log_text) - log_len, fmt, ap);
		if (n > 0) {
			size_t add = (size_t)n;
			if (log_len + add >= sizeof(log_text)) {
				add = sizeof(log_text) - log_len - 1;
			}
			log_len += add;
		}
	}
}

int printk(const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	append_log(fmt, ap);
	va_end(ap);
	return 0;
}

void stub_log(int level, const char *fmt, ...)
{
	(void)level;
	va_list ap;
	va_start(ap, fmt);
	if (log2_len + 1 < sizeof(log2_text)) {
		int n = vsnprintf(log2_text + log2_len, sizeof(log2_text) - log2_len, fmt, ap);
		if (n > 0) {
			size_t add = (size_t)n;
			if (log2_len + add >= sizeof(log2_text)) {
				add = sizeof(log2_text) - log2_len - 1;
			}
			log2_len += add;
			log2_text[log2_len++] = '\n';
			log2_text[log2_len] = 0;
		}
	}
	va_end(ap);
}

static int count_occurrences(const char *needle)
{
	int count = 0;
	size_t nlen = strlen(needle);
	const char *p = log_text;
	while ((p = strstr(p, needle)) != NULL) {
		count++;
		p += nlen;
	}
	return count;
}

static int count_log2(const char *needle)
{
	int count = 0;
	size_t nlen = strlen(needle);
	const char *p = log2_text;
	while ((p = strstr(p, needle)) != NULL) {
		count++;
		p += nlen;
	}
	return count;
}

/* ---- ESB stubs ---- */
static struct esb_auto_loss_snapshot stub_snap;
static struct esb_nini_diag_info stub_diag;
static esb_nini_migration_result_cb_t stub_cb;
static uint32_t stub_roster;
static uint32_t stub_reset_epoch_val;
static int rebase_calls;
static int stub_req_calls;
static struct esb_nini_migration_request stub_last_req;
static int stub_req_fail_remaining;
static int stub_req_errno;
static int stub_req_reject_bits;
static int stub_req_reject_stage;
static void (*stub_req_hook)(void);
static int stub_cancel_calls;
static uint32_t stub_last_cancel_gen;
static bool stub_business;
static bool stub_fault;
static uint8_t stub_startup = ESB_RADIO_READY;
static uint8_t stub_stored = 0xFF;
static uint8_t stub_hw_rf = 84;
static bool stub_hold;
static bool stub_relay_pause;
static int stub_relay_pause_calls;
static bool stub_relay_force;

void esb_get_auto_loss_snapshot(struct esb_auto_loss_snapshot *out)
{
	assert(lock_depth == 0);
	*out = stub_snap;
}
void esb_auto_loss_rebase(struct esb_auto_loss_snapshot *out)
{
	assert(lock_depth == 0);
	rebase_calls++;
	*out = stub_snap;
}
void esb_set_nini_migration_result_cb(esb_nini_migration_result_cb_t cb)
{
	assert(lock_depth == 0);
	stub_cb = cb;
}
int esb_nini_channel_request(const struct esb_nini_migration_request *request,
			     struct esb_nini_reject_info *reject_out)
{
	assert(lock_depth == 0);
	stub_req_calls++;
	stub_last_req = *request;
	if (stub_req_hook) {
		stub_req_hook();
	}
	if (reject_out) {
		memset(reject_out, 0, sizeof(*reject_out));
	}
	if (stub_req_fail_remaining > 0) {
		stub_req_fail_remaining--;
		if (reject_out) {
			reject_out->stage = (uint8_t)stub_req_reject_stage;
			reject_out->reason_bits = (uint32_t)stub_req_reject_bits;
			reject_out->start_err = stub_req_errno;
		}
		return stub_req_errno;
	}
	return 0;
}
bool esb_nini_channel_cancel(uint32_t generation)
{
	assert(lock_depth == 0);
	stub_cancel_calls++;
	stub_last_cancel_gen = generation;
	return true;
}
uint32_t esb_nini_roster_revision(void)
{
	assert(lock_depth == 0);
	return stub_roster;
}
bool esb_nini_migration_business_active(void)
{
	assert(lock_depth == 0);
	return stub_business;
}
void esb_nini_set_migration_hold(bool hold)
{
	assert(lock_depth == 0);
	stub_hold = hold;
}
void esb_nini_set_relay_auto_pause(bool pause)
{
	assert(lock_depth == 0);
	stub_relay_pause_calls++;
	stub_relay_pause = pause;
}
bool esb_nini_relay_force_active(void)
{
	assert(lock_depth == 0);
	return stub_relay_force;
}
bool esb_nini_radio_fault(void)
{
	return stub_fault;
}
uint8_t esb_nini_radio_startup_state(void)
{
	return stub_startup;
}
uint8_t esb_get_receiver_channel_stored(void)
{
	return stub_stored;
}
void esb_nini_get_diag_info(struct esb_nini_diag_info *out)
{
	assert(lock_depth == 0);
	*out = stub_diag;
}
int esb_get_rf_channel(uint32_t *channel)
{
	assert(lock_depth == 0);
	*channel = stub_hw_rf;
	return 0;
}
uint8_t esb_get_receiver_channel(void)
{
	return esb_rf_channel_decode(stub_stored);
}

static void reset_fixture(void)
{
	fixture_now = 1000;
	lock_depth = 0;
	sem_gives = 0;
	rebase_calls = 0;
	stub_req_calls = 0;
	memset(&stub_last_req, 0, sizeof(stub_last_req));
	stub_req_fail_remaining = 0;
	stub_req_errno = 0;
	stub_req_reject_bits = 0;
	stub_req_reject_stage = 0;
	stub_req_hook = NULL;
	stub_cancel_calls = 0;
	stub_last_cancel_gen = 0;
	stub_business = false;
	stub_fault = false;
	stub_startup = ESB_RADIO_READY;
	stub_stored = 0xFF;
	stub_hw_rf = 84;
	stub_hold = false;
	stub_relay_pause = false;
	stub_relay_pause_calls = 0;
	stub_relay_force = false;
	stub_roster = 7;
	stub_reset_epoch_val = 1;
	memset(&stub_snap, 0, sizeof(stub_snap));
	stub_snap.active_mask = 1;
	stub_snap.ready_mask = 1;
	stub_snap.home = 84;
	stub_snap.eligible = true;
	stub_snap.reset_epoch = 1;
	stub_snap.layout_epoch = 2;
	memset(&stub_diag, 0, sizeof(stub_diag));
	stub_diag.active_mask = 1;
	stub_diag.desired_mask = 1;
	stub_diag.ready_mask = 1;
	stub_diag.home = 84;
	stub_diag.eligible = 1;
	stub_diag.startup_state = ESB_RADIO_READY;
	stub_diag.roster_revision = 7;
	stub_diag.reset_epoch = 1;
	const uint8_t addr[6] = {0};
	nini_channel_esb_init(addr);
	stub_relay_pause_calls = 0;
}

static void hook_off_in_request(void)
{
	nini_channel_esb_off();
}

static void test_register_window_off_compensation(void)
{
	reset_fixture();
	int results_before = count_occurrences("NINI result:");
	stub_req_hook = hook_off_in_request;
	int err = nini_channel_esb_test(52, false);
	assert(err == 0);
	assert(stub_req_calls == 1);
	assert(stub_cancel_calls == 1);
	assert(stub_last_cancel_gen == stub_last_req.generation);
	struct nini_channel_status st = nini_channel_esb_status();
	assert(st.state == NINI_CHANNEL_CANCELLING);
	assert(st.esb_registered);
	assert(st.cancel_requested);
	assert(st.cancel_origin == NINI_CHANNEL_CANCEL_USER_OFF);
	assert(stub_hold);
	assert(count_occurrences("NINI result:") == results_before);
	fixture_now += NINI_CHANNEL_CANCEL_GRACE_MS + 100;
	channel_step();
	st = nini_channel_esb_status();
	assert(st.state == NINI_CHANNEL_IDLE);
	assert(st.result == NINI_CHANNEL_RESULT_CANCELLED);
	assert(st.root_result == NINI_CHANNEL_RESULT_NONE);
	assert(st.cancel_origin == NINI_CHANNEL_CANCEL_USER_OFF);
	assert(!stub_hold);
	assert(count_occurrences("NINI result:") == results_before + 1);
	assert(count_occurrences("result=CANCELLED") >= 1);
	channel_step();
	assert(count_occurrences("NINI result:") == results_before + 1);
}

static void test_rollback_retry_and_recovery(void)
{
	reset_fixture();
	int results_before = count_occurrences("NINI result:");
	assert(nini_channel_esb_test(52, false) == 0);
	uint32_t gen = stub_last_req.generation;
	struct nini_channel_status st = nini_channel_esb_status();
	assert(st.state == NINI_CHANNEL_ANNOUNCE && st.esb_registered && stub_hold);
	assert(stub_req_calls == 1);
	fixture_now += NINI_CHANNEL_ANNOUNCE_MS;
	channel_step();
	st = nini_channel_esb_status();
	assert(st.state == NINI_CHANNEL_APPLY_WAIT);
	assert(stub_req_calls == 1);

	struct esb_nini_migration_result res = {
		.generation = gen,
		.roster_revision = 7,
		.required_mask = 1,
		.reset_epoch = 1,
		.layout_epoch = 2,
		.kind = NINI_CHANNEL_FORWARD,
		.expected_home = 84,
		.resolved_target = 52,
		.actual_home = 52,
		.outcome = NINI_CHANNEL_ESB_COMMIT,
		.committed_at_ms = fixture_now - 10,
	};
	stub_cb(&res);
	st = nini_channel_esb_status();
	assert(st.state == NINI_CHANNEL_RECOVER);
	assert(st.result == NINI_CHANNEL_RESULT_APPLIED);

	stub_snap.ready_mask = 0;
	stub_snap.home = 52;
	stub_req_fail_remaining = 2;
	stub_req_errno = -EBUSY;
	stub_req_reject_bits = ESB_NINI_R_CAP_PENDING;
	stub_req_reject_stage = NINI_REJECT_STAGE_SNAPSHOT;
	fixture_now += NINI_CHANNEL_RECOVER_MS;
	channel_step();
	st = nini_channel_esb_status();
	assert(st.state == NINI_CHANNEL_ROLLBACK_ANNOUNCE);
	assert(!st.esb_registered);
	assert(st.result == NINI_CHANNEL_RESULT_RECOVERY_TIMEOUT);
	assert(st.root_result == NINI_CHANNEL_RESULT_RECOVERY_TIMEOUT);
	assert(st.last_rollback_err == -EBUSY);
	assert(st.rollback_attempts == 0);
	assert(stub_req_calls == 2);
	assert(stub_last_req.kind == NINI_CHANNEL_ROLLBACK);
	assert(stub_last_req.command == NINI_CHANNEL_CLEAR);
	assert(stub_last_req.encoded_target == 0xFF);
	assert(stub_last_req.resolved_target == 84);
	assert(stub_last_req.expected_home == 84);
	assert(stub_last_req.required_mask == 1);
	assert(count_occurrences("NINI reject:") == 0);

	/* 下一次 tick（T+100）进入纯层 200ms 重试节奏：T+100 失败、T+200 无请求、
	 * T+300 成功登记。 */
	fixture_now += 100;
	channel_step();
	st = nini_channel_esb_status();
	assert(stub_req_calls == 3 && st.rollback_attempts == 1 && !st.esb_registered);
	fixture_now += 100;
	channel_step();
	st = nini_channel_esb_status();
	assert(stub_req_calls == 3 && st.rollback_attempts == 1 && !st.esb_registered);
	fixture_now += 100;
	channel_step();
	st = nini_channel_esb_status();
	assert(stub_req_calls == 4 && st.rollback_attempts == 2 && st.esb_registered);
	assert(st.state == NINI_CHANNEL_ROLLBACK_ANNOUNCE);

	uint32_t rb_gen = stub_last_req.generation;
	struct esb_nini_migration_result rb = {
		.generation = rb_gen,
		.roster_revision = 7,
		.required_mask = 1,
		.reset_epoch = 1,
		.layout_epoch = 2,
		.kind = NINI_CHANNEL_ROLLBACK,
		.expected_home = 84,
		.resolved_target = 84,
		.actual_home = 84,
		.outcome = NINI_CHANNEL_ESB_COMMIT,
		.committed_at_ms = fixture_now,
	};
	stub_cb(&rb);
	st = nini_channel_esb_status();
	assert(st.state == NINI_CHANNEL_ROLLBACK_RECOVER);
	assert(st.result == NINI_CHANNEL_RESULT_RECOVERY_TIMEOUT);
	stub_snap.home = 84;
	stub_snap.ready_mask = 1;
	fixture_now += 10;
	channel_step();
	st = nini_channel_esb_status();
	assert(st.state == NINI_CHANNEL_IDLE);
	assert(st.result == NINI_CHANNEL_RESULT_ROLLBACK_RECOVERED);
	assert(st.root_result == NINI_CHANNEL_RESULT_RECOVERY_TIMEOUT);
	assert(!stub_hold);
	assert(count_occurrences("NINI result:") == results_before + 1);
	assert(count_occurrences("result=ROLLBACK_RECOVERED") == 1);
	assert(count_occurrences("root=RECOVERY_TIMEOUT") == 1);
}

static void test_business_cancel(void)
{
	reset_fixture();
	int results_before = count_occurrences("NINI result:");
	assert(nini_channel_esb_test(52, false) == 0);
	uint32_t gen = stub_last_req.generation;
	fixture_now += NINI_CHANNEL_ANNOUNCE_MS;
	channel_step();
	assert(nini_channel_esb_status().state == NINI_CHANNEL_APPLY_WAIT);
	stub_business = true;
	fixture_now += 10;
	channel_step();
	struct nini_channel_status st = nini_channel_esb_status();
	assert(st.state == NINI_CHANNEL_CANCELLING);
	assert(st.cancel_origin == NINI_CHANNEL_CANCEL_BUSINESS);
	assert(stub_cancel_calls == 1 && stub_last_cancel_gen == gen);
	assert(stub_hold);
	struct esb_nini_migration_result res = {
		.generation = gen,
		.roster_revision = 7,
		.required_mask = 1,
		.reset_epoch = 1,
		.layout_epoch = 2,
		.kind = NINI_CHANNEL_FORWARD,
		.expected_home = 84,
		.resolved_target = 52,
		.actual_home = 84,
		.outcome = NINI_CHANNEL_ESB_CANCEL_USER,
		.commit_errno = -ECANCELED,
	};
	stub_cb(&res);
	st = nini_channel_esb_status();
	assert(st.state == NINI_CHANNEL_IDLE);
	assert(st.result == NINI_CHANNEL_RESULT_CANCELLED);
	assert(st.cancel_origin == NINI_CHANNEL_CANCEL_BUSINESS);
	assert(!stub_hold);
	assert(count_occurrences("NINI result:") == results_before + 1);
}

static void test_stale_commit_status_and_rejects(void)
{
	reset_fixture();
	assert(nini_channel_esb_test(52, false) == 0);
	uint32_t gen = stub_last_req.generation;
	int results_before = count_occurrences("NINI result:");
	struct esb_nini_migration_result stale = {
		.generation = gen + 50,
		.roster_revision = 7,
		.required_mask = 1,
		.reset_epoch = 1,
		.layout_epoch = 2,
		.kind = NINI_CHANNEL_FORWARD,
		.expected_home = 84,
		.resolved_target = 52,
		.actual_home = 52,
		.outcome = NINI_CHANNEL_ESB_COMMIT,
	};
	stub_cb(&stale);
	assert(count_occurrences("NINI result:") == results_before);
	assert(count_log2("ignored stale commit") >= 1);
	assert(nini_channel_esb_status().state == NINI_CHANNEL_ANNOUNCE);

	stub_diag.active_mask = 3;
	stub_diag.desired_mask = 3;
	stub_diag.ready_mask = 2;
	stub_diag.pending_join_mask = 4;
	stub_diag.pending_leave_mask = 8;
	stub_diag.home = 52;
	stub_diag.cap_level = 2;
	stub_diag.published_cap_level = 1;
	stub_diag.cap_pending = 1;
	stub_diag.eligible = 0;
	stub_diag.radio_fault = 0;
	stub_diag.startup_state = 1;
	stub_diag.roster_revision = 11;
	stub_diag.reset_epoch = 5;
	stub_stored = 52;
	stub_hw_rf = 60;
	struct nini_channel_status st = nini_channel_esb_status();
	assert(st.diag.active_mask == 3 && st.diag.home == 52);
	assert(st.diag.cap_level == 2 && st.diag.published_cap_level == 1);
	assert(st.diag.cap_pending == 1 && st.diag.eligible == 0);
	assert(st.diag.roster_revision == 11 && st.diag.reset_epoch == 5);
	assert(st.hw_rf == 60 && st.stored_rf == 52);
	assert(st.active.generation == gen && st.esb_registered);

	int rejects_before = count_occurrences("NINI reject:");
	assert(nini_channel_esb_test(60, false) == -EBUSY);
	assert(count_occurrences("NINI reject:") == rejects_before + 1);
	st = nini_channel_esb_status();
	assert(st.last_begin_err == -EBUSY);
	assert((st.last_begin_reject.reason_bits & ESB_NINI_R_STATE_ACTIVE) != 0);
	assert(st.last_begin_reject.stage == NINI_REJECT_STAGE_ADAPTER);
	assert(st.state == NINI_CHANNEL_ANNOUNCE);

	/* 参数错（>100）直接拒绝并记录 ADMISSION_REJECTED */
	reset_fixture();
	rejects_before = count_occurrences("NINI reject:");
	assert(nini_channel_esb_test(101, false) == -EINVAL);
	assert(count_occurrences("NINI reject:") == rejects_before + 1);
	st = nini_channel_esb_status();
	assert(st.state == NINI_CHANNEL_IDLE);
	assert(st.result == NINI_CHANNEL_RESULT_ADMISSION_REJECTED);
	assert(st.last_begin_err == -EINVAL);
	assert((st.last_begin_reject.reason_bits & ESB_NINI_R_BAD_PARAM) != 0);

	/* 无活动 tracker：TEST 拒绝 NO_ACTIVE_PEERS */
	reset_fixture();
	stub_diag.active_mask = 0;
	assert(nini_channel_esb_test(52, false) == -EBUSY);
	st = nini_channel_esb_status();
	assert(st.state == NINI_CHANNEL_IDLE);
	assert(st.result == NINI_CHANNEL_RESULT_ADMISSION_REJECTED);
	assert((st.last_begin_reject.reason_bits & ESB_NINI_R_NO_ACTIVE_PEERS) != 0);
}

static void test_apply_window_off_unverified(void)
{
	reset_fixture();
	int results_before = count_occurrences("NINI result:");
	assert(nini_channel_esb_test(52, false) == 0);
	uint32_t gen = stub_last_req.generation;
	fixture_now += NINI_CHANNEL_ANNOUNCE_MS;
	channel_step();
	assert(nini_channel_esb_status().state == NINI_CHANNEL_APPLY_WAIT);
	nini_channel_esb_off();
	struct nini_channel_status st = nini_channel_esb_status();
	assert(st.state == NINI_CHANNEL_CANCELLING);
	assert(st.cancel_origin == NINI_CHANNEL_CANCEL_USER_OFF);
	assert(stub_cancel_calls >= 1);
	struct esb_nini_migration_result res = {
		.generation = gen,
		.roster_revision = 7,
		.required_mask = 1,
		.reset_epoch = 1,
		.layout_epoch = 2,
		.kind = NINI_CHANNEL_FORWARD,
		.expected_home = 84,
		.resolved_target = 52,
		.actual_home = 52,
		.outcome = NINI_CHANNEL_ESB_COMMIT,
		.committed_at_ms = fixture_now,
	};
	stub_cb(&res);
	st = nini_channel_esb_status();
	assert(st.state == NINI_CHANNEL_IDLE);
	assert(st.result == NINI_CHANNEL_RESULT_APPLIED_UNVERIFIED);
	assert(st.cancel_origin == NINI_CHANNEL_CANCEL_USER_OFF);
	assert(count_occurrences("NINI result:") == results_before + 1);
	assert(!stub_hold);
}

static void test_init_idempotent(void)
{
	const uint8_t addr[6] = {1, 2, 3, 4, 5, 6};
	int before = sem_gives;
	nini_channel_esb_init(addr);
	assert(sem_gives == before + 1);
	assert(stub_cb != NULL);
	struct nini_channel_status st = nini_channel_esb_status();
	assert(st.state == NINI_CHANNEL_IDLE);
	assert(st.result == NINI_CHANNEL_RESULT_NONE);
}

static void drive_forward_commit(uint32_t gen, uint8_t target, int64_t commit_at)
{
	struct esb_nini_migration_result res = {
		.generation = gen,
		.roster_revision = stub_roster,
		.required_mask = 1,
		.reset_epoch = stub_reset_epoch_val,
		.layout_epoch = stub_snap.layout_epoch,
		.kind = NINI_CHANNEL_FORWARD,
		.expected_home = 84,
		.resolved_target = target,
		.actual_home = target,
		.outcome = NINI_CHANNEL_ESB_COMMIT,
		.committed_at_ms = commit_at,
	};
	stub_cb(&res);
}

static void drive_commit_to_postcheck(uint8_t target)
{
	fixture_now += NINI_CHANNEL_ANNOUNCE_MS;
	channel_step();
	struct nini_channel_status st = nini_channel_esb_status();
	assert(st.state == NINI_CHANNEL_APPLY_WAIT);
	uint32_t gen = stub_last_req.generation;
	assert(stub_last_req.resolved_target == target);
	drive_forward_commit(gen, target, fixture_now);
	st = nini_channel_esb_status();
	assert(st.state == NINI_CHANNEL_RECOVER);
	assert(stub_hold && stub_relay_pause);
	stub_snap.home = target;
	stub_snap.ready_mask = 1;
	stub_snap.cap_pending = false;
	fixture_now += 100;
	channel_step();
	st = nini_channel_esb_status();
	assert(st.state == NINI_CHANNEL_POSTCHECK);
}

static void drive_postcheck_pass_ticks(void)
{
	int rebase_before = rebase_calls;
	fixture_now += 50;
	channel_step();
	assert(rebase_calls == rebase_before + 1);
	struct nini_channel_status st = nini_channel_esb_status();
	assert(st.state == NINI_CHANNEL_POSTCHECK);
	assert(st.postcheck_count == 0);
	for (int i = 0; i < 10; i++) {
		fixture_now += 1000;
		stub_snap.tracker[0].received += 20;
		channel_step();
	}
}

static void test_direct_postcheck_passed_success(void)
{
	reset_fixture();
	int results_before = count_occurrences("NINI result:");
	int rejects_before = count_occurrences("NINI reject:");
	assert(nini_channel_esb_test(52, false) == 0);
	assert(stub_hold && stub_relay_pause);
	drive_commit_to_postcheck(52);
	drive_postcheck_pass_ticks();
	struct nini_channel_status st = nini_channel_esb_status();
	assert(st.state == NINI_CHANNEL_IDLE);
	assert(st.result == NINI_CHANNEL_RESULT_POSTCHECK_PASSED);
	assert(st.root_result == NINI_CHANNEL_RESULT_NONE);
	assert(!stub_hold && !stub_relay_pause);
	assert(!st.deferred);
	assert(count_occurrences("NINI result:") == results_before + 1);
	assert(count_occurrences("NINI reject:") == rejects_before);
	fixture_now += 500;
	channel_step();
	assert(count_occurrences("NINI result:") == results_before + 1);
	assert(count_occurrences("NINI reject:") == rejects_before);
}

static void test_defer_queue_wait_then_pass(void)
{
	reset_fixture();
	int results_before = count_occurrences("NINI result:");
	int rejects_before = count_occurrences("NINI reject:");
	int defers_before = count_occurrences("NINI defer:");
	int passed_before = count_occurrences("result=POSTCHECK_PASSED");
	int rootnone_before = count_occurrences("root=NONE");
	stub_req_fail_remaining = 3;
	stub_req_errno = -EBUSY;
	stub_req_reject_bits = ESB_NINI_R_RELAY_GUARD;
	stub_req_reject_stage = NINI_REJECT_STAGE_START;
	assert(nini_channel_esb_test(52, false) == -EAGAIN);
	assert(stub_req_calls == 1);
	struct nini_channel_status st = nini_channel_esb_status();
	assert(st.state == NINI_CHANNEL_IDLE);
	assert(st.deferred && st.defer_target == 52);
	assert(st.last_begin_err == 0);
	assert(st.result == NINI_CHANNEL_RESULT_NONE);
	assert(nini_channel_esb_is_active());
	assert(!stub_hold && stub_relay_pause);
	assert(count_occurrences("NINI reject:") == rejects_before);
	assert(count_occurrences("NINI defer: queued") == defers_before + 1);
	/* 等待期反复 status 不刷 reject */
	st = nini_channel_esb_status();
	assert(st.deferred && st.defer_target == 52);
	st = nini_channel_esb_status();
	assert(st.deferred);
	assert(count_occurrences("NINI reject:") == rejects_before);
	/* 200ms 未到 400ms 节流 */
	fixture_now += 200;
	channel_step();
	assert(stub_req_calls == 1);
	/* 400ms 重试仍忙：静默保持排队 */
	fixture_now += 200;
	channel_step();
	assert(stub_req_calls == 2);
	assert(nini_channel_esb_status().deferred);
	assert(count_occurrences("NINI reject:") == rejects_before);
	fixture_now += 400;
	channel_step();
	assert(stub_req_calls == 3);
	assert(nini_channel_esb_status().deferred);
	assert(count_occurrences("NINI reject:") == rejects_before);
	assert(count_occurrences("NINI result:") == results_before);
	/* 第 4 次成功：离开排队，进入 ANNOUNCE */
	fixture_now += 400;
	channel_step();
	assert(stub_req_calls == 4);
	st = nini_channel_esb_status();
	assert(st.state == NINI_CHANNEL_ANNOUNCE);
	assert(!st.deferred);
	assert(stub_hold && stub_relay_pause);
	assert(count_occurrences("NINI defer: starting") == 1);
	assert(count_occurrences("NINI reject:") == rejects_before);
	assert(count_occurrences("NINI result:") == results_before);
	drive_commit_to_postcheck(52);
	drive_postcheck_pass_ticks();
	st = nini_channel_esb_status();
	assert(st.state == NINI_CHANNEL_IDLE);
	assert(st.result == NINI_CHANNEL_RESULT_POSTCHECK_PASSED);
	assert(st.root_result == NINI_CHANNEL_RESULT_NONE);
	assert(!stub_hold && !stub_relay_pause);
	assert(!st.deferred);
	assert(count_occurrences("NINI reject:") == rejects_before);
	assert(count_occurrences("NINI result:") == results_before + 1);
	assert(count_occurrences("result=POSTCHECK_PASSED") == passed_before + 1);
	assert(count_occurrences("root=NONE") == rootnone_before + 1);
}

static void test_defer_force_relay_immediate_no_defer(void)
{
	/* force 生效：RELAY_GUARD 立即拒绝，绝不排队，提示 relay force active */
	reset_fixture();
	int rejects_before = count_occurrences("NINI reject:");
	int defers_before = count_occurrences("NINI defer:");
	stub_relay_force = true;
	stub_req_fail_remaining = 1;
	stub_req_errno = -EBUSY;
	stub_req_reject_bits = ESB_NINI_R_RELAY_GUARD;
	stub_req_reject_stage = NINI_REJECT_STAGE_START;
	assert(nini_channel_esb_test(52, false) == -EBUSY);
	assert(stub_req_calls == 1);
	assert(!nini_channel_esb_status().deferred);
	assert(!stub_relay_pause && !stub_hold);
	assert(count_occurrences("NINI defer:") == defers_before);
	assert(count_occurrences("NINI reject:") == rejects_before + 1);
	assert(count_occurrences("relay force active") >= 1);

	/* 已排队后切 force：下一拍直接中止，不再发请求 */
	reset_fixture();
	rejects_before = count_occurrences("NINI reject:");
	stub_req_fail_remaining = 1;
	stub_req_errno = -EBUSY;
	stub_req_reject_bits = ESB_NINI_R_RELAY_GUARD;
	stub_req_reject_stage = NINI_REJECT_STAGE_START;
	assert(nini_channel_esb_test(52, false) == -EAGAIN);
	assert(stub_req_calls == 1 && stub_relay_pause);
	stub_relay_force = true;
	fixture_now += NINI_DEFER_RETRY_MS;
	channel_step();
	assert(stub_req_calls == 1);
	struct nini_channel_status st = nini_channel_esb_status();
	assert(!st.deferred);
	assert(!stub_relay_pause && !stub_hold);
	assert(count_occurrences("NINI reject:") == rejects_before + 1);
	assert(count_occurrences("NINI defer: aborted (relay force)") == 1);
	assert(count_occurrences("relay force active") >= 1);
	fixture_now += 2000;
	channel_step();
	assert(stub_req_calls == 1);
	assert(count_occurrences("NINI reject:") == rejects_before + 1);
}

static void test_defer_hard_bits_fail_immediately(void)
{
	const uint32_t hard[] = {
		ESB_NINI_R_RELAY_GUARD | ESB_NINI_R_OTA_RAW,
		ESB_NINI_R_RELAY_GUARD | ESB_NINI_R_TEST_ALL,
		ESB_NINI_R_RELAY_GUARD | ESB_NINI_R_HOME_MISMATCH,
		ESB_NINI_R_PAIRING,
		ESB_NINI_R_STATE_ACTIVE,
	};
	for (size_t i = 0; i < sizeof(hard) / sizeof(hard[0]); i++) {
		reset_fixture();
		int rejects_before = count_occurrences("NINI reject:");
		int defers_before = count_occurrences("NINI defer:");
		stub_req_fail_remaining = 1;
		stub_req_errno = -EBUSY;
		stub_req_reject_bits = (int)hard[i];
		stub_req_reject_stage = NINI_REJECT_STAGE_START;
		assert(nini_channel_esb_test(52, false) == -EBUSY);
		assert(!nini_channel_esb_status().deferred);
		assert(!stub_relay_pause);
		assert(count_occurrences("NINI reject:") == rejects_before + 1);
		assert(count_occurrences("NINI defer:") == defers_before);
		assert(stub_req_calls == 1);
	}
	const uint32_t soft[] = {
		ESB_NINI_R_RELAY_GUARD,
		ESB_NINI_R_CAP_PENDING | ESB_NINI_R_RADIO_OP_BUSY,
		ESB_NINI_R_ROSTER_CHANGED,
		ESB_NINI_R_MASK_TRANSIENT | ESB_NINI_R_INELIGIBLE,
	};
	for (size_t i = 0; i < sizeof(soft) / sizeof(soft[0]); i++) {
		reset_fixture();
		int queued_before = count_occurrences("NINI defer: queued");
		stub_req_fail_remaining = 1;
		stub_req_errno = -EBUSY;
		stub_req_reject_bits = (int)soft[i];
		stub_req_reject_stage = NINI_REJECT_STAGE_START;
		assert(nini_channel_esb_test(52, false) == -EAGAIN);
		struct nini_channel_status st = nini_channel_esb_status();
		assert(st.deferred && st.defer_target == 52);
		assert(stub_relay_pause && !stub_hold);
		assert(count_occurrences("NINI defer: queued") == queued_before + 1);
	}
}

static void test_defer_timeout_20s_and_recovery(void)
{
	reset_fixture();
	int rejects_before = count_occurrences("NINI reject:");
	int results_before = count_occurrences("NINI result:");
	stub_req_fail_remaining = 1000;
	stub_req_errno = -EBUSY;
	stub_req_reject_bits = ESB_NINI_R_RELAY_GUARD;
	stub_req_reject_stage = NINI_REJECT_STAGE_START;
	int64_t started = fixture_now;
	assert(nini_channel_esb_test(52, false) == -EAGAIN);
	assert(stub_req_calls == 1);
	while (fixture_now + NINI_DEFER_RETRY_MS <= started + NINI_DEFER_TIMEOUT_MS - 200) {
		fixture_now += NINI_DEFER_RETRY_MS;
		channel_step();
		assert(nini_channel_esb_status().deferred);
		assert(count_occurrences("NINI defer: timeout") == 0);
		assert(count_occurrences("NINI reject:") == rejects_before);
	}
	assert(stub_relay_pause && !stub_hold);
	fixture_now = started + NINI_DEFER_TIMEOUT_MS + 100;
	channel_step();
	struct nini_channel_status st = nini_channel_esb_status();
	assert(!st.deferred);
	assert(st.state == NINI_CHANNEL_IDLE);
	assert(st.result == NINI_CHANNEL_RESULT_ADMISSION_REJECTED);
	assert(st.last_begin_err == 0);
	assert(!stub_relay_pause && !stub_hold);
	assert(count_occurrences("NINI defer: timeout") == 1);
	assert(count_occurrences("NINI reject:") == rejects_before + 1);
	assert(count_occurrences("NINI result:") == results_before);
	int calls_at_timeout = stub_req_calls;
	stub_req_fail_remaining = 0;
	fixture_now += 2000;
	channel_step();
	fixture_now += 2000;
	channel_step();
	assert(stub_req_calls == calls_at_timeout);
	/* 新请求立即可用 */
	assert(nini_channel_esb_test(52, false) == 0);
	st = nini_channel_esb_status();
	assert(st.state == NINI_CHANNEL_ANNOUNCE && !st.deferred);
	assert(stub_hold && stub_relay_pause);
}

static void test_defer_off_cancel_and_second_request_busy(void)
{
	reset_fixture();
	int rejects_before = count_occurrences("NINI reject:");
	int results_before = count_occurrences("NINI result:");
	int defers_before = count_occurrences("NINI defer:");
	stub_req_fail_remaining = 1;
	stub_req_errno = -EBUSY;
	stub_req_reject_bits = ESB_NINI_R_RELAY_GUARD;
	stub_req_reject_stage = NINI_REJECT_STAGE_START;
	assert(nini_channel_esb_test(52, false) == -EAGAIN);
	assert(stub_req_calls == 1);
	/* 排队中第二次请求：STATE_ACTIVE，保留原 target */
	assert(nini_channel_esb_test(60, false) == -EBUSY);
	assert(count_occurrences("NINI reject:") == rejects_before + 1);
	struct nini_channel_status st = nini_channel_esb_status();
	assert(st.deferred && st.defer_target == 52);
	/* off 取消排队：无 ESB cancel、无 result/reject 行 */
	nini_channel_esb_off();
	st = nini_channel_esb_status();
	assert(st.state == NINI_CHANNEL_IDLE);
	assert(st.result == NINI_CHANNEL_RESULT_CANCELLED);
	assert(st.cancel_origin == NINI_CHANNEL_CANCEL_USER_OFF);
	assert(!st.deferred && st.defer_target == 52);
	assert(stub_cancel_calls == 0);
	assert(!stub_relay_pause && !stub_hold);
	assert(count_occurrences("NINI defer: cancelled by off") == 1);
	assert(count_occurrences("NINI reject:") == rejects_before + 1);
	assert(count_occurrences("NINI result:") == results_before);
	for (int i = 0; i < 20; i++) {
		fixture_now += 100;
		channel_step();
	}
	assert(stub_req_calls == 1);
	assert(count_occurrences("NINI defer:") == defers_before + 2); /* queued + cancelled */
	assert(count_occurrences("NINI reject:") == rejects_before + 1);
	assert(count_occurrences("NINI result:") == results_before);

	/* 重试请求在途时另一线程 off：取消宽限后收敛 IDLE，锁深全程 0 */
	reset_fixture();
	rejects_before = count_occurrences("NINI reject:");
	results_before = count_occurrences("NINI result:");
	stub_req_fail_remaining = 1;
	stub_req_errno = -EBUSY;
	stub_req_reject_bits = ESB_NINI_R_RELAY_GUARD;
	stub_req_reject_stage = NINI_REJECT_STAGE_START;
	assert(nini_channel_esb_test(52, false) == -EAGAIN);
	assert(stub_req_calls == 1);
	stub_req_hook = hook_off_in_request;
	fixture_now += NINI_DEFER_RETRY_MS;
	channel_step();
	stub_req_hook = NULL;
	assert(stub_req_calls == 2);
	assert(stub_cancel_calls == 1);
	st = nini_channel_esb_status();
	assert(st.state == NINI_CHANNEL_CANCELLING);
	assert(!st.deferred);
	assert(stub_hold && stub_relay_pause);
	fixture_now += NINI_CHANNEL_CANCEL_GRACE_MS + 100;
	channel_step();
	st = nini_channel_esb_status();
	assert(st.state == NINI_CHANNEL_IDLE);
	assert(st.result == NINI_CHANNEL_RESULT_CANCELLED);
	assert(!stub_hold && !stub_relay_pause);
	assert(count_occurrences("NINI result:") == results_before + 1);
	assert(count_occurrences("NINI reject:") == rejects_before);
}

int main(void)
{
	const uint8_t addr[6] = {1, 2, 3, 4, 5, 6};
	nini_channel_esb_init(addr);
	stub_cb = NULL;
	nini_channel_esb_init(addr);
	test_register_window_off_compensation();
	test_rollback_retry_and_recovery();
	test_business_cancel();
	test_stale_commit_status_and_rejects();
	test_apply_window_off_unverified();
	test_init_idempotent();
	test_direct_postcheck_passed_success();
	test_defer_queue_wait_then_pass();
	test_defer_force_relay_immediate_no_defer();
	test_defer_hard_bits_fail_immediately();
	test_defer_timeout_20s_and_recovery();
	test_defer_off_cancel_and_second_request_busy();
	printf("nini_channel_esb adapter: all tests passed\n");
	return 0;
}
