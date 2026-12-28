/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Host side of GIP controller authentication (GIP command 0x06) and the
 * crypto it needs: ECDH on NIST P-256 through the kernel's KPP API, a
 * SHA-256 transcript and a TLS 1.2-style PRF over HMAC-SHA256 from the
 * kernel crypto library. No USB access; covered by ruxc_kunit.c.
 */
#ifndef RUXC_AUTH_H
#define RUXC_AUTH_H

#include <crypto/sha2.h>
#include <linux/types.h>

#define RUXC_AUTH_KEY_LEN	16	/* link key installed in the receiver */
#define RUXC_AUTH_MSG_MAX	82	/* largest host AUTH payload */
#define RUXC_AUTH_RANDOM_LEN	32
#define RUXC_AUTH_PUB_LEN	64	/* X || Y, big-endian */
#define RUXC_AUTH_SECRET_LEN	32
#define RUXC_AUTH_MASTER_LEN	48

/* Handshake commands (xone names). */
#define RUXC_AUTH_HOST_HELLO		0x01
#define RUXC_AUTH_CLIENT_HELLO		0x02
#define RUXC_AUTH2_HOST_HELLO		0x21
#define RUXC_AUTH2_CLIENT_HELLO	0x22
#define RUXC_AUTH2_CLIENT_CERT		0x23
#define RUXC_AUTH2_CLIENT_PUBKEY	0x24
#define RUXC_AUTH2_HOST_PUBKEY		0x25
#define RUXC_AUTH2_HOST_FINISH		0x26
#define RUXC_AUTH2_CLIENT_FINISH	0x27

/* Client message lengths the host asks for (xone structures). */
#define RUXC_AUTH_V1_HELLO_LEN		80
#define RUXC_AUTH_HELLO_LEN		172
#define RUXC_AUTH_CERT_LEN		768
#define RUXC_AUTH_PUBKEY_LEN		128
#define RUXC_AUTH_FINISH_LEN		64

/* Message framing: handshake header, data header, trailer. */
#define RUXC_AUTH_HS_HDR	6
#define RUXC_AUTH_DATA_HDR	4
#define RUXC_AUTH_TRAILER	8

#define RUXC_AUTH_OPT_ACK	0x01
#define RUXC_AUTH_OPT_REQUEST	0x02
#define RUXC_AUTH_OPT_HOST	0x40

extern const char *const ruxc_auth_label_master;
extern const char *const ruxc_auth_label_host;
extern const char *const ruxc_auth_label_device;
extern const char *const ruxc_auth_label_key;

/* ECDH P-256 key pair through KPP "ecdh-nist-p256". */
struct ruxc_ecdh;

int ruxc_ecdh_new(struct ruxc_ecdh **out, const u8 *priv);
int ruxc_ecdh_public(struct ruxc_ecdh *e, u8 *pub);
int ruxc_ecdh_shared(struct ruxc_ecdh *e, const u8 *peer, u8 *x);
void ruxc_ecdh_free(struct ruxc_ecdh *e);

void ruxc_prf(const u8 *key, size_t key_len, const char *label,
	      const u8 *seed, size_t seed_len, u8 *out, size_t out_len);

/* One AUTH payload for the host to send. */
struct ruxc_auth_msg {
	u8 data[RUXC_AUTH_MSG_MAX];
	u8 len;
	bool ack;		/* GIP header asks for an acknowledgment */
};

enum ruxc_auth_state {
	RUXC_AUTH_FAILED,	/* also before start */
	RUXC_AUTH_AWAIT_ACK,	/* host message sent */
	RUXC_AUTH_AWAIT_DATA,	/* client message requested */
	RUXC_AUTH_DONE,
};

struct ruxc_auth {
	enum ruxc_auth_state state;
	u8 cmd;			/* sent or requested command */
	bool have_master;
	struct sha256_ctx transcript;
	u8 random_host[RUXC_AUTH_RANDOM_LEN];
	u8 random_client[RUXC_AUTH_RANDOM_LEN];
	u8 master[RUXC_AUTH_MASTER_LEN];

	/* Testing only: random source and a fixed ECDH private key. */
	void (*random)(void *ctx, u8 *buf, size_t len);
	void *random_ctx;
	const u8 *test_priv;
};

/* ruxc_auth_receive() results besides a negative errno. */
#define RUXC_AUTH_SEND		0	/* send @out */
#define RUXC_AUTH_COMPLETE	1	/* send @out, then install @key */

void ruxc_auth_start(struct ruxc_auth *a, struct ruxc_auth_msg *out);
int ruxc_auth_receive(struct ruxc_auth *a, const u8 *data, size_t len,
		      struct ruxc_auth_msg *out, u8 *key);
void ruxc_auth_complete(struct ruxc_auth_msg *out);
void ruxc_auth_wipe(struct ruxc_auth *a);
const char *ruxc_auth_strerror(int err);
int ruxc_auth_selftest(void);

/* Synthetic known-answer values (self-test and KUnit). */
extern const u8 ruxc_auth_kat_priv[RUXC_AUTH_SECRET_LEN];
extern const u8 ruxc_auth_kat_host_pub[RUXC_AUTH_PUB_LEN];
extern const u8 ruxc_auth_kat_client_pub[RUXC_AUTH_PUB_LEN];
extern const u8 ruxc_auth_kat_shared[RUXC_AUTH_SECRET_LEN];

#endif /* RUXC_AUTH_H */
