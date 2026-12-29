/*
 * nini_channel_esb — H1b0 receiver migration engine adapter.
 * Owns the single NINI worker and maps ESB apply/cancel results to the pure
 * nini_channel state machine. Radio/FEM remains owned by ESB/MPSL.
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
	struct nini_channel_request active;
	int64_t announced_at_ms;
	int64_t committed_at_ms;
	int64_t recovered_at_ms;
	uint32_t recovered_mask;
	unsigned postcheck_count;
	bool cancel_requested;
	bool latched_auto;
};

void nini_channel_esb_init(const uint8_t identity[6]);
int nini_channel_esb_manual(uint8_t channel, bool clear);
int nini_channel_esb_test(uint8_t channel, bool clear);
/* H1b0 has no automatic policy; kept explicit instead of pretending to enable. */
int nini_channel_esb_on(void);
void nini_channel_esb_off(void);
bool nini_channel_esb_is_active(void);
struct nini_channel_status nini_channel_esb_status(void);

#ifdef __cplusplus
}
#endif

#endif /* CONNECTION_NINI_CHANNEL_ESB_H */
