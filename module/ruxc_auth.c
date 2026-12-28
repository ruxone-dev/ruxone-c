// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * Host side of GIP controller authentication.
 *
 * The exchange follows xone's auth/auth.c and auth/crypto.c (auth2 path,
 * GPL-2.0-or-later): the host starts with a version 1 hello, the controller
 * answers as version 2 and the rest is auth2: ECDH on P-256, a SHA-256
 * transcript, a TLS 1.2 PRF over HMAC-SHA256, Finished values both ways and
 * a 16-byte link key. Like xone, ECDH uses the kernel's "ecdh-nist-p256"
 * KPP algorithm; SHA-256 and HMAC come from the kernel crypto library
 * instead of xone's shash transforms. Message layouts were checked against
 * Windows' driver in a USB capture (header bytes and lengths). The RSA
 * version 1 path is not implemented. See NOTICE.md.
 */
#include <crypto/ecdh.h>
#include <crypto/kpp.h>
#include <crypto/utils.h>
#include <linux/errno.h>
#include <linux/random.h>
#include <linux/scatterlist.h>
#include <linux/slab.h>
#include <linux/string.h>
#include <linux/unaligned.h>

#include "ruxc_auth.h"

const char *const ruxc_auth_label_master = "Master Secret";
const char *const ruxc_auth_label_host = "Host Finished";
const char *const ruxc_auth_label_device = "Device Finished";
const char *const ruxc_auth_label_key =
	"EXPORTER DAWN data channel session key for controller";

#define CTX_HANDSHAKE	0x00
#define CTX_CONTROL	0x01
#define CONTROL_DONE	0x00
#define AUTH_ACK_CMD	0x01

/* ---- ECDH ---- */

struct ruxc_ecdh {
	struct crypto_kpp *tfm;
	struct kpp_request *req;
	u8 *buf;	/* peer key, then the result; never on the stack */
};

#define ECDH_BUF	(RUXC_AUTH_PUB_LEN + RUXC_AUTH_PUB_LEN)

/**
 * ruxc_ecdh_new() - a P-256 key pair
 * @out: the new pair
 * @priv: 32-byte private key (big-endian), or NULL for a fresh random one
 *
 * Return: 0 or a negative errno.
 */
int ruxc_ecdh_new(struct ruxc_ecdh **out, const u8 *priv)
{
	struct ecdh p = {
		.key = (char *)priv,
		.key_size = priv ? RUXC_AUTH_SECRET_LEN : 0,
	};
	struct ruxc_ecdh *e;
	unsigned int len;
	char *packed;
	int err;

	e = kzalloc_obj(*e, GFP_KERNEL);
	if (!e)
		return -ENOMEM;
	e->buf = kzalloc(ECDH_BUF, GFP_KERNEL);
	if (!e->buf) {
		err = -ENOMEM;
		goto fail;
	}
	e->tfm = crypto_alloc_kpp("ecdh-nist-p256", 0, 0);
	if (IS_ERR(e->tfm)) {
		err = PTR_ERR(e->tfm);
		e->tfm = NULL;
		goto fail;
	}

	len = crypto_ecdh_key_len(&p);
	packed = kmalloc(len, GFP_KERNEL);
	if (!packed) {
		err = -ENOMEM;
		goto fail;
	}
	err = crypto_ecdh_encode_key(packed, len, &p);
	if (!err)
		err = crypto_kpp_set_secret(e->tfm, packed, len);
	kfree_sensitive(packed);
	if (err)
		goto fail;

	e->req = kpp_request_alloc(e->tfm, GFP_KERNEL);
	if (!e->req) {
		err = -ENOMEM;
		goto fail;
	}
	*out = e;
	return 0;

fail:
	ruxc_ecdh_free(e);
	return err;
}

static int ruxc_ecdh_run(struct ruxc_ecdh *e, bool shared)
{
	DECLARE_CRYPTO_WAIT(wait);

	kpp_request_set_callback(e->req, CRYPTO_TFM_REQ_MAY_BACKLOG |
				 CRYPTO_TFM_REQ_MAY_SLEEP, crypto_req_done,
				 &wait);
	return crypto_wait_req(shared ? crypto_kpp_compute_shared_secret(e->req) :
			       crypto_kpp_generate_public_key(e->req), &wait);
}

