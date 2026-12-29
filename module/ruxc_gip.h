/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * GIP layer: packets, chunked transfers and the host side of one wireless
 * controller (announce, identify, power and LED, authentication, link key).
 *
 * It knows nothing about the receiver and nothing about input devices. A
 * transport hands it the GIP bytes of each data frame from a client
 * (ruxc_gip_receive()) and says when the link is encrypted
 * (ruxc_gip_protected()); what it is asked to do is struct
 * ruxc_gip_transport_ops. The drivers above hear what happens through struct
 * ruxc_gip_events. What depends on the kind of device is in its struct
 * ruxc_gip_driver (ruxc_driver.h).
 * Client add and remove are ruxc_gip_client_init() and
 * ruxc_gip_client_wipe(). No USB access; covered by ruxc_kunit.c.
 */
#ifndef RUXC_GIP_H
#define RUXC_GIP_H

#include <linux/types.h>

#include "ruxc_auth.h"
#include "ruxc_controls.h"
#include "ruxc_gamepad.h"
#include "ruxc_headset.h"

struct ruxc_gip_driver;
struct device;

#define RUXC_GIP_SEND_CHUNK	58	/* host send fragment (xone) */
#define RUXC_GIP_PAD_CHUNK	122	/* controller fragment (capture) */
#define RUXC_GIP_RX_MAX	2304	/* one 802.11 frame body */
#define RUXC_GIP_AUDIO_MAX	4096
#define RUXC_GIP_PACKETS_MAX	5	/* packets read from one frame */
#define RUXC_GIP_CHUNK_BUF	4096	/* reassembly buffer per client */
#define RUXC_GIP_TX_MAX	1024	/* one chunked send */
#define RUXC_GIP_ANNOUNCE_LEN	28
#define RUXC_GIP_ACCESSORIES	15	/* GIP client ids 1 to 15 */
#define RUXC_GIP_ACC_IDENTIFY	4096	/* largest identify reply of one */
#define RUXC_GIP_AUTH_ATTEMPTS	3
/* An announce this soon after an identify request is a repeat (xone). */
#define RUXC_GIP_ANNOUNCE_MS	100
/*
 * A gamepad's exchange that has not moved for this long is started again,
 * also if the controller sends no keep-alives (as ruxone-us). Those come
 * every second and are quicker.
 */
#define RUXC_GIP_AUTH_WAIT_MS	3000

/* Commands. */
#define RUXC_GIP_ACK		0x01
#define RUXC_GIP_ANNOUNCE	0x02
#define RUXC_GIP_STATUS	0x03
#define RUXC_GIP_IDENTIFY	0x04
#define RUXC_GIP_POWER		0x05
#define RUXC_GIP_AUTH		0x06
#define RUXC_GIP_AUDIO_CONTROL	0x08
#define RUXC_GIP_LED		0x0a
#define RUXC_GIP_REPORT_REQUEST 0x0a	/* not internal: to sticks, wheels */
#define RUXC_GIP_HID_REPORT	0x0b	/* of a Chatpad */
#define RUXC_GIP_EXTENDED	0x1e
#define RUXC_GIP_KEEPALIVE	0x1f
#define RUXC_GIP_INPUT		0x20
#define RUXC_GIP_STATIC_CONFIG	0x21	/* not internal: their controls */
#define RUXC_GIP_AUDIO		0x60

/* Option bits; the low four are the GIP client id. */
#define RUXC_GIP_OPT_ACK	0x10
#define RUXC_GIP_OPT_INTERNAL	0x20
#define RUXC_GIP_OPT_START	0x40
#define RUXC_GIP_OPT_CHUNK	0x80
#define RUXC_GIP_OPT_CLIENT	0x0f

/* Sub-command of EXTENDED, and the length of the number (xone). */
#define RUXC_GIP_GET_SERIAL	0x04
#define RUXC_GIP_SERIAL_MIN	12
#define RUXC_GIP_SERIAL_MAX	32

