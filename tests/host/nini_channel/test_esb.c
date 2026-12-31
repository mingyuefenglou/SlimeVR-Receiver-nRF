/* Fixture tests appended after production extraction (see run_esb.py). */
static struct esb_nini_migration_result cb_result;
static int cb_count;
static int done_count;
static bool done_last;
static void record_result(const struct esb_nini_migration_result *r)
{
	cb_result = *r;
	cb_count++;
}
static void record_done(bool ok)
{
	done_last = ok;
	done_count++;
}

static void reset_fixture(void)
{
	fixture_now = 1000;
	memset(&radio_operation_busy, 0, sizeof(radio_operation_busy));
	radio_startup_state = ESB_RADIO_READY;
	nini_migration_hold = 0;
	atomic_set(&nini_relay_auto_pause, 0);
	tdma_shadow_desired_mask = 1;
	tdma_shadow_pending_join_mask = 0;
	tdma_shadow_pending_leave_mask = 0;
	test_all_state_valid = 0;
	test_all_enabled = 0;
	esb_radio_fault = false;
	tdma_cap_level = 0;
	tdma_published_cap_level = 0;
	tdma_config_epoch = 4;
	tdma_active_mask = 1;
	auto_loss_reset_epoch = 3;
	decision_ready_mask = 1;
	tracker_roster_revision = 7;
	esb_pairing = false;
	esb_clearing = false;
	receiver_rf_channel = ESB_RF_CHANNEL_DEFAULT;
	stored_trackers = 1;
	memset(stored_tracker_addr, 0, sizeof(stored_tracker_addr));
	stored_tracker_addr[0] = 1;
	nini_migration_result_cb = NULL;
	channel_change_done_cb = NULL;
	pending_channel = 0;
	channel_command = 0;
	channel_target_mask = 0;
	channel_change_automatic = false;
	channel_change_nini = false;
	channel_change_required_mask = 0;
	channel_change_roster_revision = 0;
	channel_change_nini_origin = 0;
	channel_change_nini_kind = 0;
	channel_change_resolved_target = 0;
	channel_change_cancel_generation = 0;
	channel_change_committed_at_ms = 0;
	channel_change_generation = 0;
	channel_change_old_home = 0;
	atomic_set(&channel_change_pending, 0);
	channel_change_timeout = 0;
	fixture_rx_running = true;
	fixture_ota_relay = false;
	fixture_receiver_ota = false;
	fixture_collect = false;
	fixture_batch = false;
	fixture_abort_pending = false;
	fixture_loss_idle = true;
	tdma_active_mask = 1;
	decision_ready_mask = 1;
	receiver_rf_channel = ESB_RF_CHANNEL_DEFAULT;
	tdma_cap_level = 0;
	tdma_published_cap_level = 0;
	fixture_physical = 84;
	fixture_durable = ESB_RF_CHANNEL_DEFAULT;
	fixture_fail_store = false;
	fixture_auto_enabled = false;
	memset(&fixture_snap, 0, sizeof(fixture_snap));
	fixture_snap.active_mask = 1;
	fixture_snap.ready_mask = 1;
	fixture_snap.home = 84;
	fixture_snap.eligible = true;
	fixture_snap.reset_epoch = 3;
	fixture_snap.layout_epoch = 4;
	cb_count = 0;
	done_count = 0;
	done_last = false;
	memset(&cb_result, 0, sizeof(cb_result));
}

static struct esb_nini_migration_request make_esb_request(void)
{
	return (struct esb_nini_migration_request){
		.generation = 9,
		.roster_revision = 7,
		.required_mask = 1,
		.kind = NINI_CHANNEL_FORWARD,
		.origin = NINI_CHANNEL_TEST,
		.command = NINI_CHANNEL_SET,
		.encoded_target = 52,
		.expected_home = 84,
		.resolved_target = 52,
	};
}

static bool has_bit(const struct esb_nini_reject_info *rej, uint32_t bit)
{
	return (rej->reason_bits & bit) != 0;
}