/* Our public key, X || Y big-endian (RUXC_AUTH_PUB_LEN bytes). */
int ruxc_ecdh_public(struct ruxc_ecdh *e, u8 *pub)
{
	struct scatterlist dst;
	int err;

	sg_init_one(&dst, e->buf, RUXC_AUTH_PUB_LEN);
	kpp_request_set_input(e->req, NULL, 0);
	kpp_request_set_output(e->req, &dst, RUXC_AUTH_PUB_LEN);
	err = ruxc_ecdh_run(e, false);
	if (!err)
		memcpy(pub, e->buf, RUXC_AUTH_PUB_LEN);
	return err;
}

/*
 * X coordinate of the shared point with @peer (X || Y big-endian). An
 * invalid peer key fails with -EINVAL (the kernel checks the point).
 */
int ruxc_ecdh_shared(struct ruxc_ecdh *e, const u8 *peer, u8 *x)
{
	struct scatterlist src, dst;
	int err;

	memcpy(e->buf, peer, RUXC_AUTH_PUB_LEN);
	sg_init_one(&src, e->buf, RUXC_AUTH_PUB_LEN);
	sg_init_one(&dst, e->buf + RUXC_AUTH_PUB_LEN, RUXC_AUTH_SECRET_LEN);
	kpp_request_set_input(e->req, &src, RUXC_AUTH_PUB_LEN);
	kpp_request_set_output(e->req, &dst, RUXC_AUTH_SECRET_LEN);
	err = ruxc_ecdh_run(e, true);
	if (!err)
		memcpy(x, e->buf + RUXC_AUTH_PUB_LEN, RUXC_AUTH_SECRET_LEN);
	memzero_explicit(e->buf + RUXC_AUTH_PUB_LEN, RUXC_AUTH_SECRET_LEN);
	return err;
}

void ruxc_ecdh_free(struct ruxc_ecdh *e)
{
	if (!e)
		return;
	kpp_request_free(e->req);
	if (e->tfm)
		crypto_free_kpp(e->tfm);
	kfree_sensitive(e->buf);
	kfree(e);
}

/* ---- PRF ---- */

/**
 * ruxc_prf() - TLS 1.2 P_SHA256 with seed = @label || @seed
 * @key: HMAC key
 * @key_len: its length
 * @label: ASCII label, without its NUL
 * @seed: seed after the label
 * @seed_len: its length
 * @out: output
 * @out_len: bytes wanted
 */
void ruxc_prf(const u8 *key, size_t key_len, const char *label,
	      const u8 *seed, size_t seed_len, u8 *out, size_t out_len)
{
	struct hmac_sha256_key hk;
	struct hmac_sha256_ctx c;
	size_t llen = strlen(label);
	u8 a[SHA256_DIGEST_SIZE], block[SHA256_DIGEST_SIZE];
	size_t n;

	hmac_sha256_preparekey(&hk, key, key_len);
	hmac_sha256_init(&c, &hk);
	hmac_sha256_update(&c, label, llen);
	hmac_sha256_update(&c, seed, seed_len);
	hmac_sha256_final(&c, a);

	while (out_len) {
		hmac_sha256_init(&c, &hk);
		hmac_sha256_update(&c, a, sizeof(a));
		hmac_sha256_update(&c, label, llen);
		hmac_sha256_update(&c, seed, seed_len);
		hmac_sha256_final(&c, block);
		n = min(out_len, sizeof(block));
		memcpy(out, block, n);
		out += n;
		out_len -= n;

		hmac_sha256_init(&c, &hk);
		hmac_sha256_update(&c, a, sizeof(a));
		hmac_sha256_final(&c, a);
	}
	memzero_explicit(&hk, sizeof(hk));
	memzero_explicit(a, sizeof(a));
	memzero_explicit(block, sizeof(block));
}