struct ruxc_gip_hdr {
	u8 cmd;
	u8 opt;
	u8 seq;
	u16 len;		/* payload length */
	u16 offset;		/* chunk offset (total length in a start) */
};

struct ruxc_gip_ack {
	u8 cmd;
	u8 client;
	u8 seq;
	u16 length;		/* bytes received so far */
	u16 remaining;
};

int ruxc_gip_parse(const u8 *in, size_t len, struct ruxc_gip_hdr *h,
		   const u8 **payload);
int ruxc_gip_encode(u8 *out, size_t size, u8 cmd, u8 opt, u8 seq,
		    int offset, const u8 *payload, size_t len);
int ruxc_gip_ack_encode(u8 *out, size_t size, const struct ruxc_gip_ack *a);
int ruxc_gip_ack_parse(const struct ruxc_gip_hdr *h, const u8 *payload,
		       struct ruxc_gip_ack *a);

/*
 * Reassembly of one chunked transfer from a client. Without @buf it is
 * acknowledged but not kept.
 */
struct ruxc_gip_rx {
	u8 *buf;
	u16 cap;
	u8 client;
	bool active;
	u16 len, received;
	u8 cmd, opt, seq;
	bool asked;			/* told where a chunk is missing */
	u8 repeats;			/* acknowledgments without progress */
	unsigned long said;		/* jiffies: last one, or progress */
};

#define RUXC_GIP_RX_PENDING	0
#define RUXC_GIP_RX_ACK	1	/* send @ack */
#define RUXC_GIP_RX_COMPLETE	2	/* len bytes, in buf if set */

/* A transfer that stands still is acknowledged again (xone). */
#define RUXC_GIP_CHUNK_MS	100
#define RUXC_GIP_CHUNK_REPEATS	5

void ruxc_gip_rx_init(struct ruxc_gip_rx *rx, u8 client, u8 *buf, u16 cap);
int ruxc_gip_rx_accept(struct ruxc_gip_rx *rx, const struct ruxc_gip_hdr *h,
		       const u8 *payload, struct ruxc_gip_ack *ack);
bool ruxc_gip_rx_again(struct ruxc_gip_rx *rx, struct ruxc_gip_ack *ack,
		       u64 *wait_ms);
void ruxc_gip_rx_clear(struct ruxc_gip_rx *rx);

/* One chunked transfer to a client, driven by its acknowledgments. */
struct ruxc_gip_tx {
	u8 data[RUXC_GIP_TX_MAX];
	u16 len, sent, acked, allowed, chunk;
	u8 cmd, opt, seq, retries;
	bool active, waiting, ack_every;
};

int ruxc_gip_tx_init(struct ruxc_gip_tx *tx, u8 cmd, u8 opt, u8 seq,
		     const u8 *data, size_t len, u16 chunk, bool ack_every);
int ruxc_gip_tx_next(struct ruxc_gip_tx *tx, u8 *out, size_t size);
int ruxc_gip_tx_ack(struct ruxc_gip_tx *tx, const struct ruxc_gip_ack *a);
void ruxc_gip_tx_clear(struct ruxc_gip_tx *tx);

struct ruxc_gip_id {
	u16 vendor, product;		/* 0 if the announce was unreadable */
	u16 version;			/* firmware major << 8 | minor */
};

/* The driver's answer when an accessory it wants may be powered on. */
enum ruxc_gip_start {
	RUXC_GIP_START_NOW,
	/* Asked again at its next message or the controller's keep-alive. */
	RUXC_GIP_START_LATER,
	RUXC_GIP_START_NEVER,
};

/*
 * What the GIP layer needs from the transport that carries it, per client.
 * Another transport (a cable) would bring its own table.
 */
