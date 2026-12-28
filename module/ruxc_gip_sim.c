// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * Simulated controller for tests only: answers the host side in
 * ruxc_gip.c as a controller would, from the same description (xone's
 * bus/ and auth/ code, chunk sizes and the AUTH layout of a Windows USB
 * capture). It announces as a Series X|S pad (045e:0b12, firmware
 * 5.23.6.0), sends a 291-byte identify reply in 122-byte chunks (the
 * gamepad class and the Share and DLI interfaces of a Series S, then
 * zeros), a STATUS after the first LED command, and runs the controller's half
 * of auth2 with its own P-256 key. Its certificate is filler: the host
 * does not check certificates (neither does xone). After the first rumble
 * that moves a motor it sends an input script (every control once, the
 * Guide key) and a STATUS with another battery reading. After that it
 * leaves as set at init: at the next rumble stop, at the next rumble that
 * runs a motor (so the host must stop the motors as it goes), or never.
 * Told to switch off, it leaves at any stage, unless it is made deaf to that.
 * Asked for its serial number, it tells fourteen zeros or refuses.
 *
 * A headset or Chatpad can be plugged into it, which announces itself after
 * the first LED command and is unplugged and plugged in again at the end of
 * the input script. Its ids are made up, its class name is the one xone
 * knows. The Chatpad describes a plain boot keyboard (a real one's descriptor
 * was never captured); once powered on it types at the end of the script.
 *
 * A headset agrees to one of its formats, reports its volume once powered on
 * and at each change, and its microphone records what it plays.
 *
 * It can be another model than a Series S, whose script then also has that
 * model's paddles and profiles, in the layouts that xone and xpad read;
 * nothing in them comes from a real controller. It can also be a headset that
 * is paired with the receiver itself, an arcade stick or wheel, which say what
 * they have when asked, or a Rock Band 4 instrument. All but the headset send
 * one report with held controls, in the layouts that ruxc_controls.c reads
 * and from the same sources.
 */
#include <linux/errno.h>
#include <linux/random.h>
#include <linux/string.h>
#include <linux/unaligned.h>

#include "ruxc_gip.h"

#define SIM_IDENTIFY_LEN	291
#define SIM_ACCESSORY		1	/* GIP client id of what is plugged in */
#define SIM_VENDOR		0x045e
#define SIM_POWER_OFF		0x04
#define SIM_POWER_ON		0x00
#define SIM_POWER_SLEEP		0x01
#define SIM_SERIAL_LEN		14	/* as in a Windows USB capture */
#define SIM_SERIAL_REFUSED	0x01
#define SIM_STATUS_FIRST	0x86	/* standard, high (both real pads) */
#define SIM_STATUS_SCRIPT	0x99	/* rechargeable, normal, charging */

/* By enum ruxc_sim_model: name in test_pads, product, firmware. */
static const struct {
	const char *name;
	u16 product;
	u8 major, minor;
} sim_models[] = {
	[RUXC_SIM_SERIES_S] = { "series-s", 0x0b12, 5, 23 },
	[RUXC_SIM_ONE] = { "one", 0x02ea, 5, 23 },
	[RUXC_SIM_ELITE] = { "elite", 0x02e3, 5, 23 },
	[RUXC_SIM_ELITE2_OLD] = { "elite2-fw4", 0x0b00, 4, 8 },
	[RUXC_SIM_ELITE2_5] = { "elite2-fw5.7", 0x0b00, 5, 7 },
	[RUXC_SIM_ELITE2] = { "elite2", 0x0b00, 5, 23 },
	[RUXC_SIM_ADAPTIVE] = { "adaptive", 0x0b0a, 5, 23 },
	/* Made up. */
	[RUXC_SIM_OWN_HEADSET] = { "headset", 0, 1, 0 },
	[RUXC_SIM_STICK] = { "stick", 0, 1, 0 },
	[RUXC_SIM_WHEEL] = { "wheel", 0, 1, 0 },
	[RUXC_SIM_STRATOCASTER] = { "stratocaster", 0, 1, 0 },
	[RUXC_SIM_JAGUAR] = { "jaguar", 0, 1, 0 },
	[RUXC_SIM_DRUMS] = { "drums", 0, 1, 0 },
};

static const char * const sim_plugged[] = {
	[RUXC_SIM_HEADSET] = "headset",
	[RUXC_SIM_CHATPAD] = "chatpad",
};

/* An arcade stick with eight buttons and an analogue lever of 16 bits. */
static const u8 sim_stick_config[] = { 8, 0, 0, 16 };
/* A wheel of 16 bits, throttle and brake of 10, clutch and handbrake of 8. */
static const u8 sim_wheel_config[] = { 16, 10, 10, 8, 8, 14, 1, 132, 3, 1, 0 };

/* A and the seventh button, the lever up (also as D-pad), an eighth right. */
static const u8 sim_stick_held[] = {
	0x10, 0x01, 0x00, 0x90, 0x00, 0x00, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	0x40, 0, 0, 0,
};

/*
 * B, turned a quarter to the left, half throttle, some brake, clutch and
 * handbrake, third of six gears, 900 degrees.
 */
static const u8 sim_wheel_held[] = {
	0x20, 0, 0x00, 0x40, 0x00, 0x02, 0x64, 0, 0x32, 0, 0x14, 0xa6, 3,
	0x84, 0x03, 0, 0xf0,
};

/* Strummed down; tilt, whammy, slider; upper green and lower orange. */
static const u8 sim_stratocaster_held[] = { 0x00, 0x02, 11, 22, 33, 0x01, 0x10 };
/* Menu, lower yellow; tilt, whammy. */
static const u8 sim_jaguar_held[] = { 0x84, 0x40, 11, 22 };
/* X, first pedal, red pad, green cymbal. */
static const u8 sim_drums_held[] = { 0x80, 0x10, 0x40, 0x00, 0x00, 0x10 };