static void test_reject_bits(void)
{
	struct esb_nini_migration_request req = make_esb_request();
	struct esb_nini_reject_info rej;

	reset_fixture();
	assert(esb_nini_channel_request(&req, &rej) == 0);
	assert(rej.reason_bits == 0 && rej.stage == NINI_REJECT_STAGE_NONE);
	assert(channel_change_pending && channel_change_nini);
	assert(channel_command == ESB_PONG_FLAG_SET_CHANNEL);
	assert(channel_change_nini_kind == NINI_CHANNEL_FORWARD);

	reset_fixture();
	test_all_state_valid = 1;
	test_all_enabled = 1;
	assert(esb_nini_channel_request(&req, &rej) == -EBUSY);
	assert(has_bit(&rej, ESB_NINI_R_TEST_ALL));
	assert(!has_bit(&rej, ESB_NINI_R_INELIGIBLE));
	assert(rej.stage == NINI_REJECT_STAGE_SNAPSHOT);
	assert(!channel_change_pending);

	reset_fixture();
	tdma_cap_level = 1;
	tdma_published_cap_level = 0;
	assert(esb_nini_channel_request(&req, &rej) == -EBUSY);
	assert(has_bit(&rej, ESB_NINI_R_CAP_PENDING) && rej.stage == NINI_REJECT_STAGE_SNAPSHOT);

	reset_fixture();
	tdma_active_mask = 3;
	assert(esb_nini_channel_request(&req, &rej) == -EBUSY);
	assert(has_bit(&rej, ESB_NINI_R_MASK_TRANSIENT));

	reset_fixture();
	tdma_shadow_pending_join_mask = 2;
	assert(esb_nini_channel_request(&req, &rej) == -EBUSY);
	assert(has_bit(&rej, ESB_NINI_R_MASK_TRANSIENT));

	reset_fixture();
	tdma_shadow_pending_leave_mask = 2;
	assert(esb_nini_channel_request(&req, &rej) == -EBUSY);
	assert(has_bit(&rej, ESB_NINI_R_MASK_TRANSIENT));

	reset_fixture();
	req.roster_revision = 6;
	assert(esb_nini_channel_request(&req, &rej) == -EBUSY);
	assert(has_bit(&rej, ESB_NINI_R_ROSTER_CHANGED));
	req.roster_revision = 7;

	reset_fixture();
	req.expected_home = 52;
	assert(esb_nini_channel_request(&req, &rej) == -EBUSY);
	assert(has_bit(&rej, ESB_NINI_R_HOME_MISMATCH));
	req.expected_home = 84;

	reset_fixture();
	fixture_loss_idle = false;
	assert(esb_nini_channel_request(&req, &rej) == -EBUSY);
	assert(has_bit(&rej, ESB_NINI_R_INELIGIBLE));

	reset_fixture();
	radio_startup_state = ESB_RADIO_STARTING;
	assert(esb_nini_channel_request(&req, &rej) == -EBUSY);
	assert(has_bit(&rej, ESB_NINI_R_STARTUP));
	radio_startup_state = ESB_RADIO_READY;

	reset_fixture();
	esb_radio_fault = true;
	assert(esb_nini_channel_request(&req, &rej) == -EBUSY);
	assert(has_bit(&rej, ESB_NINI_R_RADIO_FAULT));
	esb_radio_fault = false;

	reset_fixture();
	radio_operation_busy = 1;
	assert(esb_nini_channel_request(&req, &rej) == -EBUSY);
	assert(has_bit(&rej, ESB_NINI_R_RADIO_OP_BUSY));
	radio_operation_busy = 0;

	reset_fixture();
	esb_pairing = true;
	assert(esb_nini_channel_request(&req, &rej) == -EBUSY);
	assert(has_bit(&rej, ESB_NINI_R_PAIRING));
	esb_pairing = false;

	reset_fixture();
	fixture_collect = true;
	assert(esb_nini_channel_request(&req, &rej) == -EBUSY);
	assert(has_bit(&rej, ESB_NINI_R_OTA_RAW));
	fixture_collect = false;

	/* rollback：跳过 eligible/cap_pending/op_busy/mask/roster 软门 */
	reset_fixture();
	fixture_loss_idle = false;
	tdma_cap_level = 1;
	tdma_published_cap_level = 0;
	tdma_active_mask = 3;
	tdma_shadow_pending_leave_mask = 2;
	tracker_roster_revision = 99;
	req.kind = NINI_CHANNEL_ROLLBACK;
	req.roster_revision = 7;
	req.command = NINI_CHANNEL_CLEAR;
	req.encoded_target = 0xFF;
	req.resolved_target = 84;
	req.expected_home = 84;
	assert(esb_nini_channel_request(&req, &rej) == 0);
	assert(channel_change_pending && channel_change_nini_kind == NINI_CHANNEL_ROLLBACK);
	assert(channel_change_roster_revision == 99);

	/* 真实射频占用仍由 channel_change_start 的原子闸硬拒（bts=RADIO_OP_BUSY） */
	reset_fixture();
	radio_operation_busy = 1;
	req.kind = NINI_CHANNEL_ROLLBACK;
	assert(esb_nini_channel_request(&req, &rej) == -EBUSY);
	assert(has_bit(&rej, ESB_NINI_R_RADIO_OP_BUSY)
	       && rej.stage == NINI_REJECT_STAGE_START);
	radio_operation_busy = 0;

	/* rollback 仍受物理硬门约束 */
	reset_fixture();
	esb_radio_fault = true;
	req.kind = NINI_CHANNEL_ROLLBACK;
	assert(esb_nini_channel_request(&req, &rej) == -EBUSY);
	assert(has_bit(&rej, ESB_NINI_R_RADIO_FAULT));
	esb_radio_fault = false;

	reset_fixture();
	fixture_receiver_ota = true;
	req.kind = NINI_CHANNEL_ROLLBACK;
	assert(esb_nini_channel_request(&req, &rej) == -EBUSY);
	assert(has_bit(&rej, ESB_NINI_R_OTA_RAW));
	fixture_receiver_ota = false;
}

