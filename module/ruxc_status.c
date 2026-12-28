// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * What the status files say of a controller, which controllers were paired
 * just now, and when a failed start of the receiver is tried again. The driver
 * stays bound: without a usable firmware file the receiver is in "no-firmware"
 * and the file is looked for every 5 s, after any other failure it is in
 * "error" and the next attempts come at growing intervals.
 */
#include <linux/minmax.h>
#include <linux/string.h>

#include "ruxc_status.h"

/**
 * ruxc_retry_failed() - note a failed start
 * @retry: the failed starts so far
 * @failure: this one
 * @wait_ms: time until the next attempt, or 0 for none
 *
 * Return: whether it differs from the one before (worth a log line).
 */
bool ruxc_retry_failed(struct ruxc_retry *retry,
		       const struct ruxc_failure *failure,
		       unsigned int *wait_ms)
{
	const struct ruxc_failure *last = &retry->last;
	bool new = !last->detail || last->state != failure->state ||
		   strcmp(last->detail, failure->detail);

	*wait_ms = RUXC_RETRY_MS;
	if (failure->state == RUXC_RECEIVER_ERROR) {
		*wait_ms = min(RUXC_RETRY_MS << min(retry->errors, 8),
			       RUXC_RETRY_MAX_MS);
		retry->errors++;
	} else {
		retry->errors = 0;
	}
	if (failure->final)
		*wait_ms = 0;
	retry->last = *failure;
	return new;
}

/**
 * ruxc_controller_status() - what the files say of a controller
 * @status: set here
 * @gip: its GIP state, or NULL: without one nothing more will come of it
 * @battery: the kind in its last battery reading
 */
void ruxc_controller_status(struct ruxc_controller_status *status,
			    const struct ruxc_gip_client *gip,
			    enum ruxc_gp_battery_kind battery)
{
	memset(status, 0, sizeof(*status));
	status->state = RUXC_CONTROLLER_FAILED;
	if (!gip)
		return;

	status->battery = battery;
	status->serial = gip->serial;
	status->authenticated = ruxc_gip_authenticated(gip);
	if (gip->stage != RUXC_GIP_NEW) {
		status->announced = true;
		status->vendor = gip->vendor;
		status->product = gip->product;
		memcpy(status->firmware, gip->fw, sizeof(status->firmware));
		memcpy(status->hardware, gip->hw, sizeof(status->hardware));
	}
	switch (gip->stage) {
	case RUXC_GIP_AUTHENTICATED:
	case RUXC_GIP_KEYLESS:
		status->state = RUXC_CONTROLLER_CONNECTED;
		break;
	case RUXC_GIP_AUTHENTICATING:
	case RUXC_GIP_AUTH_FAILED:
		/* A failed exchange is tried again at the next keep-alive. */
		if (!gip->auth_given_up)
			status->state = RUXC_CONTROLLER_AUTHENTICATING;
		break;
	default:
		status->state = RUXC_CONTROLLER_CONNECTING;
		break;
	}
}

/* A pair request from @addr was answered in an open pairing window. */
void ruxc_pair_answered(struct ruxc_pair_answers *answers, const u8 *addr,
			u64 now_ms)
{
	int i, slot = 0;

	for (i = 0; i < RUXC_PAIR_ANSWERS; i++) {
		if (answers->answer[i].at_ms &&
		    !memcmp(answers->answer[i].addr, addr, RUXC_ADDR_LEN)) {
			slot = i;
			break;
		}
		/* A free entry first, then the oldest. */
		if (answers->answer[i].at_ms < answers->answer[slot].at_ms)
			slot = i;
	}
	memcpy(answers->answer[slot].addr, addr, RUXC_ADDR_LEN);
	answers->answer[slot].at_ms = max(now_ms, 1);
}

/*
 * Whether the controller @addr, which associates now, was paired just before.
 * Its answer is kept: it may miss the response and associate again.
 */
bool ruxc_paired_now(const struct ruxc_pair_answers *answers,
		     const u8 *addr, u64 now_ms)
{
	int i;

	for (i = 0; i < RUXC_PAIR_ANSWERS; i++)
		if (answers->answer[i].at_ms &&
		    !memcmp(answers->answer[i].addr, addr, RUXC_ADDR_LEN))
			return now_ms - answers->answer[i].at_ms <
			       RUXC_PAIRED_MS;
	return false;
}
