/* H1b0 receiver migration state machine host tests. */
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

static struct nini_channel_request make_request(uint32_t generation, uint8_t target, uint8_t home,
					   uint32_t required)
{
	struct nini_channel_request request = {
		.generation = generation,
		.roster_revision = 7,
		.announce_mask = 0xffff,
		.required_mask = required,
		.command = NINI_CHANNEL_SET,
		.encoded_target = target,
		.expected_home = home,
		.resolved_target = target,
		.old_encoded = home,
		.kind = NINI_CHANNEL_FORWARD,
		.origin = NINI_CHANNEL_TEST,
	};
	return request;
}

static struct nini_channel_commit commit(const struct nini_channel_request *request, int error,
					 int64_t at)
{
	return (struct nini_channel_commit){
		.generation = request->generation,
		.roster_revision = request->roster_revision,
		.reset_epoch = 3,
		.layout_epoch = 4,
		.kind = request->kind,
		.expected_home = request->expected_home,
		.resolved_target = request->resolved_target,
		.actual_home = error ? request->expected_home : request->resolved_target,
		.commit_errno = error,
		.committed_at_ms = at,
	};
}

static struct nini_channel_snapshot snapshot(uint8_t home, uint32_t ready, uint32_t required)
{
	return (struct nini_channel_snapshot){
		.active_mask = required,
		.ready_mask = ready,
		.reset_epoch = 3,
		.layout_epoch = 4,
		.home = home,
		.eligible = true,
	};
}

static int test_begin_and_fixed_announce(void)
{
	struct nini_channel channel;
	nini_channel_init(&channel);
	struct nini_channel_request request = make_request(1, 52, 84, 1);
	CHECK(nini_channel_begin(&channel, &request, 1000) == 0);
	CHECK(channel.state == NINI_CHANNEL_ANNOUNCE && nini_channel_is_active(&channel));
	CHECK(nini_channel_tick(&channel, NULL, 3999) == NINI_CHANNEL_ACTION_NONE);
	CHECK(channel.state == NINI_CHANNEL_ANNOUNCE);
	CHECK(nini_channel_tick(&channel, NULL, 4000) == NINI_CHANNEL_ACTION_APPLY_WAIT);
	CHECK(channel.state == NINI_CHANNEL_APPLY_WAIT);
	struct nini_channel_request second = make_request(2, 60, 84, 1);
	CHECK(nini_channel_begin(&channel, &second, 4001) == -EBUSY);
	return 0;
}

static int test_commit_generation_and_recovery_timeout_rollback(void)
{
	struct nini_channel channel;
	nini_channel_init(&channel);
	struct nini_channel_request request = make_request(5, 52, 84, 1);
	CHECK(nini_channel_begin(&channel, &request, 0) == 0);
	struct nini_channel_commit stale = commit(&request, 0, 3000);
	stale.generation--;
	nini_channel_on_commit(&channel, &stale);
	CHECK(channel.state == NINI_CHANNEL_ANNOUNCE);
	struct nini_channel_commit applied = commit(&request, 0, 3100);
	nini_channel_on_commit(&channel, &applied);
	CHECK(channel.state == NINI_CHANNEL_RECOVER);
	struct nini_channel_snapshot missing = snapshot(52, 0, 1);
	CHECK(nini_channel_tick(&channel, &missing, 13099) == NINI_CHANNEL_ACTION_NONE);
	CHECK(nini_channel_tick(&channel, &missing, 13100) == NINI_CHANNEL_ACTION_ROLLBACK);
	CHECK(channel.state == NINI_CHANNEL_ROLLBACK_ANNOUNCE);
	CHECK(channel.active.kind == NINI_CHANNEL_ROLLBACK);
	CHECK(channel.active.generation == 6 && channel.active.expected_home == 52);
	CHECK(channel.active.resolved_target == 84 && channel.active.encoded_target == 84);
	struct nini_channel_commit rollback = commit(&channel.active, 0, 13200);
	nini_channel_on_commit(&channel, &rollback);
	CHECK(channel.state == NINI_CHANNEL_ROLLBACK_RECOVER);
	struct nini_channel_snapshot recovered = snapshot(84, 1, 1);
	CHECK(nini_channel_tick(&channel, &recovered, 13201) == NINI_CHANNEL_ACTION_NONE);
	CHECK(channel.state == NINI_CHANNEL_IDLE);
	CHECK(channel.last_result == NINI_CHANNEL_RESULT_ROLLBACK_RECOVERED);
	return 0;
}