struct ruxc_gip_transport_ops {
	/* The GIP bytes of one data frame; an error if they did not go out. */
	int (*send)(void *port, const u8 *gip, size_t len);
	/* The link key, after the frames sent before. */
	int (*install_key)(void *port, const u8 *key);
	/*
	 * May another headset with this many channels to play run? Needed if
	 * there are events for headsets.
	 */
	bool (*headset_room)(void *port, unsigned int channels);
};

/*
 * What it tells the drivers above it, per client. Every one is optional but
 * for the groups named below.
 */
struct ruxc_gip_events {
	/* The controller's input counts from now on. */
	void (*ready)(void *ctx);
	/*
	 * After ready(): the controls of an instrument, arcade stick or wheel
	 * are known, so its input device can be created. Once more if a stick
	 * answers late. For a gamepad it is not called.
	 */
	void (*controls)(void *ctx, const struct ruxc_controls *k);
	void (*input)(void *ctx, u8 cmd, const u8 *data, size_t len);
	void (*status)(void *ctx, const u8 *data, size_t len);
	/* Printable ASCII, not terminated. */
	void (*serial)(void *ctx, const u8 *serial, size_t len);
	/*
	 * An accessory (GIP client id @id, 1 to 15) was plugged in and
	 * identified itself, or is gone. Not called at client_wipe(). The
	 * first returns whether the driver wants it powered on; then the other
	 * three are needed.
	 */
	bool (*accessory)(void *ctx, u8 id, const struct ruxc_gip_id *dev,
			  const u8 *identify, size_t len);
	void (*accessory_gone)(void *ctx, u8 id);
	/*
	 * A wanted one is about to be powered on: the controller is
	 * authenticated and its link protected.
	 */
	enum ruxc_gip_start (*accessory_start)(void *ctx, u8 id);
	/*
	 * It announced itself again or could not be powered on: nothing it
	 * reported counts any more. accessory_start() follows.
	 */
	void (*accessory_stopped)(void *ctx, u8 id);
	/*
	 * A HID report or virtual key of one that is on. This is what somebody
	 * types: never log it.
	 */
	void (*accessory_input)(void *ctx, u8 id, u8 cmd, const u8 *data,
				size_t len);
	/* A headset, on the jack or the device itself; all four or none. */
	/* Samples may go both ways from now on, until headset_off(). */
	void (*headset_on)(void *ctx, const struct ruxc_headset *h);
	void (*headset_off)(void *ctx);
	/* Its volume, after headset_on() and at each change. */
	void (*headset_volume)(void *ctx, const struct ruxc_hs_volume *v);
	/* What its microphone recorded. */
	void (*headset_samples)(void *ctx, const u8 *data, size_t len);
};

/* A client's place between the two. */
struct ruxc_gip_link {
	const struct ruxc_gip_transport_ops *transport;
	void *port;			/* for the transport */
	const struct ruxc_gip_events *events;
	void *ctx;			/* for the events */
	struct device *dev;		/* for messages */
	int id;				/* client number in messages */
	bool auth_must_fail;		/* tests: every exchange fails */
};

enum ruxc_gip_stage {
	RUXC_GIP_NEW,
	RUXC_GIP_IDENTIFY_REQUESTED,
	RUXC_GIP_IDENTIFIED,		/* power and LED not sent yet */
	RUXC_GIP_POWERED,		/* waiting for STATUS */
	RUXC_GIP_AUTHENTICATING,
	RUXC_GIP_AUTH_FAILED,
	RUXC_GIP_AUTHENTICATED,
	/*
	 * In use without a link key: a Mad Catz instrument, or a gamepad or
	 * headset whose authentication failed. Input, a gamepad's motors and
	 * Guide light, and a headset's speakers; nothing that needs a
	 * protected link.
	 */
	RUXC_GIP_KEYLESS,
};