/* ---- exchange ---- */

static void ruxc_auth_random(struct ruxc_auth *a, u8 *buf, size_t len)
{
	if (a->random)
		a->random(a->random_ctx, buf, len);
	else
		get_random_bytes(buf, len);
}

/* Both randoms, host first: the PRF seed of the master secret and key. */
static void ruxc_auth_seed(const struct ruxc_auth *a, u8 *seed)
{
	memcpy(seed, a->random_host, RUXC_AUTH_RANDOM_LEN);
	memcpy(seed + RUXC_AUTH_RANDOM_LEN, a->random_client,
	       RUXC_AUTH_RANDOM_LEN);
}

/* PRF of the master secret over the transcript so far (left running). */
static void ruxc_auth_finished(const struct ruxc_auth *a, const char *label,
			       u8 *out)
{
	struct sha256_ctx copy = a->transcript;
	u8 hash[SHA256_DIGEST_SIZE];

	sha256_final(&copy, hash);
	ruxc_prf(a->master, sizeof(a->master), label, hash, sizeof(hash),
		 out, SHA256_DIGEST_SIZE);
	memzero_explicit(hash, sizeof(hash));
}

/*
 * A host handshake message: handshake header, data header (command,
 * version 1 for the v1 hello, else 2, body length), body, zero trailer.
 * Data header and body enter the transcript.
 */
static void ruxc_auth_send(struct ruxc_auth *a, u8 cmd, const u8 *body,
			   size_t body_len, struct ruxc_auth_msg *out)
{
	size_t data_len = RUXC_AUTH_DATA_HDR + body_len;
	u8 *d = out->data;

	memset(out, 0, sizeof(*out));
	d[0] = CTX_HANDSHAKE;
	d[1] = RUXC_AUTH_OPT_ACK | RUXC_AUTH_OPT_HOST;
	d[3] = cmd;
	put_unaligned_be16(data_len, d + 4);
	d[6] = cmd;
	d[7] = cmd >= RUXC_AUTH2_HOST_HELLO ? 2 : 1;
	put_unaligned_be16(body_len, d + 8);
	memcpy(d + RUXC_AUTH_HS_HDR + RUXC_AUTH_DATA_HDR, body, body_len);
	out->len = RUXC_AUTH_HS_HDR + data_len + RUXC_AUTH_TRAILER;
	out->ack = true;
	sha256_update(&a->transcript, d + RUXC_AUTH_HS_HDR, data_len);
	a->state = RUXC_AUTH_AWAIT_ACK;
	a->cmd = cmd;
}

/* A request for a client message of @len body bytes. */
static void ruxc_auth_request(struct ruxc_auth *a, u8 cmd, size_t len,
			      struct ruxc_auth_msg *out)
{
	memset(out, 0, sizeof(*out));
	out->data[0] = CTX_HANDSHAKE;
	out->data[1] = RUXC_AUTH_OPT_REQUEST | RUXC_AUTH_OPT_HOST;
	out->data[3] = cmd;
	put_unaligned_be16(len + RUXC_AUTH_DATA_HDR, out->data + 4);
	out->len = RUXC_AUTH_HS_HDR + RUXC_AUTH_TRAILER;
	out->ack = true;
	a->state = RUXC_AUTH_AWAIT_DATA;
	a->cmd = cmd;
}

/**
 * ruxc_auth_start() - begin an exchange with a version 1 host hello
 * @a: state; anything from an earlier exchange is wiped
 * @out: the first message
 */
void ruxc_auth_start(struct ruxc_auth *a, struct ruxc_auth_msg *out)
{
	u8 body[RUXC_AUTH_RANDOM_LEN + 8] = { };

	ruxc_auth_wipe(a);
	sha256_init(&a->transcript);
	ruxc_auth_random(a, a->random_host, RUXC_AUTH_RANDOM_LEN);
	memcpy(body, a->random_host, RUXC_AUTH_RANDOM_LEN);
	ruxc_auth_send(a, RUXC_AUTH_HOST_HELLO, body, sizeof(body), out);
}