/* By enum ruxc_sim_model: those that are no gamepads and get no light. */
static const struct {
	const char *class;
	const u8 *held;
	size_t held_len;
} sim_others[] = {
	[RUXC_SIM_STICK] = {
		"Windows.Xbox.Input.ArcadeStick",
		sim_stick_held, sizeof(sim_stick_held),
	},
	[RUXC_SIM_WHEEL] = {
		"Windows.Xbox.Input.Wheel",
		sim_wheel_held, sizeof(sim_wheel_held),
	},
	[RUXC_SIM_STRATOCASTER] = {
		"MadCatz.Xbox.Guitar.Stratocaster",
		sim_stratocaster_held, sizeof(sim_stratocaster_held),
	},
	[RUXC_SIM_JAGUAR] = {
		"PDP.Xbox.Guitar.Jaguar",
		sim_jaguar_held, sizeof(sim_jaguar_held),
	},
	[RUXC_SIM_DRUMS] = {
		"MadCatz.Xbox.Drums.Glam",
		sim_drums_held, sizeof(sim_drums_held),
	},
};

static bool ruxc_sim_is_other(const struct ruxc_gip_sim *sim)
{
	return sim->model < ARRAY_SIZE(sim_others) &&
	       sim_others[sim->model].class;
}

/* Mad Catz instruments have no link key. */
static bool ruxc_sim_keyless(const struct ruxc_gip_sim *sim)
{
	return sim->model == RUXC_SIM_STRATOCASTER ||
	       sim->model == RUXC_SIM_DRUMS;
}

/**
 * ruxc_gip_sim_model() - entry of a comma-separated list of models
 * @list: the list, or NULL
 * @index: which entry, from 0
 * @plugged: set to what is plugged in: "+headset" or "+chatpad" at its end
 *
 * Return: the enum ruxc_sim_model, a Series S where the list is shorter or
 * the model left out, or -EINVAL for an unknown name.
 */
int ruxc_gip_sim_model(const char *list, int index,
		       enum ruxc_sim_plugged *plugged)
{
	size_t len, n;
	int i;

	*plugged = RUXC_SIM_NOTHING;

	while (list && index--) {
		list = strchr(list, ',');
		if (list)
			list++;
	}
	len = list ? strcspn(list, "+,\n") : 0;
	if (len < (list ? strcspn(list, ",\n") : 0)) {
		const char *name = list + len + 1;

		n = strcspn(name, ",\n");
		for (i = RUXC_SIM_HEADSET; i < ARRAY_SIZE(sim_plugged); i++)
			if (strlen(sim_plugged[i]) == n &&
			    !strncmp(name, sim_plugged[i], n))
				break;
		if (i == ARRAY_SIZE(sim_plugged))
			return -EINVAL;
		*plugged = i;
	}
	if (!len)
		return RUXC_SIM_SERIES_S;
	for (i = 0; i < ARRAY_SIZE(sim_models); i++)
		if (strlen(sim_models[i].name) == len &&
		    !strncmp(list, sim_models[i].name, len))
			return i;
	return -EINVAL;
}

static void ruxc_sim_emit(struct ruxc_gip_sim *sim, u8 cmd, u8 opt, u8 seq,
			  const u8 *payload, size_t len)
{
	u8 out[RUXC_GIP_PAD_CHUNK + 16];
	int n;

	n = ruxc_gip_encode(out, sizeof(out), cmd, opt, seq, -1, payload, len);
	if (n > 0)
		sim->emit(sim->ctx, out, n);
}

static void ruxc_sim_pump(struct ruxc_gip_sim *sim)
{
	u8 out[RUXC_GIP_PAD_CHUNK + 16];
	int n;

	while ((n = ruxc_gip_tx_next(&sim->tx, out, sizeof(out))) > 0)
		sim->emit(sim->ctx, out, n);
}

/* A message for the host: one packet, or chunks driven by its ACKs. */
static void ruxc_sim_send(struct ruxc_gip_sim *sim, u8 cmd, u8 seq,
			  const u8 *data, size_t len)
{
	u8 opt = RUXC_GIP_OPT_INTERNAL | RUXC_GIP_OPT_ACK;

	if (len <= RUXC_GIP_PAD_CHUNK) {
		ruxc_sim_emit(sim, cmd, opt, seq, data, len);
		return;
	}
	if (!ruxc_gip_tx_init(&sim->tx, cmd, RUXC_GIP_OPT_INTERNAL, seq, data,
			      len, RUXC_GIP_PAD_CHUNK, true))
		ruxc_sim_pump(sim);
}

static u8 ruxc_sim_next(u8 *seq)
{
	*seq = *seq == 0xff ? 1 : *seq + 1;
	return *seq;
}

int ruxc_gip_sim_init(struct ruxc_gip_sim *sim,
		      void (*emit)(void *ctx, const u8 *gip, size_t len),
		      void *ctx, enum ruxc_sim_leave leave)
{
	int err;

	memset(sim, 0, sizeof(*sim));
	sim->emit = emit;
	sim->ctx = ctx;
	sim->leave = leave;
	ruxc_gip_rx_init(&sim->rx, 0, sim->rx_buf, sizeof(sim->rx_buf));
	get_random_bytes(sim->random_client, sizeof(sim->random_client));
	err = ruxc_ecdh_new(&sim->ecdh, NULL);
	if (!err)
		err = ruxc_ecdh_public(sim->ecdh, sim->pub);
	if (err) {
		ruxc_ecdh_free(sim->ecdh);
		sim->ecdh = NULL;
	}
	return err;
}

void ruxc_gip_sim_free(struct ruxc_gip_sim *sim)
{
	ruxc_ecdh_free(sim->ecdh);
	sim->ecdh = NULL;
	memzero_explicit(sim->master, sizeof(sim->master));
	memzero_explicit(sim->key, sizeof(sim->key));
	memzero_explicit(&sim->transcript, sizeof(sim->transcript));
}

/* Announce: radio address (zero here), then the device ids. */
void ruxc_gip_sim_start(struct ruxc_gip_sim *sim)
{
	const u16 fw[4] = { sim_models[sim->model].major,
			    sim_models[sim->model].minor, 6, 0 };
	static const u16 hw[4] = { 8, 2, 1, 1 };	/* made up */
	u8 p[RUXC_GIP_ANNOUNCE_LEN] = { };
	int i;

	put_unaligned_le16(SIM_VENDOR, p + 8);
	put_unaligned_le16(sim_models[sim->model].product, p + 10);
	for (i = 0; i < 4; i++) {
		put_unaligned_le16(fw[i], p + 12 + 2 * i);
		put_unaligned_le16(hw[i], p + 20 + 2 * i);
	}
	ruxc_sim_emit(sim, RUXC_GIP_ANNOUNCE, RUXC_GIP_OPT_INTERNAL,
		      ruxc_sim_next(&sim->seq), p, sizeof(p));
}

