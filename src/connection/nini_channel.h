/*
 * nini_channel — NiNi_Slime_5883 receiver 换信道迁移事务纯逻辑（H1b0）。
 *
 * 只做状态、掩码、时间与失败判定；不包含 Zephyr、RADIO、NVS、GPIO、日志、
 * 互斥锁或阻塞。ESB 适配层负责固定 3 秒通告、channel_apply、loss snapshot
 * 与 console/HID 发布。旧 SET/CLEAR 空口格式保持不变。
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
#define NINI_CHANNEL_POSTCHECK_MS 10000
#define NINI_CHANNEL_POSTCHECK_INTERVAL_MS 1000
#define NINI_CHANNEL_POSTCHECK_JITTER_MS 500
#define NINI_CHANNEL_POSTCHECK_MIN_FRAMES 100
#define NINI_CHANNEL_POSTCHECK_MAX_LOSS_PCT 20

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
};

enum nini_channel_action {
	NINI_CHANNEL_ACTION_NONE,
	NINI_CHANNEL_ACTION_APPLY_WAIT,
	NINI_CHANNEL_ACTION_REBASE,
	NINI_CHANNEL_ACTION_ROLLBACK,
};

struct nini_channel_request {
	uint32_t generation;
	uint32_t roster_revision;
	uint32_t announce_mask;
	uint32_t required_mask;
	uint8_t command;
	uint8_t encoded_target;
	uint8_t expected_home;
	uint8_t resolved_target;
	uint8_t old_encoded;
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
	uint8_t layout_epoch;
	uint8_t home;
	bool cap_pending;
	bool eligible;
};

struct nini_channel_postcheck_interval {
	uint64_t received;
	uint64_t gaps;
	uint32_t contributors;
	int64_t elapsed;
};

struct nini_channel {
	enum nini_channel_state state;
	enum nini_channel_result last_result;
	struct nini_channel_request active;
	int64_t announced_at_ms;
	int64_t committed_at_ms;
	int64_t recovered_at_ms;
	uint32_t commit_reset_epoch;
	uint32_t commit_layout_epoch;
	uint32_t recovered_mask;
	bool cancel_requested;
	bool latched_auto;
	bool postcheck_need_baseline;
	struct nini_channel_snapshot postcheck_baseline;
	struct nini_channel_snapshot postcheck_previous;
	struct nini_channel_postcheck_interval intervals[10];
	unsigned postcheck_count;
	int64_t postcheck_sampled_ms;
};

void nini_channel_init(struct nini_channel *channel);
bool nini_channel_is_active(const struct nini_channel *channel);
/* 只允许空闲或已失败但非 radio_fault 的新事务；AUTO 另受 latched_auto 限制。 */
int nini_channel_begin(struct nini_channel *channel,
		       const struct nini_channel_request *request, int64_t now);
void nini_channel_on_commit(struct nini_channel *channel,
			    const struct nini_channel_commit *commit);
/* true = 需要适配层向 ESB 发出同代 cancel；false = 已提交/无需射频取消。 */
bool nini_channel_cancel(struct nini_channel *channel, int64_t now);
void nini_channel_radio_fault(struct nini_channel *channel);
/* ESB 准入失败（未开始通告）不伪装成目标质量失败。 */
void nini_channel_admission_failed(struct nini_channel *channel, uint32_t generation);
enum nini_channel_action nini_channel_tick(struct nini_channel *channel,
					   const struct nini_channel_snapshot *snapshot,
					   int64_t now);
const char *nini_channel_state_name(enum nini_channel_state state);
const char *nini_channel_result_name(enum nini_channel_result result);

#ifdef __cplusplus
}
#endif

#endif /* CONNECTION_NINI_CHANNEL_H */