/* Control message "complete", without the GIP ACK option. */
void ruxc_auth_complete(struct ruxc_auth_msg *out)
{
	memset(out, 0, sizeof(*out));
	out->data[0] = CTX_CONTROL;
	out->data[1] = CONTROL_DONE;
	out->len = 2;
}

/* The client acknowledged our last handshake message. */
static int ruxc_auth_acked(struct ruxc_auth *a, struct ruxc_auth_msg *out)
{
	u8 fin[SHA256_DIGEST_SIZE];

	if (a->state != RUXC_AUTH_AWAIT_ACK)
		return -EILSEQ;
	switch (a->cmd) {
	case RUXC_AUTH_HOST_HELLO:
		ruxc_auth_request(a, RUXC_AUTH_CLIENT_HELLO,
				  RUXC_AUTH_V1_HELLO_LEN, out);
		return 0;
	case RUXC_AUTH2_HOST_HELLO:
		ruxc_auth_request(a, RUXC_AUTH2_CLIENT_HELLO,
				  RUXC_AUTH_HELLO_LEN, out);
		return 0;
	case RUXC_AUTH2_HOST_PUBKEY:
		if (!a->have_master)
			return -EILSEQ;
		ruxc_auth_finished(a, ruxc_auth_label_host, fin);
		ruxc_auth_send(a, RUXC_AUTH2_HOST_FINISH, fin, sizeof(fin),
			       out);
		memzero_explicit(fin, sizeof(fin));
		return 0;
	case RUXC_AUTH2_HOST_FINISH:
		ruxc_auth_request(a, RUXC_AUTH2_CLIENT_FINISH,
				  RUXC_AUTH_FINISH_LEN, out);
		return 0;
	default:
		return -EILSEQ;
	}
}

/* Client public key: ECDH, master secret, our public key. */
static int ruxc_auth_pubkey(struct ruxc_auth *a, const u8 *peer,
			    struct ruxc_auth_msg *out)
{
	u8 pub[RUXC_AUTH_PUB_LEN], x[RUXC_AUTH_SECRET_LEN];
	u8 secret[SHA256_DIGEST_SIZE], seed[2 * RUXC_AUTH_RANDOM_LEN];
	struct ruxc_ecdh *e;
	int err;

	err = ruxc_ecdh_new(&e, a->test_priv);
	if (err)
		return err;
	err = ruxc_ecdh_public(e, pub);
	if (!err)
		err = ruxc_ecdh_shared(e, peer, x);
	ruxc_ecdh_free(e);
	if (err)
		goto out;

	sha256(x, sizeof(x), secret);
	ruxc_auth_seed(a, seed);
	ruxc_prf(secret, sizeof(secret), ruxc_auth_label_master, seed,
		 sizeof(seed), a->master, sizeof(a->master));
	a->have_master = true;
	ruxc_auth_send(a, RUXC_AUTH2_HOST_PUBKEY, pub, sizeof(pub), out);
out:
	memzero_explicit(x, sizeof(x));
	memzero_explicit(secret, sizeof(secret));
	memzero_explicit(seed, sizeof(seed));
	return err;
}

static int ruxc_auth_data(struct ruxc_auth *a, const u8 *data, size_t len,
			  struct ruxc_auth_msg *out, u8 *key)
{
	const u8 *body = data + RUXC_AUTH_HS_HDR + RUXC_AUTH_DATA_HDR;
	size_t body_len = len - RUXC_AUTH_HS_HDR - RUXC_AUTH_DATA_HDR;
	const u8 *hashed = data + RUXC_AUTH_HS_HDR;
	size_t hashed_len = len - RUXC_AUTH_HS_HDR;
	u8 hs_cmd = data[3], cmd = data[RUXC_AUTH_HS_HDR];
	u8 random[RUXC_AUTH_RANDOM_LEN + 4] = { };
	u8 expect[SHA256_DIGEST_SIZE], seed[2 * RUXC_AUTH_RANDOM_LEN];
	int err;