static void test_quad_validation(void)
{
	struct esb_nini_migration_request req = make_esb_request();
	struct esb_nini_reject_info rej;

	reset_fixture();
	req.encoded_target = 0xFF;
	assert(esb_nini_channel_request(&req, &rej) == -EINVAL);
	assert(has_bit(&rej, ESB_NINI_R_BAD_TUPLE)
	       && rej.stage == NINI_REJECT_STAGE_PARAM);

	reset_fixture();
	req = make_esb_request();
	req.command = NINI_CHANNEL_CLEAR;
	req.encoded_target = 52;
	req.resolved_target = 84;
	assert(esb_nini_channel_request(&req, &rej) == -EINVAL);
	assert(has_bit(&rej, ESB_NINI_R_BAD_TUPLE));

	reset_fixture();
	req = make_esb_request();
	req.generation = 0;
	assert(esb_nini_channel_request(&req, &rej) == -EINVAL);
	assert(has_bit(&rej, ESB_NINI_R_BAD_PARAM));

	reset_fixture();
	req = make_esb_request();
	req.command = 9;
	assert(esb_nini_channel_request(&req, &rej) == -EINVAL);
	assert(has_bit(&rej, ESB_NINI_R_BAD_PARAM));

	/* 合法 ch0：encoded=128 wire=0（由 adapter 四元组产生的 encoded） */
	reset_fixture();
	req = make_esb_request();
	req.resolved_target = 0;
	req.encoded_target = 128;
	assert(esb_nini_channel_request(&req, &rej) == 0);
}