enum ruxc_gip_serial {
	RUXC_GIP_SERIAL_WAIT,		/* until the link is encrypted */
	RUXC_GIP_SERIAL_ASKED,
	RUXC_GIP_SERIAL_KNOWN,
	RUXC_GIP_SERIAL_NONE,		/* the controller gives none */
};

/*
 * An accessory plugged into the controller (headset, Chatpad): it has its
 * own GIP client id behind the controller's radio link and shares the
 * controller's data sequence, as in xone. One the driver wants is powered on
 * once the controller is authenticated and its link protected.
 */
enum ruxc_gip_power {
	RUXC_GIP_UNWANTED,
	RUXC_GIP_WANTED,
	RUXC_GIP_ON,
};

struct ruxc_gip_accessory {
	bool announced;			/* until then only acknowledged */
	bool attached;			/* identified, the driver knows it */
	enum ruxc_gip_power power;
	bool chunk_since_announce;	/* identify transfer still moving */
	bool identify_sent;
	unsigned long t_identify;	/* jiffies, of the last request */
	struct ruxc_gip_id dev;
	struct ruxc_gip_rx rx;		/* memory from announce to identify */
};

struct ruxc_gip_client {
	struct ruxc_gip_link link;
	enum ruxc_gip_stage stage;
	u8 seq;				/* data sequence, never 0 */
	u8 auth_seq;			/* AUTH has its own (Windows) */
	u16 vendor, product, fw[4], hw[4];
	enum ruxc_gp_class class;	/* what it is used as */
	bool gamepad;			/* that is a gamepad */
	const struct ruxc_gip_driver *driver;	/* of that class, or NULL */
	void *driver_data;		/* of its input device, see there */
	struct ruxc_gp_features feat;
	struct ruxc_query query;	/* which controls it has */
	unsigned long t_announce;	/* jiffies */
	bool identify_sent;
	unsigned long t_identify;	/* jiffies, of the last request */

	bool chunk_since_announce;	/* identify transfer still moving */
	bool setup_pending;		/* POWER or LED send failed */
	int last_auth_seq;		/* -1: none yet */
	unsigned int auth_progress, auth_progress_seen;
	bool auth_progress_valid;
	u8 auth_attempts;
	bool auth_given_up;		/* stays set after a late success */
	bool auth_late;			/* the last exchange may still end well */
	unsigned long auth_moved;	/* jiffies, from POWERED on */

	bool protected;			/* the link is encrypted */
	enum ruxc_gip_serial serial;
	u8 serial_attempts;
	bool serial_keepalive;		/* one came since the request */
	bool serial_not_ready;		/* the controller said so */

	struct ruxc_auth auth;
	struct ruxc_gip_rx rx;
	struct ruxc_gip_tx tx;		/* chunked host AUTH message */
	u8 rx_buf[RUXC_GIP_CHUNK_BUF];

	unsigned int packets, bad_frames, chunk_errors, input_reports;
	unsigned int other_clients, send_failures, not_internal;
	unsigned int announces_ignored;	/* after the key install */
	unsigned int early_input;	/* input before authentication */

	/* Last: a stalled identify of the controller leaves them alone. */
	struct ruxc_gip_accessory accessories[RUXC_GIP_ACCESSORIES];
	/* The one in use: an accessory or the device itself. */
	struct ruxc_headset headset;
	bool headset_due;		/* call ruxc_gip_headset_step() */
};

void ruxc_gip_client_init(struct ruxc_gip_client *c,
			  const struct ruxc_gip_link *link);
void ruxc_gip_client_wipe(struct ruxc_gip_client *c);
void ruxc_gip_receive(struct ruxc_gip_client *c, const u8 *frame,
		      size_t len, bool protected);
void ruxc_gip_protected(struct ruxc_gip_client *c);
/* For the start() of a driver. */
int ruxc_gip_raw_request(struct ruxc_gip_client *a);
int ruxc_gip_start_security(struct ruxc_gip_client *a);
int ruxc_gip_skip_security(struct ruxc_gip_client *a);
int ruxc_gip_send_rumble(struct ruxc_gip_client *c,
			 const struct ruxc_gp_motors *motors);