	if (hs_cmd != cmd) {
		/*
		 * The controller answers our v1 hello as v2 (xone: "protocol
		 * upgrade"): start over with an auth2 hello and a new
		 * transcript. Only as the answer to that hello.
		 */
		if (a->state != RUXC_AUTH_AWAIT_DATA ||
		    a->cmd != RUXC_AUTH_CLIENT_HELLO)
			return -EILSEQ;
		sha256_init(&a->transcript);
		ruxc_auth_random(a, a->random_host, RUXC_AUTH_RANDOM_LEN);
		memcpy(random, a->random_host, RUXC_AUTH_RANDOM_LEN);
		ruxc_auth_send(a, RUXC_AUTH2_HOST_HELLO, random,
			       sizeof(random), out);
		return RUXC_AUTH_SEND;
	}
	if (a->state != RUXC_AUTH_AWAIT_DATA || a->cmd != cmd)
		return -EILSEQ;

	switch (cmd) {
	case RUXC_AUTH2_CLIENT_HELLO:
		if (body_len < RUXC_AUTH_HELLO_LEN)
			return -EBADMSG;
		memcpy(a->random_client, body, RUXC_AUTH_RANDOM_LEN);
		sha256_update(&a->transcript, hashed, hashed_len);
		ruxc_auth_request(a, RUXC_AUTH2_CLIENT_CERT,
				  RUXC_AUTH_CERT_LEN, out);
		return RUXC_AUTH_SEND;
	case RUXC_AUTH2_CLIENT_CERT:
		if (body_len < RUXC_AUTH_CERT_LEN)
			return -EBADMSG;
		sha256_update(&a->transcript, hashed, hashed_len);
		ruxc_auth_request(a, RUXC_AUTH2_CLIENT_PUBKEY,
				  RUXC_AUTH_PUBKEY_LEN, out);
		return RUXC_AUTH_SEND;
	case RUXC_AUTH2_CLIENT_PUBKEY:
		if (body_len < RUXC_AUTH_PUBKEY_LEN)
			return -EBADMSG;
		/* The client's message is hashed before our public key. */
		sha256_update(&a->transcript, hashed, hashed_len);
		err = ruxc_auth_pubkey(a, body, out);
		return err ? err : RUXC_AUTH_SEND;
	case RUXC_AUTH2_CLIENT_FINISH:
		if (body_len < RUXC_AUTH_FINISH_LEN)
			return -EBADMSG;
		/* Checked against the transcript before this message. */
		ruxc_auth_finished(a, ruxc_auth_label_device, expect);
		err = crypto_memneq(expect, body, sizeof(expect)) ?
		      -EKEYREJECTED : 0;
		memzero_explicit(expect, sizeof(expect));
		if (err)
			return err;
		sha256_update(&a->transcript, hashed, hashed_len);
		ruxc_auth_seed(a, seed);
		ruxc_prf(a->master, sizeof(a->master), ruxc_auth_label_key,
			 seed, sizeof(seed), key, RUXC_AUTH_KEY_LEN);
		memzero_explicit(seed, sizeof(seed));

		ruxc_auth_complete(out);
		ruxc_auth_wipe(a);
		a->state = RUXC_AUTH_DONE;
		return RUXC_AUTH_COMPLETE;
	case RUXC_AUTH_CLIENT_HELLO:
		/* Answered as version 1 (RSA): not implemented. */
		return -EOPNOTSUPP;
	default:
		return -EILSEQ;
	}
}

/**
 * ruxc_auth_receive() - one complete AUTH payload from the controller
 * @a: state
 * @data: the payload (after chunk reassembly)
 * @len: its length
 * @out: the next message to send
 * @key: RUXC_AUTH_KEY_LEN bytes, filled on RUXC_AUTH_COMPLETE
 *
 * Any error fails the exchange (secrets wiped); a message after success
 * is refused without undoing it.
 *
 * Return: RUXC_AUTH_SEND, RUXC_AUTH_COMPLETE or a negative errno:
 * -EBADMSG short, -EPROTO client error byte, -ECONNREFUSED rejected,
 * -EILSEQ unexpected, -EOPNOTSUPP version 1 client, -EINVAL invalid
 * public key, -EKEYREJECTED wrong Finished value, others from the crypto
 * API.
 */