static void test_channel_change_start_guard_and_hold(void)
{
	reset_fixture();
	struct channel_change_spec bad = {
		.encoded = 0xFF,
		.command = ESB_PONG_FLAG_SET_CHANNEL,
		.expected_home = 84,
		.resolved_target = 84,
		.manual = true,
	};
	assert(channel_change_start(&bad) == -EINVAL);
	assert(!channel_change_pending && radio_operation_busy == 0);

	bad.command = 0x55;
	assert(channel_change_start(&bad) == -EINVAL);

	/* hold 拦住外部 begin，但不拦 NINI 自己的 channel_change_start */
	reset_fixture();
	esb_nini_set_migration_hold(true);
	assert(esb_radio_operation_begin() == -EBUSY);
	assert(radio_operation_busy == 0);
	assert(esb_radio_tracker_ota_begin() == 0);
	esb_radio_operation_end();
	struct channel_change_spec good = {
		.encoded = 52,
		.command = ESB_PONG_FLAG_SET_CHANNEL,
		.expected_home = 84,
		.resolved_target = 52,
		.manual = true,
		.nini = true,
		.generation = 3,
		.required_mask = 1,
		.roster_revision = 7,
	};
	assert(channel_change_start(&good) == 0);
	assert(channel_change_pending && radio_operation_busy != 0);
	esb_radio_operation_end();
	channel_change_pending = 0;
	esb_nini_set_migration_hold(false);
	assert(esb_radio_operation_begin() == 0);
	esb_radio_operation_end();
}

static void test_poll_outcomes_and_cancel(void)
{
	struct esb_nini_migration_request req = make_esb_request();
	struct esb_nini_reject_info rej;

	/* 正常 commit：deliver COMMIT outcome 且物理/持久一致 */
	reset_fixture();
	esb_set_nini_migration_result_cb(record_result);
	channel_change_done_cb = record_done;
	req.encoded_target = 52;
	assert(esb_nini_channel_request(&req, &rej) == 0);
	fixture_now = channel_change_timeout;
	channel_change_poll();
	assert(cb_count == 1 && cb_result.outcome == NINI_CHANNEL_ESB_COMMIT);
	assert(cb_result.commit_errno == 0 && cb_result.actual_home == 52);
	assert(fixture_physical == 52 && fixture_durable == 52);
	assert(done_count == 1 && done_last && radio_operation_busy == 0);
	assert(!channel_change_pending);

	/* 坏 pending SET（防御）：拒绝 apply 且以 -EINVAL 交付 */
	reset_fixture();
	esb_set_nini_migration_result_cb(record_result);
	channel_change_done_cb = record_done;
	assert(esb_nini_channel_request(&req, &rej) == 0);
	pending_channel = 0xFF;
	channel_command = ESB_PONG_FLAG_SET_CHANNEL;
	fixture_now = channel_change_timeout;
	channel_change_poll();
	assert(cb_count == 1 && cb_result.outcome == NINI_CHANNEL_ESB_COMMIT);
	assert(cb_result.commit_errno == -EINVAL);
	assert(fixture_physical == 84 && fixture_durable == ESB_RF_CHANNEL_DEFAULT);
	assert(done_count == 1 && !done_last && radio_operation_busy == 0);

	/* 用户取消 pre-apply：outcome=CANCEL_USER，errno=-ECANCELED */
	reset_fixture();
	esb_set_nini_migration_result_cb(record_result);
	assert(esb_nini_channel_request(&req, &rej) == 0);
	assert(esb_nini_channel_cancel(req.generation));
	assert(!esb_nini_channel_cancel(req.generation + 1));
	channel_change_poll();
	assert(cb_count == 1 && cb_result.outcome == NINI_CHANNEL_ESB_CANCEL_USER);
	assert(cb_result.commit_errno == -ECANCELED && fixture_physical == 84);
	assert(radio_operation_busy == 0 && !channel_change_pending);

	/* roster 变化：forward 取消为 ABORT_ROSTER；rollback 豁免 */
	reset_fixture();
	esb_set_nini_migration_result_cb(record_result);
	assert(esb_nini_channel_request(&req, &rej) == 0);
	tracker_roster_revision = 8;
	channel_change_poll();
	assert(cb_count == 1 && cb_result.outcome == NINI_CHANNEL_ESB_ABORT_ROSTER);
	assert(fixture_physical == 84 && !channel_change_pending);

	reset_fixture();
	esb_set_nini_migration_result_cb(record_result);
	req.kind = NINI_CHANNEL_ROLLBACK;
	req.command = NINI_CHANNEL_CLEAR;
	req.encoded_target = 0xFF;
	req.resolved_target = 84;
	assert(esb_nini_channel_request(&req, &rej) == 0);
	tracker_roster_revision = 8;
	channel_change_poll();
	assert(cb_count == 0 && channel_change_pending);
	fixture_now = channel_change_timeout;
	channel_change_poll();
	assert(cb_count == 1 && cb_result.outcome == NINI_CHANNEL_ESB_COMMIT);
	assert(cb_result.commit_errno == 0 && fixture_physical == 84);

	reset_fixture();
	esb_set_nini_migration_result_cb(record_result);
	assert(esb_nini_channel_request(&req, &rej) == 0);
	assert(!esb_nini_channel_cancel(0)); /* gen 0 永不匹配 */
	assert(channel_change_pending);
	channel_change_pending = 0; /* cleanup without callback */
}

