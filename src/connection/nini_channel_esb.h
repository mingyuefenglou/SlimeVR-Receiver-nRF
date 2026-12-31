/*
 * nini_channel_esb — H1b0 receiver migration engine adapter.
 * Owns the single NINI worker and maps ESB apply/cancel results to the pure
 * nini_channel state machine. Radio/FEM remains owned by ESB/MPSL.
 *
 * channel_lock 是纯叶锁：持锁期间只做 nini_channel_* 纯调用与标量/小结构体
 * 拷贝，绝不调用 ESB 函数、esb_get_auto_loss_snapshot、日志或 rebase。
 */
#ifndef CONNECTION_NINI_CHANNEL_ESB_H
#define CONNECTION_NINI_CHANNEL_ESB_H

#include "nini_channel.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

struct nini_channel_status {
	enum nini_channel_state state;
	enum nini_channel_result result;
	enum nini_channel_result root_result;
	uint8_t cancel_origin;
	struct nini_channel_request active;
	int64_t announced_at_ms;
	int64_t committed_at_ms;
	int64_t recovered_at_ms;
	int64_t state_since_ms;
	int64_t now_ms;
	uint32_t recovered_mask;
	uint32_t commit_reset_epoch;
	uint32_t commit_layout_epoch;
	uint32_t commit_roster_revision;
	unsigned postcheck_count;
	bool cancel_requested;
	bool latched_auto;
	bool esb_registered;
	uint8_t last_observed_home;
	int64_t postcheck_invalid_ms;
	uint8_t rollback_attempts;
	int last_begin_err;
	int last_rollback_err;
	int last_commit_errno;
	struct esb_nini_reject_info last_begin_reject;
	/* 瞬态忙排队（最多 20s）状态：status 行展示用 */
	bool deferred;
	uint8_t defer_target;
	int defer_last_err;
	uint32_t defer_last_bits;
	/* status 调用锁外采好现场一致快照 */
	struct esb_nini_diag_info diag;
	uint8_t hw_rf;
	uint8_t stored_rf;
};

void nini_channel_esb_init(const uint8_t identity[6]);
int nini_channel_esb_manual(uint8_t channel, bool clear);
int nini_channel_esb_test(uint8_t channel, bool clear);
/* H1b0 has no automatic policy; kept explicit instead of pretending to enable. */
int nini_channel_esb_on(void);
void nini_channel_esb_off(void);
bool nini_channel_esb_is_active(void);
struct nini_channel_status nini_channel_esb_status(void);
/* 打印结构化拒绝原因（短标签 + 现场掩码）；begin 与 status 共用同一张表。 */
void nini_channel_esb_print_reject(const char *src, int err,
				   const struct esb_nini_reject_info *reject);

#ifdef __cplusplus
}
#endif

#endif /* CONNECTION_NINI_CHANNEL_ESB_H */