int ruxc_auth_receive(struct ruxc_auth *a, const u8 *data, size_t len,
		      struct ruxc_auth_msg *out, u8 *key)
{
	int ret;

	if (a->state == RUXC_AUTH_DONE)
		return -EILSEQ;
	if (a->state == RUXC_AUTH_FAILED)
		ret = -EILSEQ;
	else if (len < RUXC_AUTH_HS_HDR)
		ret = -EBADMSG;
	else if (data[2])
		ret = -EPROTO;
	else if (data[1] & RUXC_AUTH_OPT_ACK)
		ret = data[3] != AUTH_ACK_CMD ? -ECONNREFUSED :
		      ruxc_auth_acked(a, out);
	else if (len < RUXC_AUTH_HS_HDR + RUXC_AUTH_DATA_HDR)
		ret = -EBADMSG;
	else
		ret = ruxc_auth_data(a, data, len, out, key);

	if (ret < 0) {
		ruxc_auth_wipe(a);
		a->state = RUXC_AUTH_FAILED;
	}
	return ret;
}

/* Wipe the transcript, randoms and master secret; the state is failed. */
void ruxc_auth_wipe(struct ruxc_auth *a)
{
	memzero_explicit(&a->transcript, sizeof(a->transcript));
	memzero_explicit(a->random_host, sizeof(a->random_host));
	memzero_explicit(a->random_client, sizeof(a->random_client));
	memzero_explicit(a->master, sizeof(a->master));
	a->have_master = false;
	a->state = RUXC_AUTH_FAILED;
	a->cmd = 0;
}

const char *ruxc_auth_strerror(int err)
{
	switch (err) {
	case -EBADMSG:
		return "message too short";
	case -EPROTO:
		return "controller reported an error";
	case -ECONNREFUSED:
		return "controller rejected a message";
	case -EILSEQ:
		return "unexpected message";
	case -EOPNOTSUPP:
		return "version 1 controller (not supported)";
	case -EINVAL:
		return "invalid public key";
	case -EKEYREJECTED:
		return "Finished value does not match";
	default:
		return "crypto error";
	}
}

/* ---- self-test ---- */

/* TLS 1.2 PRF (SHA-256) published test vector, first 32 bytes. */
static const u8 st_prf_key[] = {
	0x9b, 0xbe, 0x43, 0x6b, 0xa9, 0x40, 0xf0, 0x17,
	0xb1, 0x76, 0x52, 0x84, 0x9a, 0x71, 0xdb, 0x35,
};

static const u8 st_prf_seed[] = {
	0xa0, 0xba, 0x9f, 0x93, 0x6c, 0xda, 0x31, 0x18,
	0x27, 0xa6, 0xf7, 0x96, 0xff, 0xd5, 0x19, 0x8c,
};

static const u8 st_prf_out[] = {
	0xe3, 0xf2, 0x29, 0xba, 0x72, 0x7b, 0xe1, 0x7b,
	0x8d, 0x12, 0x26, 0x20, 0x55, 0x7c, 0xd4, 0x53,
	0xc2, 0xaa, 0xb2, 0x1d, 0x07, 0xc3, 0xd4, 0x95,
	0x32, 0x9b, 0x52, 0xd4, 0xe6, 0x1e, 0xdb, 0x5a,
};

/* Synthetic P-256 values, also in the KUnit known-answer exchange. */
const u8 ruxc_auth_kat_priv[RUXC_AUTH_SECRET_LEN] = {
	0xc5, 0xf6, 0x76, 0x2e, 0xb3, 0x39, 0x36, 0x12,
	0x68, 0x0a, 0x9f, 0x1f, 0x5b, 0x4a, 0x20, 0x6d,
	0x7c, 0xae, 0xd7, 0xf3, 0xa4, 0xa1, 0x54, 0x9b,
	0x20, 0x1e, 0x54, 0x86, 0x89, 0x8b, 0x3d, 0xf0,
};