static void test_diag_and_rollback_request_fields(void)
{
	reset_fixture();
	tdma_active_mask = 5;
	tdma_shadow_desired_mask = 7;
	decision_ready_mask = 5;
	tdma_shadow_pending_join_mask = 2;
	tdma_shadow_pending_leave_mask = 8;
	tdma_cap_level = 2;
	tdma_published_cap_level = 1;
	receiver_rf_channel = 128;
	tracker_roster_revision = 42;
	auto_loss_reset_epoch = 11;
	fixture_loss_idle = true;
	radio_startup_state = ESB_RADIO_READY;
	struct esb_nini_diag_info d;
	esb_nini_get_diag_info(&d);
	assert(d.active_mask == 5 && d.desired_mask == 7 && d.ready_mask == 5);
	assert(d.pending_join_mask == 2 && d.pending_leave_mask == 8);
	assert(d.home == 0 && d.cap_level == 2 && d.published_cap_level == 1);
	assert(d.cap_pending == 1 && d.eligible == 1 && d.radio_fault == 0);
	assert(d.startup_state == ESB_RADIO_READY && d.roster_revision == 42);
	assert(d.reset_epoch == 11);
	assert(esb_get_receiver_channel_stored() == 128);
	assert(esb_nini_roster_revision() == 42);
	assert(!esb_nini_radio_fault() && esb_nini_radio_startup_state() == ESB_RADIO_READY);
}

static void test_relay_auto_pause_atomic(void)
{
	reset_fixture();
	assert(atomic_get(&nini_relay_auto_pause) == 0);
	esb_nini_set_relay_auto_pause(true);
	assert(atomic_get(&nini_relay_auto_pause) == 1);
	esb_nini_set_relay_auto_pause(true);
	assert(atomic_get(&nini_relay_auto_pause) == 1);
	esb_nini_set_relay_auto_pause(false);
	assert(atomic_get(&nini_relay_auto_pause) == 0);
	esb_nini_set_relay_auto_pause(false);
	assert(atomic_get(&nini_relay_auto_pause) == 0);
	/* 无 CONFIG_RELAY 构建：force getter 恒 false */
	assert(!esb_nini_relay_force_active());
}

int main(void)
{
	test_reject_bits();
	test_quad_validation();
	test_channel_change_start_guard_and_hold();
	test_poll_outcomes_and_cancel();
	test_diag_and_rollback_request_fields();
	test_relay_auto_pause_atomic();
	printf("nini_channel_esb: all tests passed\n");
	return 0;
}