static int test_postcheck_pass_and_fail(void)
{
	struct nini_channel channel;
	nini_channel_init(&channel);
	struct nini_channel_request request = make_request(1, 52, 84, 1);
	CHECK(nini_channel_begin(&channel, &request, 0) == 0);
	struct nini_channel_commit applied = commit(&request, 0, 1000);
	nini_channel_on_commit(&channel, &applied);
	struct nini_channel_snapshot ready = snapshot(52, 1, 1);
	CHECK(nini_channel_tick(&channel, &ready, 1100) == NINI_CHANNEL_ACTION_REBASE);
	CHECK(channel.state == NINI_CHANNEL_POSTCHECK && channel.postcheck_need_baseline);
	CHECK(nini_channel_tick(&channel, &ready, 1100) == NINI_CHANNEL_ACTION_NONE);
	for (unsigned i = 1; i <= 10; i++) {
		ready.received[0] += 10;
		CHECK(nini_channel_tick(&channel, &ready, 1100 + i * 1000) == NINI_CHANNEL_ACTION_NONE);
	}
	CHECK(channel.state == NINI_CHANNEL_IDLE);
	CHECK(channel.last_result == NINI_CHANNEL_RESULT_POSTCHECK_PASSED);

	nini_channel_init(&channel);
	CHECK(nini_channel_begin(&channel, &request, 0) == 0);
	nini_channel_on_commit(&channel, &applied);
	CHECK(nini_channel_tick(&channel, &ready, 1100) == NINI_CHANNEL_ACTION_REBASE);
	CHECK(nini_channel_tick(&channel, &ready, 1100) == NINI_CHANNEL_ACTION_NONE);
	for (unsigned i = 1; i <= 9; i++) {
		ready.received[0] += 7;
		ready.gaps[0] += 3;
		CHECK(nini_channel_tick(&channel, &ready, 1100 + i * 1000) == NINI_CHANNEL_ACTION_NONE);
	}
	ready.received[0] += 7;
	ready.gaps[0] += 3;
	CHECK(nini_channel_tick(&channel, &ready, 11100) == NINI_CHANNEL_ACTION_ROLLBACK);
	CHECK(channel.last_result == NINI_CHANNEL_RESULT_POSTCHECK_FAILED);
	CHECK(channel.active.kind == NINI_CHANNEL_ROLLBACK);
	return 0;
}

static int test_postcheck_inconclusive_and_discontinuity(void)
{
	struct nini_channel channel;
	nini_channel_init(&channel);
	struct nini_channel_request request = make_request(1, 52, 84, 1);
	CHECK(nini_channel_begin(&channel, &request, 0) == 0);
	struct nini_channel_commit applied = commit(&request, 0, 1000);
	nini_channel_on_commit(&channel, &applied);
	struct nini_channel_snapshot ready = snapshot(52, 1, 1);
	CHECK(nini_channel_tick(&channel, &ready, 1100) == NINI_CHANNEL_ACTION_REBASE);
	CHECK(nini_channel_tick(&channel, &ready, 1100) == NINI_CHANNEL_ACTION_NONE);
	for (unsigned i = 1; i <= 10; i++) {
		CHECK(nini_channel_tick(&channel, &ready, 1100 + i * 1000) ==
		      (i == 10 ? NINI_CHANNEL_ACTION_ROLLBACK : NINI_CHANNEL_ACTION_NONE));
	}
	CHECK(channel.last_result == NINI_CHANNEL_RESULT_POSTCHECK_INCONCLUSIVE);

	nini_channel_init(&channel);
	CHECK(nini_channel_begin(&channel, &request, 0) == 0);
	nini_channel_on_commit(&channel, &applied);
	CHECK(nini_channel_tick(&channel, &ready, 1100) == NINI_CHANNEL_ACTION_REBASE);
	CHECK(nini_channel_tick(&channel, &ready, 1100) == NINI_CHANNEL_ACTION_NONE);
	ready.reset_epoch++;
	CHECK(nini_channel_tick(&channel, &ready, 2100) == NINI_CHANNEL_ACTION_ROLLBACK);
	CHECK(channel.last_result == NINI_CHANNEL_RESULT_POSTCHECK_INCONCLUSIVE);
	return 0;
}