const u8 ruxc_auth_kat_host_pub[RUXC_AUTH_PUB_LEN] = {
	0xd5, 0xf8, 0xb8, 0x53, 0xab, 0xc4, 0xb2, 0x3c,
	0xdf, 0xef, 0x8c, 0xd0, 0xc2, 0x6b, 0x3f, 0x30,
	0xa9, 0x7b, 0x66, 0x9c, 0xca, 0xe8, 0x85, 0x6b,
	0x59, 0x8f, 0x20, 0x94, 0x63, 0xd9, 0x39, 0xcf,
	0x66, 0x5d, 0x7b, 0x33, 0xc1, 0x62, 0x12, 0xad,
	0x98, 0x0c, 0xcc, 0x02, 0xc0, 0x0a, 0x6a, 0x76,
	0xb6, 0xef, 0x90, 0x36, 0xa3, 0x1d, 0xdd, 0xa4,
	0x68, 0x8d, 0x2a, 0xb6, 0x5f, 0x8a, 0x97, 0x43,
};

const u8 ruxc_auth_kat_client_pub[RUXC_AUTH_PUB_LEN] = {
	0xbd, 0x7c, 0x73, 0xb8, 0x8b, 0x2e, 0x9b, 0x4c,
	0xed, 0xa6, 0x20, 0x22, 0xb2, 0xda, 0x8b, 0xe1,
	0x31, 0x93, 0xa5, 0xb5, 0x6e, 0xdc, 0x26, 0xe7,
	0xdf, 0x78, 0x42, 0xe2, 0x4c, 0xd0, 0xb5, 0xeb,
	0x06, 0x05, 0xad, 0xa7, 0xbd, 0xa8, 0x3a, 0xc6,
	0xa2, 0xb8, 0x0d, 0x7e, 0x31, 0x40, 0x40, 0xfa,
	0x47, 0xff, 0x16, 0xb8, 0x3b, 0xac, 0x85, 0xce,
	0xdb, 0x01, 0x44, 0x51, 0xbb, 0x7c, 0xe7, 0x1a,
};

const u8 ruxc_auth_kat_shared[RUXC_AUTH_SECRET_LEN] = {
	0xbc, 0xa5, 0xc2, 0x53, 0x06, 0x05, 0xb1, 0xc0,
	0xd0, 0x54, 0x24, 0x29, 0x37, 0x3f, 0xd7, 0x19,
	0x4f, 0x94, 0xaf, 0x96, 0x5c, 0x5e, 0x11, 0x32,
	0x70, 0x89, 0xb6, 0x5b, 0x25, 0x26, 0xb2, 0x0c,
};

/**
 * ruxc_auth_selftest() - known answers of the PRF and of ECDH
 *
 * Return: 0, -EBADMSG for a wrong answer, or an errno from the crypto API.
 */
int ruxc_auth_selftest(void)
{
	u8 out[sizeof(st_prf_out)], pub[RUXC_AUTH_PUB_LEN];
	u8 x[RUXC_AUTH_SECRET_LEN];
	struct ruxc_ecdh *e;
	int err;

	ruxc_prf(st_prf_key, sizeof(st_prf_key), "test label", st_prf_seed,
		 sizeof(st_prf_seed), out, sizeof(out));
	if (memcmp(out, st_prf_out, sizeof(out)))
		return -EBADMSG;

	err = ruxc_ecdh_new(&e, ruxc_auth_kat_priv);
	if (err)
		return err;
	err = ruxc_ecdh_public(e, pub);
	if (!err)
		err = ruxc_ecdh_shared(e, ruxc_auth_kat_client_pub, x);
	ruxc_ecdh_free(e);
	if (!err && (memcmp(pub, ruxc_auth_kat_host_pub, sizeof(pub)) ||
		     memcmp(x, ruxc_auth_kat_shared, sizeof(x))))
		err = -EBADMSG;
	return err;
}