/* The controls that one that is no gamepad holds. */
static void ruxc_sim_held(struct ruxc_gip_sim *sim)
{
	ruxc_sim_emit(sim, RUXC_GIP_INPUT, 0, ruxc_sim_next(&sim->seq),
		      sim_others[sim->model].held,
		      sim_others[sim->model].held_len);
}

/*
 * Keep-alive and @reports input reports, as after auth: no buttons, or what
 * one that is no gamepad holds.
 */
void ruxc_gip_sim_traffic(struct ruxc_gip_sim *sim, int reports)
{
	static const u8 keepalive[] = { 0x06 };
	u8 input[44] = { };

	ruxc_sim_emit(sim, RUXC_GIP_KEEPALIVE,
		      RUXC_GIP_OPT_INTERNAL | RUXC_GIP_OPT_ACK,
		      ruxc_sim_next(&sim->seq), keepalive, sizeof(keepalive));
	while (reports-- > 0) {
		if (ruxc_sim_is_other(sim))
			ruxc_sim_held(sim);
		else
			ruxc_sim_emit(sim, RUXC_GIP_INPUT, 0,
				      ruxc_sim_next(&sim->seq), input,
				      sizeof(input));
	}
}

/* A client AUTH data message; data header and body enter the transcript. */
static void ruxc_sim_auth_data(struct ruxc_gip_sim *sim, u8 hs, u8 cmd,
			       const u8 *body, size_t len)
{
	u8 *m = sim->msg;
	size_t total = RUXC_AUTH_HS_HDR + RUXC_AUTH_DATA_HDR + len;

	if (WARN_ON(total > sizeof(sim->msg)))
		return;
	m[0] = 0x00;
	m[1] = 0xc2;
	m[2] = 0x00;
	m[3] = hs;
	put_unaligned_be16(len + RUXC_AUTH_DATA_HDR, m + 4);
	m[6] = cmd;
	m[7] = 2;
	put_unaligned_be16(len, m + 8);
	if (body)
		memcpy(m + 10, body, len);
	else
		memset(m + 10, 0, len);
	if (hs == cmd)
		sha256_update(&sim->transcript, m + RUXC_AUTH_HS_HDR,
			      total - RUXC_AUTH_HS_HDR);
	ruxc_sim_send(sim, RUXC_GIP_AUTH, ruxc_sim_next(&sim->auth_seq), m,
		      total);
}

static void ruxc_sim_finished(struct ruxc_gip_sim *sim, const char *label,
			      u8 *out)
{
	struct sha256_ctx copy = sim->transcript;
	u8 hash[SHA256_DIGEST_SIZE];

	sha256_final(&copy, hash);
	ruxc_prf(sim->master, sizeof(sim->master), label, hash, sizeof(hash),
		 out, SHA256_DIGEST_SIZE);
}

static void ruxc_sim_seed(struct ruxc_gip_sim *sim, u8 *seed)
{
	memcpy(seed, sim->random_host, RUXC_AUTH_RANDOM_LEN);
	memcpy(seed + RUXC_AUTH_RANDOM_LEN, sim->random_client,
	       RUXC_AUTH_RANDOM_LEN);
}

/* The host asked for a client message. */
static void ruxc_sim_auth_request(struct ruxc_gip_sim *sim, u8 cmd)
{
	u8 body[RUXC_AUTH_CERT_LEN];

	memset(body, 0, sizeof(body));
	switch (cmd) {
	case RUXC_AUTH_CLIENT_HELLO:
		/* Answer the v1 request as v2 ("protocol upgrade"). */
		ruxc_sim_auth_data(sim, RUXC_AUTH2_CLIENT_HELLO,
				   RUXC_AUTH_CLIENT_HELLO, NULL,
				   RUXC_AUTH_V1_HELLO_LEN);
		break;
	case RUXC_AUTH2_CLIENT_HELLO:
		memcpy(body, sim->random_client, RUXC_AUTH_RANDOM_LEN);
		ruxc_sim_auth_data(sim, cmd, cmd, body, RUXC_AUTH_HELLO_LEN);
		break;
	case RUXC_AUTH2_CLIENT_CERT:
		memset(body, 0x5a, sizeof(body));
		ruxc_sim_auth_data(sim, cmd, cmd, body, RUXC_AUTH_CERT_LEN);
		break;
	case RUXC_AUTH2_CLIENT_PUBKEY:
		memcpy(body, sim->pub, RUXC_AUTH_PUB_LEN);
		ruxc_sim_auth_data(sim, cmd, cmd, body, RUXC_AUTH_PUBKEY_LEN);
		break;
	case RUXC_AUTH2_CLIENT_FINISH:
		ruxc_sim_finished(sim, ruxc_auth_label_device, body);
		ruxc_sim_auth_data(sim, cmd, cmd, body, RUXC_AUTH_FINISH_LEN);
		break;
	default:
		sim->error = -EILSEQ;
		break;
	}
}

/* Host public key: the same secrets as the host. */
static int ruxc_sim_derive(struct ruxc_gip_sim *sim, const u8 *host_pub)
{
	u8 x[RUXC_AUTH_SECRET_LEN], secret[SHA256_DIGEST_SIZE];
	u8 seed[2 * RUXC_AUTH_RANDOM_LEN];
	int err;

	err = ruxc_ecdh_shared(sim->ecdh, host_pub, x);
	if (err)
		return err;
	sha256(x, sizeof(x), secret);
	ruxc_sim_seed(sim, seed);
	ruxc_prf(secret, sizeof(secret), ruxc_auth_label_master, seed,
		 sizeof(seed), sim->master, sizeof(sim->master));
	memzero_explicit(x, sizeof(x));
	memzero_explicit(secret, sizeof(secret));
	return 0;
}