int ruxc_gip_send_light(struct ruxc_gip_client *c,
			struct ruxc_gp_light light);
int ruxc_gip_power_off(struct ruxc_gip_client *c);
void ruxc_gip_accessories_allowed(struct ruxc_gip_client *c);
void ruxc_gip_accessories_stop(struct ruxc_gip_client *c);
u64 ruxc_gip_auth_step(struct ruxc_gip_client *c);
bool ruxc_gip_receiving(const struct ruxc_gip_client *c);
u64 ruxc_gip_chunk_step(struct ruxc_gip_client *c);
u64 ruxc_gip_headset_step(struct ruxc_gip_client *c, u64 now_ms);
void ruxc_gip_headset_want(struct ruxc_gip_client *c,
			   const struct ruxc_hs_want *want);
int ruxc_gip_samples(const u8 *payload, size_t len, const u8 **samples);
bool ruxc_gip_only_samples(const u8 *frame, size_t len, u8 id);

/* Its input counts and its devices exist. */
static inline bool ruxc_gip_connected(const struct ruxc_gip_client *c)
{
	return c->stage == RUXC_GIP_AUTHENTICATED ||
	       c->stage == RUXC_GIP_KEYLESS;
}

static inline bool ruxc_gip_authenticated(const struct ruxc_gip_client *c)
{
	return c->stage == RUXC_GIP_AUTHENTICATED;
}

/* It takes rumble and light: a gamepad that is used without a key does too. */
static inline bool ruxc_gip_drives(const struct ruxc_gip_client *c)
{
	return ruxc_gip_authenticated(c) ||
	       (c->stage == RUXC_GIP_KEYLESS && c->gamepad);
}

/*
 * Switching a controller off: when to send the power-off message, and when
 * to drop a controller that does not leave. Times in ms.
 */
#define RUXC_OFF_GRACE_MS	3000	/* to leave, from the request */
#define RUXC_OFF_RETRY_MS	100	/* after a send that failed */
#define RUXC_OFF_TRIES		3

enum ruxc_off_step {
	RUXC_OFF_SEND,
	RUXC_OFF_WAIT,
	RUXC_OFF_DROP,			/* too late, or could not be told */
};

struct ruxc_off_timer {
	u64 asked_ms, tried_ms;
	u8 tries;
	bool reached;			/* the receiver took the message */
};

void ruxc_off_init(struct ruxc_off_timer *t, u64 now_ms);
enum ruxc_off_step ruxc_off_poll(const struct ruxc_off_timer *t, u64 now_ms,
				 u64 *wait_ms);
void ruxc_off_sent(struct ruxc_off_timer *t, bool reached, u64 now_ms);

/* When the simulated controller leaves, once its input script was sent. */
enum ruxc_sim_leave {
	RUXC_SIM_LEAVE_AT_STOP,	/* at the next rumble stop */
	RUXC_SIM_LEAVE_RUNNING,	/* at the next rumble that runs a motor */
	RUXC_SIM_LEAVE_NEVER,
};

/* Which controller is simulated (test_pads). */
enum ruxc_sim_model {
	RUXC_SIM_SERIES_S,
	RUXC_SIM_ONE,
	RUXC_SIM_ELITE,
	RUXC_SIM_ELITE2_OLD,		/* Elite 2 with firmware 4 */
	RUXC_SIM_ELITE2_5,		/* with 5.7 */
	RUXC_SIM_ELITE2,		/* with 5.23: raw reports */
	RUXC_SIM_ADAPTIVE,
	RUXC_SIM_OWN_HEADSET,		/* no controller: paired itself */
	/*
	 * These get no rumble and so play no script: they send one report
	 * with held controls, sticks and wheels once asked what they have.
	 */
	RUXC_SIM_STICK,
	RUXC_SIM_WHEEL,
	RUXC_SIM_STRATOCASTER,
	RUXC_SIM_JAGUAR,
	RUXC_SIM_DRUMS,
};

