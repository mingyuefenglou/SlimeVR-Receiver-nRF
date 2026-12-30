/*
 * nini_channel — NiNi_Slime_5883 receiver 换信道迁移事务纯逻辑（H1b0）。
 *
 * 只做状态、掩码、时间与失败判定；不包含 Zephyr、RADIO、NVS、GPIO、日志、
 * 互斥锁或阻塞。ESB 适配层负责固定 3 秒通告、channel_apply、loss snapshot
 * 与 console/HID 发布。旧 SET/CLEAR 空口格式保持不变。
 *
 * 四元组不变式（前向与回滚必须同时满足）：
 *   SET   : encoded_target = encode(resolved), wire = resolved (0..100),
 *           encoded != 0xFF（ch0 时 encoded=128, wire=0）。
 *   CLEAR : encoded_target = 0xFF, wire = 0, resolved = default_home。
 * 回滚由最初存储字节 old_stored 经 nini_quad_from_stored 重建，保证 receiver
 * 与 tracker 最终回到同一物理/存储语义。
 */
#ifndef CONNECTION_NINI_CHANNEL_H
#define CONNECTION_NINI_CHANNEL_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define NINI_CHANNEL_ANNOUNCE_MS 3000
#define NINI_CHANNEL_RECOVER_MS 10000
#define NINI_CHANNEL_POSTCHECK_MIN_FRAMES 100
#define NINI_CHANNEL_POSTCHECK_MAX_LOSS_PCT 20
#define NINI_CHANNEL_POSTCHECK_SAMPLE_MIN_MS 900
#define NINI_CHANNEL_POSTCHECK_SAMPLE_MAX_MS 1800
#define NINI_CHANNEL_POSTCHECK_MAX_INVALID_MS 3000
#define NINI_CHANNEL_POSTCHECK_WALL_MS 20000
#define NINI_CHANNEL_POSTCHECK_HITS_REQUIRED 9
#define NINI_CHANNEL_APPLY_WATCHDOG_MS 4000
#define NINI_CHANNEL_CANCEL_GRACE_MS 1500
#define NINI_CHANNEL_ROLLBACK_RETRY_MS 200
#define NINI_CHANNEL_ROLLBACK_START_BUDGET_MS 5000
#define NINI_CHANNEL_UNREGISTERED_GUARD_MS 5000

#define NINI_RF_STORED_DEFAULT 0xFFU
#define NINI_RF_STORED_ZERO 128U

enum nini_channel_state {
	NINI_CHANNEL_IDLE,
	NINI_CHANNEL_ANNOUNCE,
	NINI_CHANNEL_APPLY_WAIT,
	NINI_CHANNEL_RECOVER,
	NINI_CHANNEL_POSTCHECK,
	NINI_CHANNEL_ROLLBACK_ANNOUNCE,
	NINI_CHANNEL_ROLLBACK_APPLY,
	NINI_CHANNEL_ROLLBACK_RECOVER,
	NINI_CHANNEL_CANCELLING,
	NINI_CHANNEL_RADIO_FAULT,
};

enum nini_channel_kind {
	NINI_CHANNEL_FORWARD,
	NINI_CHANNEL_ROLLBACK,
};

enum nini_channel_origin {
	NINI_CHANNEL_MANUAL,
	NINI_CHANNEL_TEST,
	NINI_CHANNEL_AUTO,
};

enum nini_channel_command {
	NINI_CHANNEL_SET,
	NINI_CHANNEL_CLEAR,
};