static int test_required_masks_and_no_peers(void)
{
	struct nini_channel channel;
	nini_channel_init(&channel);
	struct nini_channel_request request = make_request(1, 52, 84, 0);
	CHECK(nini_channel_begin(&channel, &request, 0) == 0);
	struct nini_channel_commit applied = commit(&request, 0, 1000);
	nini_channel_on_commit(&channel, &applied);
	CHECK(channel.state == NINI_CHANNEL_IDLE);
	CHECK(channel.last_result == NINI_CHANNEL_RESULT_APPLIED_NO_PEERS);

	request = make_request(2, 52, 84, 3);
	CHECK(nini_channel_begin(&channel, &request, 2000) == 0);
	applied = commit(&request, 0, 3000);
	nini_channel_on_commit(&channel, &applied);
	struct nini_channel_snapshot one = snapshot(52, 1, 3);
	CHECK(nini_channel_tick(&channel, &one, 13000) == NINI_CHANNEL_ACTION_ROLLBACK);
	CHECK(channel.last_result == NINI_CHANNEL_RESULT_RECOVERY_TIMEOUT);
	CHECK(channel.active.required_mask == 3);
	return 0;
}

static int test_cancellation_and_stale_results(void)
{
	struct nini_channel channel;
	nini_channel_init(&channel);
	struct nini_channel_request request = make_request(1, 52, 84, 1);
	CHECK(nini_channel_begin(&channel, &request, 0) == 0);
	CHECK(nini_channel_cancel(&channel, 100));
	CHECK(channel.state == NINI_CHANNEL_CANCELLING);
	struct nini_channel_commit cancelled = commit(&request, -ECANCELED, 200);
	nini_channel_on_commit(&channel, &cancelled);
	CHECK(channel.state == NINI_CHANNEL_IDLE);
	CHECK(channel.last_result == NINI_CHANNEL_RESULT_CANCELLED);

	nini_channel_init(&channel);
	CHECK(nini_channel_begin(&channel, &request, 0) == 0);
	struct nini_channel_commit applied = commit(&request, 0, 1000);
	nini_channel_on_commit(&channel, &applied);
	CHECK(!nini_channel_cancel(&channel, 1100));
	CHECK(channel.state == NINI_CHANNEL_IDLE);
	CHECK(channel.last_result == NINI_CHANNEL_RESULT_APPLIED_UNVERIFIED);

	nini_channel_init(&channel);
	CHECK(nini_channel_begin(&channel, &request, 0) == 0);
	applied.kind = NINI_CHANNEL_ROLLBACK;
	nini_channel_on_commit(&channel, &applied);
	CHECK(channel.state == NINI_CHANNEL_ANNOUNCE);
	return 0;
}

static int test_failures_and_radio_fault(void)
{
	struct nini_channel channel;
	nini_channel_init(&channel);
	struct nini_channel_request request = make_request(1, 52, 84, 1);
	request.origin = NINI_CHANNEL_AUTO;
	CHECK(nini_channel_begin(&channel, &request, 0) == 0);
	struct nini_channel_commit failed = commit(&request, -EIO, 1000);
	failed.radio_fault = true;
	nini_channel_on_commit(&channel, &failed);
	CHECK(channel.state == NINI_CHANNEL_RADIO_FAULT);
	CHECK(channel.last_result == NINI_CHANNEL_RESULT_RADIO_FAULT);
	CHECK(nini_channel_begin(&channel, &request, 2000) == -EBUSY);

	nini_channel_init(&channel);
	CHECK(nini_channel_begin(&channel, &request, 0) == 0);
	struct nini_channel_commit applied = commit(&request, 0, 1000);
	nini_channel_on_commit(&channel, &applied);
	struct nini_channel_snapshot wrong_home = snapshot(84, 1, 1);
	CHECK(nini_channel_tick(&channel, &wrong_home, 1100) == NINI_CHANNEL_ACTION_NONE);
	CHECK(channel.state == NINI_CHANNEL_RADIO_FAULT);
	return 0;
}

int main(void)
{
	if (test_begin_and_fixed_announce()
	    || test_commit_generation_and_recovery_timeout_rollback()
	    || test_postcheck_pass_and_fail()
	    || test_postcheck_inconclusive_and_discontinuity()
	    || test_required_masks_and_no_peers()
	    || test_cancellation_and_stale_results()
	    || test_failures_and_radio_fault()) {
		return 1;
	}
	printf("nini_channel: all tests passed\n");
	return 0;
}