/* One complete AUTH payload from the host. */
static void ruxc_sim_auth(struct ruxc_gip_sim *sim, const u8 *d, size_t len)
{
	static const u8 ack[] = { 0x00, 0xc1, 0x00, 0x01, 0x00, 0x00 };
	const u8 *body = d + RUXC_AUTH_HS_HDR + RUXC_AUTH_DATA_HDR;
	u8 seed[2 * RUXC_AUTH_RANDOM_LEN], fin[SHA256_DIGEST_SIZE];
	size_t data_len;

	if (len == 2 && d[0] == 0x01) {
		/* Control "complete": the link key, or without a handshake. */
		if (ruxc_sim_keyless(sim)) {
			if (d[1]) {
				sim->error = -EBADMSG;
				return;
			}
			sim->done = true;
			ruxc_gip_sim_traffic(sim, 1);
			return;
		}
		ruxc_sim_seed(sim, seed);
		ruxc_prf(sim->master, sizeof(sim->master), ruxc_auth_label_key,
			 seed, sizeof(seed), sim->key, sizeof(sim->key));
		sim->done = true;
		return;
	}
	if (ruxc_sim_keyless(sim) ||
	    len < RUXC_AUTH_HS_HDR + RUXC_AUTH_TRAILER) {
		sim->error = -EBADMSG;
		return;
	}
	if (d[1] & RUXC_AUTH_OPT_REQUEST) {
		ruxc_sim_auth_request(sim, d[3]);
		return;
	}

	data_len = get_unaligned_be16(d + 4);
	if (RUXC_AUTH_HS_HDR + data_len + RUXC_AUTH_TRAILER != len) {
		sim->error = -EBADMSG;
		return;
	}
	switch (d[3]) {
	case RUXC_AUTH_HOST_HELLO:
		break;
	case RUXC_AUTH2_HOST_HELLO:
		sha256_init(&sim->transcript);
		memcpy(sim->random_host, body, RUXC_AUTH_RANDOM_LEN);
		break;
	case RUXC_AUTH2_HOST_PUBKEY:
		sim->error = ruxc_sim_derive(sim, body);
		break;
	case RUXC_AUTH2_HOST_FINISH:
		/* Checked against the transcript before this message. */
		ruxc_sim_finished(sim, ruxc_auth_label_host, fin);
		if (memcmp(fin, body, sizeof(fin)))
			sim->error = -EKEYREJECTED;
		break;
	default:
		sim->error = -EILSEQ;
		break;
	}
	if (sim->error)
		return;
	if (d[3] != RUXC_AUTH_HOST_HELLO)
		sha256_update(&sim->transcript, d + RUXC_AUTH_HS_HDR, data_len);
	ruxc_sim_emit(sim, RUXC_GIP_AUTH,
		      RUXC_GIP_OPT_INTERNAL | RUXC_GIP_OPT_ACK,
		      ruxc_sim_next(&sim->auth_seq), ack, sizeof(ack));
}

#define SIM_CLASS	35	/* in sim_identify: its name */
#define SIM_CLASS_LEN	26

/*
 * The start of a Series S identify reply as the shared protocol fixtures
 * give it: header, offset table, the class "Windows.Xbox.Input.Gamepad",
 * the Share and DLI interface GUIDs.
 */
static const u8 sim_identify[] = {
	0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x10, 0x00, 0x2d, 0x00, 0, 0,
	0x01, SIM_CLASS_LEN, 0x00, 'W', 'i', 'n', 'd', 'o', 'w', 's', '.', 'X',
	'b', 'o', 'x', '.', 'I', 'n', 'p', 'u', 't', '.', 'G', 'a',
	'm', 'e', 'p', 'a', 'd',
	0x02, 0xfe, 0xd2, 0xdd, 0xec, 0x87, 0xd3, 0x94, 0x42,
	0xbd, 0x96, 0x1a, 0x71, 0x2e, 0x3d, 0xc7, 0x7d,
	0x6b, 0xe5, 0xf2, 0x87, 0xbb, 0xc3, 0xb1, 0x49,
	0x82, 0x65, 0xff, 0xff, 0xf3, 0x77, 0x99, 0xee,
};

#define SIM_INTERFACES	61	/* in sim_identify: count, then GUIDs */
#define SIM_GUID_LEN	16

#define SIM_FORMATS_AT	80	/* in the offset table */

/* Microphone and speakers, as a wired headset on real pads lists them. */
static const struct ruxc_hs_formats sim_formats[] = {
	{ 0x09, 0x10 }, { 0x09, 0x09 },
};

/* Make identify reply @d that of a headset. */
static void ruxc_sim_describe_headset(u8 *d)
{
	memcpy(d + SIM_CLASS, "Windows.Xbox.Input.Headset", SIM_CLASS_LEN);
	d[20] = SIM_FORMATS_AT;
	d += 16 + SIM_FORMATS_AT;
	d[0] = ARRAY_SIZE(sim_formats);
	memcpy(d + 1, sim_formats, sizeof(sim_formats));
}

static void ruxc_sim_headset_emit(struct ruxc_gip_sim *sim, u8 id,
				  const u8 *payload, size_t len)
{
	ruxc_sim_emit(sim, RUXC_GIP_AUDIO_CONTROL, RUXC_GIP_OPT_INTERNAL | id,
		      ruxc_sim_next(&sim->seq), payload, len);
}

static void ruxc_sim_headset_report(struct ruxc_gip_sim *sim, u8 id)
{
	const struct ruxc_hs_volume *v = &sim->headset_volume;
	const u8 p[8] = {
		3, v->flags, v->speaker, v->balance, v->mic, v->sidetone,
	};

	if (!sim->headset_mute)
		ruxc_sim_headset_emit(sim, id, p, sizeof(p));
}

/* Plugged in or switched on: as a real one on the jack reports itself. */
static void ruxc_sim_headset_reset(struct ruxc_gip_sim *sim)
{
	static const struct ruxc_hs_volume first = {
		.flags = 0x84,
		.speaker = 0xe4,
		.balance = 0xb2,
		.mic = 0xe4,
		.sidetone = 0x80,
	};

	sim->headset_slept = false;
	memset(&sim->headset_formats, 0, sizeof(sim->headset_formats));
	sim->headset_volume = first;
}

/*
 * POWER or AUDIO_CONTROL for the headset: the order of the steps matters, as
 * nothing is known of one that gets them otherwise.
 */
