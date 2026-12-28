/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * What the status files say, when a failed start is tried again, and which
 * controllers were paired just now;
 * ruxc_status.c. No USB access; covered by ruxc_kunit.c.
 */
#ifndef RUXC_STATUS_H
#define RUXC_STATUS_H

#include <linux/types.h>

#include <crypto/sha2.h>

#include "ruxc_gip.h"
#include "ruxc_wlan.h"

enum ruxc_receiver_state {
	RUXC_RECEIVER_STARTING,
	RUXC_RECEIVER_READY,
	RUXC_RECEIVER_NO_FIRMWARE,	/* no usable firmware file */
	RUXC_RECEIVER_ERROR,		/* did not start */
};

struct ruxc_receiver_status {
	/* Constant strings of the module, or NULL for none. */
	const char *detail;
	const char *firmware_name;
	enum ruxc_receiver_state state;
	u8 channel;			/* 0 unless ready */
	bool firmware_loaded;		/* firmware_sha256 is valid */
	u8 firmware_sha256[SHA256_DIGEST_SIZE];
};

enum ruxc_controller_state {
	RUXC_CONTROLLER_CONNECTING,
	RUXC_CONTROLLER_AUTHENTICATING,
	RUXC_CONTROLLER_CONNECTED,
	RUXC_CONTROLLER_FAILED,	/* given up until it joins anew */
};

struct ruxc_controller_status {
	enum ruxc_controller_state state;
	bool announced;			/* the fields below are valid */
	u16 vendor, product;
	/* Major, minor, build and revision. */
	u16 firmware[4], hardware[4];
	enum ruxc_gp_battery_kind battery;
	enum ruxc_gip_serial serial;
	bool authenticated;		/* and has a link key */
};

void ruxc_controller_status(struct ruxc_controller_status *status,
			    const struct ruxc_gip_client *gip,
			    enum ruxc_gp_battery_kind battery);

/*
 * Controllers whose pair request was answered in a pairing window. One that
 * associates soon after was paired just now.
 */
#define RUXC_PAIRED_MS		10000
#define RUXC_PAIR_ANSWERS	4

struct ruxc_pair_answers {
	struct {
		u8 addr[RUXC_ADDR_LEN];
		u64 at_ms;		/* 0: free */
	} answer[RUXC_PAIR_ANSWERS];
};

void ruxc_pair_answered(struct ruxc_pair_answers *answers, const u8 *addr,
			u64 now_ms);
bool ruxc_paired_now(const struct ruxc_pair_answers *answers,
		     const u8 *addr, u64 now_ms);

/*
 * The time between two looks for the firmware file and before the first new
 * attempt after another failure (as ruxone-us), and the longest time between
 * two attempts.
 */
#define RUXC_RETRY_MS		5000
#define RUXC_RETRY_MAX_MS	60000

/* Why a start failed. */
struct ruxc_failure {
	enum ruxc_receiver_state state;
	const char *detail;		/* shown to the user */
	bool final;			/* another attempt ends the same */
};

/* The failed starts so far; zeroed at first. */
struct ruxc_retry {
	struct ruxc_failure last;
	unsigned int errors;		/* attempts in a row that ended in "error" */
};

bool ruxc_retry_failed(struct ruxc_retry *retry,
		       const struct ruxc_failure *failure,
		       unsigned int *wait_ms);

#endif /* RUXC_STATUS_H */