enum nini_channel_result {
	NINI_CHANNEL_RESULT_NONE,
	NINI_CHANNEL_RESULT_APPLIED,
	NINI_CHANNEL_RESULT_APPLIED_NO_PEERS,
	NINI_CHANNEL_RESULT_RECOVERED,
	NINI_CHANNEL_RESULT_POSTCHECK_PASSED,
	NINI_CHANNEL_RESULT_POSTCHECK_FAILED,
	NINI_CHANNEL_RESULT_POSTCHECK_INCONCLUSIVE,
	NINI_CHANNEL_RESULT_RECOVERY_TIMEOUT,
	NINI_CHANNEL_RESULT_ROLLBACK_RECOVERED,
	NINI_CHANNEL_RESULT_CANCELLED,
	NINI_CHANNEL_RESULT_APPLIED_UNVERIFIED,
	NINI_CHANNEL_RESULT_ROLLBACK_UNVERIFIED,
	NINI_CHANNEL_RESULT_COMMIT_FAILED,
	NINI_CHANNEL_RESULT_ROLLBACK_FAILED,
	NINI_CHANNEL_RESULT_RADIO_FAULT,
	NINI_CHANNEL_RESULT_ADMISSION_REJECTED,
	NINI_CHANNEL_RESULT_COMMIT_TIMEOUT,
	NINI_CHANNEL_RESULT_COMMIT_HOME_MISMATCH,
	NINI_CHANNEL_RESULT_HOME_CHANGED_ABORT,
	NINI_CHANNEL_RESULT_ROLLBACK_RECOVER_TIMEOUT,
};

enum nini_channel_cancel_origin {
	NINI_CHANNEL_CANCEL_NONE = 0,
	NINI_CHANNEL_CANCEL_USER_OFF,
	NINI_CHANNEL_CANCEL_BUSINESS,
	NINI_CHANNEL_CANCEL_ROSTER,
	NINI_CHANNEL_CANCEL_WATCHDOG,
	NINI_CHANNEL_CANCEL_HOME_CHANGED,
};

/* ESB 在 apply 前取消/中止或真正执行 channel_apply 的结果分类。 */
enum nini_channel_esb_outcome {
	NINI_CHANNEL_ESB_COMMIT = 0,
	NINI_CHANNEL_ESB_CANCEL_USER,
	NINI_CHANNEL_ESB_ABORT_ROSTER,
	NINI_CHANNEL_ESB_ABORT_ERROR,
};

enum nini_channel_action {
	NINI_CHANNEL_ACTION_NONE,
	NINI_CHANNEL_ACTION_APPLY_WAIT,
	NINI_CHANNEL_ACTION_REBASE,
	NINI_CHANNEL_ACTION_ROLLBACK,
	NINI_CHANNEL_ACTION_CANCEL_ESB,
};

/* ---- 拒绝/诊断 POD（纯数值，供 esb.h / adapter / console 共用） ---- */
enum nini_reject_stage {
	NINI_REJECT_STAGE_NONE = 0,
	NINI_REJECT_STAGE_PARAM,
	NINI_REJECT_STAGE_ADAPTER,
	NINI_REJECT_STAGE_SNAPSHOT,
	NINI_REJECT_STAGE_START,
};

#define ESB_NINI_R_BAD_PARAM       (1u << 0)
#define ESB_NINI_R_BAD_TUPLE       (1u << 1)
#define ESB_NINI_R_RADIO_FAULT     (1u << 2)
#define ESB_NINI_R_STARTUP         (1u << 3)
#define ESB_NINI_R_RADIO_OP_BUSY   (1u << 4)
#define ESB_NINI_R_MIGRATION_HOLD  (1u << 5)
#define ESB_NINI_R_PAIRING         (1u << 6)
#define ESB_NINI_R_OTA_RAW         (1u << 7)
#define ESB_NINI_R_TEST_ALL        (1u << 8)
#define ESB_NINI_R_CAP_PENDING     (1u << 9)
#define ESB_NINI_R_HOME_MISMATCH   (1u << 10)
#define ESB_NINI_R_ROSTER_CHANGED  (1u << 11)
#define ESB_NINI_R_MASK_TRANSIENT  (1u << 12)
#define ESB_NINI_R_NO_ACTIVE_PEERS (1u << 13)
#define ESB_NINI_R_RELAY_GUARD     (1u << 14)
#define ESB_NINI_R_STATE_ACTIVE    (1u << 15)
#define ESB_NINI_R_AUTO_LIMIT      (1u << 16)
#define ESB_NINI_R_START_REFUSED   (1u << 17)
#define ESB_NINI_R_INELIGIBLE      (1u << 18)