static int ruxc_sim_headset(struct ruxc_gip_sim *sim, u8 id, u8 cmd,
			    const u8 *p, size_t len)
{
	struct ruxc_hs_volume *v = &sim->headset_volume;
	struct ruxc_hs_formats *f = &sim->headset_formats;
	u8 answer[3] = { 2, sim_formats[0].in, sim_formats[0].out };
	int i;

	if (cmd == RUXC_GIP_POWER && len == 1 && p[0] == SIM_POWER_SLEEP) {
		sim->headset_slept = true;
		return 0;
	}
	/* Once it was told to sleep, only with a format. */
	if (cmd == RUXC_GIP_POWER && len == 1 && p[0] == SIM_POWER_ON &&
	    (f->out || !sim->headset_slept)) {
		sim->headset_starts++;
		ruxc_sim_headset_report(sim, id);
		return 0;
	}
	if (cmd == RUXC_GIP_AUDIO_CONTROL && len == 3 && p[0] == 2 &&
	    sim->headset_slept && !f->out) {
		for (i = 0; i < ARRAY_SIZE(sim_formats); i++)
			if (p[1] == sim_formats[i].in &&
			    p[2] == sim_formats[i].out)
				*f = sim_formats[i];
		if (f->out)
			memcpy(answer, p, sizeof(answer));
		ruxc_sim_headset_emit(sim, id, answer, sizeof(answer));
		return 0;
	}
	if (cmd == RUXC_GIP_AUDIO_CONTROL && len == 8 && p[0] == 3 &&
	    sim->headset_starts) {
		for (i = 1; i < 6; i++)
			if (p[i] & RUXC_HS_WRITABLE)
				return -EBADMSG;
		sim->headset_volumes++;
		v->flags = RUXC_HS_WRITABLE | p[1];
		v->speaker = RUXC_HS_WRITABLE | p[2];
		v->balance = RUXC_HS_WRITABLE | p[3];
		v->mic = RUXC_HS_WRITABLE | p[4];
		v->sidetone = RUXC_HS_WRITABLE | p[5];
		ruxc_sim_headset_report(sim, id);
		return 0;
	}
	return -EBADMSG;
}

/**
 * ruxc_gip_sim_microphone() - what the headset records: what it plays
 * @f: its formats
 * @id: its GIP client id
 * @frame: GIP bytes of a frame with one interval of samples for it
 * @len: their number
 * @out: the GIP packet of its microphone
 * @size: size of @out
 *
 * The microphone hears the first channel, at its own rate. Holds no state, so
 * that it may be called in atomic context.
 *
 * Return: the length of the packet, or -EBADMSG if the frame is anything
 * else.
 */
int ruxc_gip_sim_microphone(const struct ruxc_hs_formats *f, u8 id,
			    const u8 *frame, size_t len, u8 *out, size_t size)
{
	unsigned int in = ruxc_hs_bytes(f->in), frames;
	unsigned int step = ruxc_hs_channels(f->out) * 2;
	unsigned int from, i, c;
	struct ruxc_gip_hdr h;
	const u8 *p;
	u8 *d;

	if (ruxc_gip_parse(frame, len, &h, &p) != len || !h.seq ||
	    h.cmd != RUXC_GIP_AUDIO || h.opt != (RUXC_GIP_OPT_INTERNAL | id) ||
	    h.len != ruxc_hs_bytes(f->out) || size < in + 8)
		return -EBADMSG;
	/* Header with a two-byte length (padded), flow rate, samples. */
	out[0] = RUXC_GIP_AUDIO;
	out[1] = h.opt;
	out[2] = h.seq;
	out[3] = 0x80 | ((in + 2) & 0x7f);
	out[4] = 0x80 | ((in + 2) >> 7);
	out[5] = 0;
	put_unaligned_le16(0, out + 6);
	d = out + 8;
	frames = in / 2 / ruxc_hs_channels(f->in);
	for (i = 0; i < frames; i++) {
		from = i * (h.len / step) / frames * step;
		for (c = 0; c < ruxc_hs_channels(f->in); c++, d += 2)
			memcpy(d, p + from, 2);
	}
	return 8 + in;
}

/*
 * The Xbox One lists DLI only (shared fixture too). What the others list was
 * never captured: the class alone.
 */
static void ruxc_sim_identify(struct ruxc_gip_sim *sim, u8 seq)
{
	u8 *d = sim->msg;
	size_t n;

	memset(d, 0, SIM_IDENTIFY_LEN);
	memcpy(d, sim_identify, SIM_INTERFACES);
	if (sim->model == RUXC_SIM_SERIES_S) {
		memcpy(d, sim_identify, sizeof(sim_identify));
	} else if (sim->model == RUXC_SIM_ONE) {
		d[SIM_INTERFACES] = 1;
		memcpy(d + SIM_INTERFACES + 1,
		       sim_identify + SIM_INTERFACES + 1 + SIM_GUID_LEN,
		       SIM_GUID_LEN);
	} else if (sim->model == RUXC_SIM_OWN_HEADSET) {
		ruxc_sim_describe_headset(d);
		ruxc_sim_headset_reset(sim);
	} else if (ruxc_sim_is_other(sim)) {
		/* The name may be longer: no interfaces after it. */
		n = strlen(sim_others[sim->model].class);
		d[SIM_CLASS - 2] = n;
		memset(d + SIM_CLASS, 0, SIM_CLASS_LEN);
		memcpy(d + SIM_CLASS, sim_others[sim->model].class, n);
		d[28] = 0;
	}
	ruxc_sim_send(sim, RUXC_GIP_IDENTIFY, seq, d, SIM_IDENTIFY_LEN);
}

#define SIM_HID_AT	100	/* in the offset table */

/* A boot keyboard: eight modifier bits, a constant byte, six keys. */
static const u8 sim_keyboard[] = {
	0x05, 0x01, 0x09, 0x06, 0xa1, 0x01, 0x05, 0x07, 0x19, 0xe0, 0x29, 0xe7,
	0x15, 0x00, 0x25, 0x01, 0x75, 0x01, 0x95, 0x08, 0x81, 0x02, 0x95, 0x01,
	0x75, 0x08, 0x81, 0x01, 0x95, 0x06, 0x75, 0x08, 0x15, 0x00, 0x25, 0x65,
	0x19, 0x00, 0x29, 0x65, 0x81, 0x00, 0xc0,
};