/* What is plugged into it. */
enum ruxc_sim_plugged {
	RUXC_SIM_NOTHING,
	RUXC_SIM_HEADSET,
	RUXC_SIM_CHATPAD,
};

/*
 * Simulated controller for tests (KUnit and the test_gip parameter): the
 * client side of announce, identify, STATUS and auth2, written from the
 * same description. Never for real use.
 */
struct ruxc_gip_sim {
	void (*emit)(void *ctx, const u8 *gip, size_t len);
	void *ctx;
	enum ruxc_sim_model model;	/* a Series S unless set after init */
	enum ruxc_sim_plugged plugged;	/* nothing unless set after init */
	unsigned int plugged_asked;	/* identify requests to it */
	unsigned int plugged_starts;	/* times it was powered on */
	bool plugged_on;		/* since it was plugged in */
	struct ruxc_gip_tx plugged_tx;
	bool headset_slept;		/* told to, before its format */
	struct ruxc_hs_formats headset_formats;	/* agreed, or 0 */
	unsigned int headset_starts;	/* times it was powered on */
	struct ruxc_hs_volume headset_volume;	/* as it reports it */
	unsigned int headset_volumes;	/* volumes it was sent */
	bool headset_mute;		/* never reports its volume */
	bool raw_asked;			/* Elite 2: raw reports requested */
	u8 seq, auth_seq;
	struct ruxc_gip_tx tx;
	struct ruxc_gip_rx rx;
	u8 rx_buf[256];
	struct sha256_ctx transcript;
	struct ruxc_ecdh *ecdh;
	u8 pub[RUXC_AUTH_PUB_LEN];
	u8 random_host[RUXC_AUTH_RANDOM_LEN];
	u8 random_client[RUXC_AUTH_RANDOM_LEN];
	u8 master[RUXC_AUTH_MASTER_LEN];
	u8 key[RUXC_AUTH_KEY_LEN];
	bool done;			/* host sent "complete" */
	int error;			/* host Finished wrong, crypto error */
	unsigned int host_packets;
	struct ruxc_gp_motors rumble;	/* last levels heard */
	unsigned int rumbles;
	struct ruxc_gp_light light;	/* last one heard */
	unsigned int lights;
	unsigned int power_offs;
	unsigned int serial_asked;
	unsigned int described;		/* times it said what it has */
	bool deaf;			/* stays on when told to switch off */
	bool no_serial;			/* refuses to tell its number */
	bool off;			/* switched off when told to */
	bool script_sent;		/* input script after the first rumble */
	bool script_now;		/* sent during the last host frame */
	enum ruxc_sim_leave leave;
	bool leaving;			/* decided to leave (see leave) */
	bool left;			/* the transport reported it */
	u8 msg[RUXC_GIP_TX_MAX];
};

int ruxc_gip_sim_init(struct ruxc_gip_sim *sim,
		      void (*emit)(void *ctx, const u8 *gip, size_t len),
		      void *ctx, enum ruxc_sim_leave leave);
int ruxc_gip_sim_model(const char *list, int index,
		       enum ruxc_sim_plugged *plugged);
void ruxc_gip_sim_free(struct ruxc_gip_sim *sim);
void ruxc_gip_sim_start(struct ruxc_gip_sim *sim);
void ruxc_gip_sim_host(struct ruxc_gip_sim *sim, const u8 *frame,
		       size_t len);
void ruxc_gip_sim_traffic(struct ruxc_gip_sim *sim, int reports);
int ruxc_gip_sim_microphone(const struct ruxc_hs_formats *f, u8 id,
			    const u8 *frame, size_t len, u8 *out, size_t size);

#endif /* RUXC_GIP_H */