struct esb_nini_reject_info {
	uint32_t reason_bits;
	uint16_t active_mask;
	uint16_t desired_mask;
	uint16_t ready_mask;
	uint16_t pending_join_mask;
	uint16_t pending_leave_mask;
	uint8_t stage;
	uint8_t home;
	uint8_t cap_level;
	uint8_t published_cap_level;
	uint8_t radio_op_busy;
	uint8_t relay_busy;
	uint8_t pairing;
	int start_err;
};

struct esb_nini_diag_info {
	uint16_t active_mask;
	uint16_t desired_mask;
	uint16_t ready_mask;
	uint16_t pending_join_mask;
	uint16_t pending_leave_mask;
	uint8_t home;
	uint8_t cap_level;
	uint8_t published_cap_level;
	uint8_t cap_pending;
	uint8_t eligible;
	uint8_t radio_fault;
	uint8_t startup_state;
	uint8_t layout_epoch;
	uint32_t roster_revision;
	uint32_t reset_epoch;
};

/* ---- RF 存储字节编解码与四元组（与 esb.h 的 inline 完全一致） ---- */
static inline uint8_t nini_rf_encode(uint8_t channel)
{
	return channel == 0 ? NINI_RF_STORED_ZERO : channel;
}

static inline uint8_t nini_rf_decode(uint8_t stored)
{
	if (stored == NINI_RF_STORED_ZERO) {
		return 0;
	}
	if (stored == NINI_RF_STORED_DEFAULT || stored == 0 || stored > 100) {
		return NINI_RF_STORED_DEFAULT;
	}
	return stored;
}

static inline uint8_t nini_rf_resolve(uint8_t decoded, uint8_t default_home)
{
	return decoded == NINI_RF_STORED_DEFAULT ? default_home : decoded;
}

struct nini_channel_quad {
	uint8_t command;
	uint8_t encoded_target;
	uint8_t wire_channel;
	uint8_t resolved_target;
};

static inline struct nini_channel_quad nini_quad_set(uint8_t ch, uint8_t default_home)
{
	(void)default_home;
	return (struct nini_channel_quad){
		.command = NINI_CHANNEL_SET,
		.encoded_target = nini_rf_encode(ch),
		.wire_channel = ch,
		.resolved_target = ch,
	};
}

static inline struct nini_channel_quad nini_quad_clear(uint8_t default_home)
{
	return (struct nini_channel_quad){
		.command = NINI_CHANNEL_CLEAR,
		.encoded_target = NINI_RF_STORED_DEFAULT,
		.wire_channel = 0,
		.resolved_target = default_home,
	};
}

static inline struct nini_channel_quad nini_quad_from_stored(uint8_t stored,
							     uint8_t default_home)
{
	uint8_t decoded = nini_rf_decode(stored);
	if (decoded == NINI_RF_STORED_DEFAULT) {
		return nini_quad_clear(default_home);
	}
	return nini_quad_set(decoded, default_home);
}

static inline bool nini_quad_valid(const struct nini_channel_quad *quad,
				   uint8_t default_home)
{
	if (quad->resolved_target > 100 || default_home > 100) {
		return false;
	}
	if (quad->command == NINI_CHANNEL_SET) {
		return quad->encoded_target == nini_rf_encode(quad->resolved_target)
			&& quad->wire_channel == quad->resolved_target;
	}
	if (quad->command == NINI_CHANNEL_CLEAR) {
		return quad->encoded_target == NINI_RF_STORED_DEFAULT
			&& quad->wire_channel == 0 && quad->resolved_target == default_home;
	}
	return false;
}