/* Make identify reply @d that of a Chatpad with this keyboard. */
static void ruxc_sim_describe_keyboard(u8 *d)
{
	static const u8 head[] = {
		9, 0x21, 0x11, 1, 0, 1, 0x22, sizeof(sim_keyboard), 0,
	};

	memcpy(d + SIM_CLASS, "Windows.Xbox.Input.Chatpad", SIM_CLASS_LEN);
	d[30] = SIM_HID_AT;
	d += 16 + SIM_HID_AT;
	d[0] = sizeof(head) + sizeof(sim_keyboard);
	memcpy(d + 1, head, sizeof(head));
	memcpy(d + 1 + sizeof(head), sim_keyboard, sizeof(sim_keyboard));
}

/* One packet of what is plugged in that asks for no ACK. */
static void ruxc_sim_plugged_emit(struct ruxc_gip_sim *sim, u8 cmd,
				  const u8 *payload, size_t len)
{
	ruxc_sim_emit(sim, cmd, RUXC_GIP_OPT_INTERNAL | SIM_ACCESSORY,
		      ruxc_sim_next(&sim->seq), payload, len);
}

/*
 * What the Chatpad types: A with Shift, its Guide button, then B, which is
 * still held when it is unplugged.
 */
static void ruxc_sim_type(struct ruxc_gip_sim *sim)
{
	static const u8 keys[][8] = { { 2, 0, 4 }, { }, { 0, 0, 5 } };
	static const u8 guide[][2] = { { 1, 0x5b }, { 0, 0x5b } };

	ruxc_sim_plugged_emit(sim, RUXC_GIP_HID_REPORT, keys[0], 8);
	ruxc_sim_plugged_emit(sim, RUXC_GIP_HID_REPORT, keys[1], 8);
	ruxc_sim_plugged_emit(sim, RUXC_GP_CMD_VIRTUAL_KEY, guide[0], 2);
	ruxc_sim_plugged_emit(sim, RUXC_GP_CMD_VIRTUAL_KEY, guide[1], 2);
	ruxc_sim_plugged_emit(sim, RUXC_GIP_HID_REPORT, keys[2], 8);
}

/* The announce of what is plugged in: zero address, made-up ids. */
static void ruxc_sim_plug_in(struct ruxc_gip_sim *sim)
{
	u8 p[RUXC_GIP_ANNOUNCE_LEN] = { };

	if (sim->plugged == RUXC_SIM_NOTHING)
		return;
	sim->plugged_on = false;
	ruxc_sim_headset_reset(sim);
	put_unaligned_le16(SIM_VENDOR, p + 8);
	p[12] = 1;
	ruxc_sim_plugged_emit(sim, RUXC_GIP_ANNOUNCE, p, sizeof(p));
}

static void ruxc_sim_unplug(struct ruxc_gip_sim *sim)
{
	static const u8 status[4] = { };

	if (sim->plugged != RUXC_SIM_NOTHING)
		ruxc_sim_plugged_emit(sim, RUXC_GIP_STATUS, status,
				      sizeof(status));
}

/* A packet for what is plugged in: identify request, ACK or POWER. */
static void ruxc_sim_plugged(struct ruxc_gip_sim *sim,
			     const struct ruxc_gip_hdr *h, const u8 *p)
{
	struct ruxc_gip_tx *tx = &sim->plugged_tx;
	struct ruxc_gip_ack a;
	u8 out[RUXC_GIP_PAD_CHUNK + 16];
	u8 *d = sim->msg;
	int n;

	if (sim->plugged == RUXC_SIM_NOTHING ||
	    h->opt != (RUXC_GIP_OPT_INTERNAL | SIM_ACCESSORY)) {
		sim->error = -EBADMSG;
		return;
	}
	if (h->cmd == RUXC_GIP_IDENTIFY && !h->len) {
		sim->plugged_asked++;
		memset(d, 0, SIM_IDENTIFY_LEN);
		memcpy(d, sim_identify, SIM_INTERFACES);
		if (sim->plugged == RUXC_SIM_CHATPAD)
			ruxc_sim_describe_keyboard(d);
		else
			ruxc_sim_describe_headset(d);
		n = ruxc_gip_tx_init(tx, RUXC_GIP_IDENTIFY,
				     RUXC_GIP_OPT_INTERNAL | SIM_ACCESSORY,
				     ruxc_sim_next(&sim->seq), d,
				     SIM_IDENTIFY_LEN, RUXC_GIP_PAD_CHUNK,
				     true);
	} else if (h->cmd == RUXC_GIP_ACK) {
		n = ruxc_gip_ack_parse(h, p, &a) ?: ruxc_gip_tx_ack(tx, &a);
	} else if (sim->plugged == RUXC_SIM_HEADSET) {
		n = ruxc_sim_headset(sim, SIM_ACCESSORY, h->cmd, p, h->len);
	} else if (h->cmd == RUXC_GIP_POWER && h->len == 1 &&
		   p[0] == SIM_POWER_ON && sim->plugged == RUXC_SIM_CHATPAD) {
		sim->plugged_on = true;
		sim->plugged_starts++;
		n = 0;
	} else {
		n = -EBADMSG;
	}
	if (n) {
		sim->error = n;
		return;
	}
	while ((n = ruxc_gip_tx_next(tx, out, sizeof(out))) > 0)
		sim->emit(sim->ctx, out, n);
}

#define SIM_INPUT_LEN	44	/* Series S: Share at 18, two counters */
#define SIM_BUTTON_A	0x10

static void ruxc_sim_input(struct ruxc_gip_sim *sim, u16 buttons, u16 lt,
			   u16 rt, const s16 *sticks, bool share)
{
	u8 p[SIM_INPUT_LEN] = { };
	int i;

	put_unaligned_le16(buttons, p);
	put_unaligned_le16(lt, p + 2);
	put_unaligned_le16(rt, p + 4);
	for (i = 0; i < 4; i++)
		put_unaligned_le16(sticks ? sticks[i] : 0, p + 6 + 2 * i);
	if (sim->model == RUXC_SIM_SERIES_S)
		p[18] = share;
	if (sim->model == RUXC_SIM_ELITE)
		memcpy(p + 14, p, 2);	/* before the pad's own mapping */
	ruxc_sim_emit(sim, RUXC_GIP_INPUT, 0, ruxc_sim_next(&sim->seq), p,
		      sizeof(p));
}

/* Paddles and profile held, where the model reports them. */
static void ruxc_sim_extra(struct ruxc_gip_sim *sim, u8 paddles, u8 profile)
{
	u8 p[SIM_INPUT_LEN] = { };
	u8 raw[16] = { };

	switch (sim->model) {
	case RUXC_SIM_ELITE:
		if (profile)		/* a button beside the paddles */
			p[0] = SIM_BUTTON_A;
		memcpy(p + 14, p, 2);
		p[28] = profile << 4 | paddles;
		break;
	case RUXC_SIM_ELITE2_OLD:
		p[14] = paddles;
		p[15] = profile;
		break;
	case RUXC_SIM_ELITE2_5:
		p[18] = paddles;
		p[19] = profile;
		break;
	case RUXC_SIM_ELITE2:
		if (!sim->raw_asked)
			return;
		raw[14] = paddles;
		raw[15] = profile;
		ruxc_sim_emit(sim, RUXC_GP_CMD_RAW_REPORT, 0,
			      ruxc_sim_next(&sim->seq), raw, sizeof(raw));
		return;
	case RUXC_SIM_ADAPTIVE:
		p[30] = profile;
		break;
	default:
		return;
	}
	ruxc_sim_emit(sim, RUXC_GIP_INPUT, 0, ruxc_sim_next(&sim->seq), p,
		      sizeof(p));
}

/* Each paddle alone, then all in each other profile, then rest. */
static void ruxc_sim_extras(struct ruxc_gip_sim *sim)
{
	u8 mapped[SIM_INPUT_LEN] = { SIM_BUTTON_A };
	bool paddles = sim->model != RUXC_SIM_ADAPTIVE;
	int i, profiles = 3;

	if (sim->model == RUXC_SIM_SERIES_S || sim->model == RUXC_SIM_ONE)
		return;
	if (sim->model == RUXC_SIM_ELITE) {
		/*
		 * The last paddle mapped onto A by the controller: A only in
		 * the mapped buttons, so this is no paddle of its own. Not
		 * the first one, which is pressed next.
		 */
		mapped[28] = 8;
		ruxc_sim_emit(sim, RUXC_GIP_INPUT, 0,
			      ruxc_sim_next(&sim->seq), mapped,
			      sizeof(mapped));
		profiles = 1;
	}
	for (i = 0; paddles && i < 4; i++)
		ruxc_sim_extra(sim, BIT(i), 0);
	for (i = 1; i <= profiles; i++)
		ruxc_sim_extra(sim, paddles ? 0x0f : 0, i);
	ruxc_sim_extra(sim, 0, 0);
}

/* @byte: connected, charge, kind and level of the battery. */
static void ruxc_sim_status(struct ruxc_gip_sim *sim, u8 byte)
{
	u8 p[4] = { byte };

	ruxc_sim_emit(sim, RUXC_GIP_STATUS, RUXC_GIP_OPT_INTERNAL,
		      ruxc_sim_next(&sim->seq), p, sizeof(p));
}

/*
 * A, every button, D-pad up left, down right, both triggers, stick
 * corners (left up left, right down right), Share, rest, the model's own
 * controls, Guide down, up, then the changed battery; what is plugged in is
 * unplugged and plugged in again.
 */
static void ruxc_sim_script(struct ruxc_gip_sim *sim)
{
	static const s16 corners[4] = { -32768, 32767, 32767, -32768 };
	u8 guide[2] = { 1, 0x5b };

	ruxc_sim_input(sim, 0x0010, 0, 0, NULL, false);
	ruxc_sim_input(sim, 0xf0fc, 0, 0, NULL, false);
	ruxc_sim_input(sim, 0x0500, 0, 0, NULL, false);
	ruxc_sim_input(sim, 0x0a00, 0, 0, NULL, false);
	ruxc_sim_input(sim, 0, 1023, 1023, NULL, false);
	ruxc_sim_input(sim, 0, 0, 0, corners, false);
	ruxc_sim_input(sim, 0, 0, 0, NULL, true);
	ruxc_sim_input(sim, 0, 0, 0, NULL, false);
	ruxc_sim_extras(sim);
	ruxc_sim_emit(sim, RUXC_GP_CMD_VIRTUAL_KEY,
		      RUXC_GIP_OPT_INTERNAL | RUXC_GIP_OPT_ACK,
		      ruxc_sim_next(&sim->seq), guide, sizeof(guide));
	guide[0] = 0;
	ruxc_sim_emit(sim, RUXC_GP_CMD_VIRTUAL_KEY,
		      RUXC_GIP_OPT_INTERNAL | RUXC_GIP_OPT_ACK,
		      ruxc_sim_next(&sim->seq), guide, sizeof(guide));
	ruxc_sim_status(sim, SIM_STATUS_SCRIPT);
	if (sim->plugged_on)
		ruxc_sim_type(sim);
	ruxc_sim_unplug(sim);
	ruxc_sim_plug_in(sim);
}

static void ruxc_sim_rumble(struct ruxc_gip_sim *sim,
			    const struct ruxc_gip_hdr *h, const u8 *p)
{
	bool running;

	if (h->len < RUXC_GP_RUMBLE_LEN)
		return;
	sim->rumble.left_trigger = p[2];
	sim->rumble.right_trigger = p[3];
	sim->rumble.left = p[4];
	sim->rumble.right = p[5];
	running = p[2] || p[3] || p[4] || p[5];
	sim->rumbles++;
	if (!sim->script_sent && running) {
		sim->script_sent = true;
		sim->script_now = true;
		ruxc_sim_script(sim);
	} else if (sim->script_sent) {
		if (sim->leave == RUXC_SIM_LEAVE_AT_STOP && !running)
			sim->leaving = true;
		else if (sim->leave == RUXC_SIM_LEAVE_RUNNING && running)
			sim->leaving = true;
	}
}