struct nini_channel_request {
	uint32_t generation;
	uint32_t roster_revision;
	uint32_t required_mask;
	uint8_t command;
	uint8_t encoded_target;
	uint8_t wire_channel;
	uint8_t expected_home;
	uint8_t resolved_target;
	uint8_t old_stored;      /* 事务开始时 receiver_rf_channel 原始 NVS 字节 */
	uint8_t default_home;    /* CONFIG_RADIO_RF_CHANNEL（纯层不直接引用 Kconfig） */
	uint8_t kind;
	uint8_t origin;
};

struct nini_channel_commit {
	uint32_t generation;
	uint32_t roster_revision;
	uint32_t reset_epoch;
	uint8_t kind;
	uint8_t expected_home;
	uint8_t resolved_target;
	uint8_t actual_home;
	uint8_t layout_epoch;
	uint8_t outcome;
	int commit_errno;
	int64_t committed_at_ms;
	bool radio_fault;
};

struct nini_channel_snapshot {
	uint32_t received[16];
	uint32_t gaps[16];
	uint32_t active_mask;
	uint32_t ready_mask;
	uint32_t reset_epoch;
	uint32_t roster_revision;
	uint8_t layout_epoch;
	uint8_t home;
	bool cap_pending;
	bool eligible;
	bool radio_fault;
};

struct nini_channel {
	enum nini_channel_state state;
	enum nini_channel_result last_result;
	enum nini_channel_result root_result;
	struct nini_channel_request active;
	uint8_t cancel_origin;
	bool esb_registered;
	bool watchdog_timeout_active;
	int64_t state_since_ms;
	int64_t announced_at_ms;
	int64_t committed_at_ms;
	int64_t recovered_at_ms;
	uint32_t commit_reset_epoch;
	uint32_t commit_layout_epoch;
	uint32_t commit_roster_revision;
	uint32_t recovered_mask;
	bool cancel_requested;
	bool latched_auto;
	bool postcheck_need_baseline;
	struct nini_channel_snapshot postcheck_previous;
	unsigned postcheck_count;
	int64_t postcheck_sampled_ms;
	uint16_t postcheck_hits[16];
	uint32_t pc_received_total;
	uint32_t pc_gaps_total;
	int64_t postcheck_last_tick_ms;
	int64_t postcheck_invalid_ms;
	uint8_t last_observed_home;
	int64_t rollback_retry_ms;
	int64_t rollback_first_attempt_ms;
	uint8_t rollback_start_attempts;
};

void nini_channel_init(struct nini_channel *channel);
/* RADIO_FAULT 不算活动事务（可 off 清软件态；begin 亦允许从残留态开始）。 */
bool nini_channel_is_active(const struct nini_channel *channel);
int nini_channel_begin(struct nini_channel *channel,
		       const struct nini_channel_request *request, int64_t now);
/* ESB 已接受 pending 登记：开始通告计时。 */
void nini_channel_esb_registered(struct nini_channel *channel, uint32_t generation,
				 int64_t now);
/* 返回是否受理了该回调（false = 旧代/异类/无关迟到回调，不改状态）。 */
bool nini_channel_on_commit(struct nini_channel *channel,
			    const struct nini_channel_commit *commit, int64_t now_ms);
/* true = 需要适配层向 ESB 发出同代 cancel；false = 已提交/无需射频取消。 */
bool nini_channel_cancel(struct nini_channel *channel, int64_t now);
bool nini_channel_cancel_ex(struct nini_channel *channel, int64_t now, uint8_t origin);
void nini_channel_radio_fault(struct nini_channel *channel);
/* 前向 ESB 准入失败（未开始通告）不伪装成目标质量失败；回滚不走这里。 */
void nini_channel_admission_failed(struct nini_channel *channel, uint32_t generation);
enum nini_channel_action nini_channel_tick(struct nini_channel *channel,
					   const struct nini_channel_snapshot *snapshot,
					   int64_t now);
const char *nini_channel_state_name(enum nini_channel_state state);
const char *nini_channel_result_name(enum nini_channel_result result);
const char *nini_channel_cancel_origin_name(enum nini_channel_cancel_origin origin);

#ifdef __cplusplus
}
#endif

#endif /* CONNECTION_NINI_CHANNEL_H */