/* A report request: what a stick or wheel has, then what it holds. */
static void ruxc_sim_describe(struct ruxc_gip_sim *sim,
			      const struct ruxc_gip_hdr *h, const u8 *p)
{
	const u8 *config;
	size_t len;

	if (sim->model == RUXC_SIM_STICK && h->len == 1 &&
	    p[0] == RUXC_GIP_STATIC_CONFIG) {
		config = sim_stick_config;
		len = sizeof(sim_stick_config);
	} else if (sim->model == RUXC_SIM_WHEEL && h->len == 3 &&
		   !p[0] && !p[1] && !p[2]) {
		config = sim_wheel_config;
		len = sizeof(sim_wheel_config);
	} else {
		sim->error = -EBADMSG;
		return;
	}
	sim->described++;
	ruxc_sim_emit(sim, RUXC_GIP_STATIC_CONFIG, 0, ruxc_sim_next(&sim->seq),
		      config, len);
	ruxc_sim_held(sim);
}

/* Fourteen zeros as the serial number, or none. */
static void ruxc_sim_serial(struct ruxc_gip_sim *sim,
			    const struct ruxc_gip_hdr *h, const u8 *p)
{
	const struct ruxc_gip_ack a = {
		.cmd = h->cmd,
		.seq = h->seq,
		.length = h->len,
	};
	u8 out[2 + SIM_SERIAL_LEN] = { RUXC_GIP_GET_SERIAL };
	u8 ack[16];
	int n;

	if (h->len != 1 || p[0] != RUXC_GIP_GET_SERIAL || ruxc_sim_keyless(sim) ||
	    !(h->opt & RUXC_GIP_OPT_ACK)) {
		sim->error = -EBADMSG;
		return;
	}
	sim->serial_asked++;
	n = ruxc_gip_ack_encode(ack, sizeof(ack), &a);
	if (n > 0)
		sim->emit(sim->ctx, ack, n);
	out[1] = sim->no_serial ? SIM_SERIAL_REFUSED : 0;
	memset(out + 2, '0', SIM_SERIAL_LEN);
	ruxc_sim_send(sim, RUXC_GIP_EXTENDED, ruxc_sim_next(&sim->seq), out,
		      sim->no_serial ? 2 : sizeof(out));
}

static void ruxc_sim_packet(struct ruxc_gip_sim *sim,
			    const struct ruxc_gip_hdr *h, const u8 *p)
{
	struct ruxc_gip_ack a;
	int ret;

	if (h->opt & RUXC_GIP_OPT_CLIENT) {
		ruxc_sim_plugged(sim, h, p);
		return;
	}
	if (h->opt & RUXC_GIP_OPT_CHUNK) {
		ret = ruxc_gip_rx_accept(&sim->rx, h, p, &a);
		if (ret == RUXC_GIP_RX_ACK) {
			u8 out[16];
			int n = ruxc_gip_ack_encode(out, sizeof(out), &a);

			if (n > 0)
				sim->emit(sim->ctx, out, n);
		} else if (ret == RUXC_GIP_RX_COMPLETE &&
			   h->cmd == RUXC_GIP_AUTH) {
			ruxc_sim_auth(sim, sim->rx.buf, sim->rx.len);
		}
		return;
	}

	if (sim->model == RUXC_SIM_OWN_HEADSET &&
	    (h->cmd == RUXC_GIP_AUDIO_CONTROL ||
	     (h->cmd == RUXC_GIP_POWER && h->len == 1 &&
	      p[0] != SIM_POWER_OFF))) {
		ret = ruxc_sim_headset(sim, 0, h->cmd, p, h->len);
		if (ret)
			sim->error = ret;
		return;
	}

	switch (h->cmd) {
	case RUXC_GIP_ACK:
		if (!ruxc_gip_ack_parse(h, p, &a) &&
		    !ruxc_gip_tx_ack(&sim->tx, &a))
			ruxc_sim_pump(sim);
		break;
	case RUXC_GIP_IDENTIFY:
		ruxc_sim_identify(sim, ruxc_sim_next(&sim->seq));
		break;
	case RUXC_GIP_LED:
		if (!(h->opt & RUXC_GIP_OPT_INTERNAL)) {
			ruxc_sim_describe(sim, h, p);
			break;
		}
		if (h->len != RUXC_GP_LIGHT_LEN || ruxc_sim_is_other(sim)) {
			sim->error = -EBADMSG;
			break;
		}
		sim->light.mode = p[1];
		sim->light.brightness = p[2];
		if (!sim->lights++) {
			ruxc_sim_status(sim, SIM_STATUS_FIRST);
			ruxc_sim_plug_in(sim);
		}
		break;
	case RUXC_GIP_AUDIO_CONTROL:
		sim->error = -EBADMSG;
		break;
	case RUXC_GIP_POWER:
		if (h->len != 1 || p[0] != SIM_POWER_OFF) {
			/* No LED command follows. */
			if (ruxc_sim_is_other(sim)) {
				ruxc_sim_status(sim, SIM_STATUS_FIRST);
				ruxc_sim_plug_in(sim);
			}
			break;
		}
		sim->power_offs++;
		if (!sim->deaf) {
			sim->off = true;
			sim->leaving = true;
		}
		break;
	case RUXC_GP_CMD_RAW_REQUEST:
		if (sim->model == RUXC_SIM_ELITE2 && h->len == 2 &&
		    p[0] == 0x07 && !p[1] && h->opt & RUXC_GIP_OPT_ACK)
			sim->raw_asked = true;
		else
			sim->error = -EBADMSG;
		break;
	case RUXC_GIP_EXTENDED:
		ruxc_sim_serial(sim, h, p);
		break;
	case RUXC_GIP_AUTH:
		ruxc_sim_auth(sim, p, h->len);
		break;
	case RUXC_GP_CMD_RUMBLE:
		if (ruxc_sim_is_other(sim))
			sim->error = -EBADMSG;
		ruxc_sim_rumble(sim, h, p);
		break;
	default:
		break;
	}
}

/* One GIP frame from the host. */
void ruxc_gip_sim_host(struct ruxc_gip_sim *sim, const u8 *frame,
		       size_t len)
{
	struct ruxc_gip_hdr h;
	const u8 *p;
	int n;

	while (len) {
		n = ruxc_gip_parse(frame, len, &h, &p);
		if (n < 0) {
			sim->error = n;
			return;
		}
		sim->host_packets++;
		ruxc_sim_packet(sim, &h, p);
		frame += n;
		len -= n;
	}
}
