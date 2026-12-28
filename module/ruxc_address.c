// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * Radio addresses chosen per receiver, as xone's override_mac.
 *
 * Some counterfeit receivers share one radio address, so two of them in
 * range disturb each other. The radio_address module parameter gives the
 * receiver on a USB port another one:
 *
 *   radio_address=3-1.2=62:45:bd:xx:xx:xx,1-4=62:45:bd:xx:xx:xx
 *
 * The address is set when the radio starts and lasts until the receiver is
 * released: nothing is written to its EFUSE. Addresses appear in no log
 * line; errors name the entry, not its address. Rules and messages follow
 * ruxone-us and ruxone (module/address.rs); see NOTICE.md. No USB access;
 * covered by ruxc_kunit.c.
 */
#include <linux/ctype.h>
#include <linux/errno.h>
#include <linux/hex.h>
#include <linux/string.h>

#include <crypto/sha2.h>

#include "ruxc_address.h"

#define WRONG_PREFIX \
	"radio_address: controllers only connect to addresses from 62:45:b0 to 62:45:bf"

/*
 * SHA-256 of the radio addresses known to be shared by counterfeit receivers
 * (xone's xone_counterfeit_macs). Hashed so that the source holds no literal
 * address; this hides nothing from a determined reader.
 */
static const u8 counterfeit[][SHA256_DIGEST_SIZE] = {
	{
		0x67, 0xe3, 0x26, 0x98, 0x68, 0xe1, 0x32, 0xb5,
		0xbf, 0x3d, 0x88, 0x42, 0x26, 0xd7, 0xc7, 0x0b,
		0x37, 0x37, 0x39, 0x9d, 0x64, 0x6f, 0x10, 0x79,
		0x45, 0xb9, 0x09, 0x85, 0x84, 0x31, 0xba, 0x78,
	},
};

static bool counterfeit_digest(const u8 *digest)
{
	int i;

	for (i = 0; i < ARRAY_SIZE(counterfeit); i++)
		if (!memcmp(digest, counterfeit[i], SHA256_DIGEST_SIZE))
			return true;
	return false;
}

/* Whether counterfeit receivers are known to share @addr. */
bool ruxc_address_counterfeit(const u8 *addr)
{
	u8 digest[SHA256_DIGEST_SIZE];

	sha256(addr, RUXC_ADDR_LEN, digest);
	return counterfeit_digest(digest);
}

/* A number as the kernel writes it: no sign, no leading zero. */
static const char *skip_number(const char *p, const char *end)
{
	const char *start = p;

	while (p < end && isdigit(*p))
		p++;
	if (p == start || p - start > 3 || *start == '0')
		return NULL;
	return p;
}

/* A USB device's name in sysfs: bus number, '-', port numbers with dots. */
static bool valid_port(const char *p, const char *end)
{
	char sep = '-';

	p = skip_number(p, end);
	while (p && p < end) {
		if (*p != sep)
			return false;
		sep = '.';
		p = skip_number(p + 1, end);
	}
	return p && sep == '.';
}

/* 62:45:bd:12:34:56, either case; returns what is wrong, or NULL. */
static const char *parse_address(const char *p, const char *end, u8 *addr)
{
	int i, hi, lo;

	if (end - p != 3 * RUXC_ADDR_LEN - 1)
		return "radio_address: not an address such as 62:45:bd:xx:xx:xx";
	for (i = 0; i < RUXC_ADDR_LEN; i++, p += 3) {
		hi = hex_to_bin(p[0]);
		lo = hex_to_bin(p[1]);
		if (hi < 0 || lo < 0 || (i < RUXC_ADDR_LEN - 1 && p[2] != ':'))
			return "radio_address: not an address such as 62:45:bd:xx:xx:xx";
		addr[i] = hi << 4 | lo;
	}
	if (addr[0] & 1)
		return "radio_address: a multicast or broadcast address";
	if (addr[0] != 0x62 || addr[1] != 0x45 || (addr[2] & 0xf0) != 0xb0)
		return WRONG_PREFIX;
	return NULL;
}

struct entry {
	const char *port;
	size_t port_len;
	u8 addr[RUXC_ADDR_LEN];
};

static const char *parse_entry(const char *p, const char *end, struct entry *e)
{
	const char *eq = memchr(p, '=', end - p);

	if (!eq)
		return "radio_address: an entry is not USB port=address";
	if (!valid_port(p, eq))
		return "radio_address: not a USB port such as 3-1.2";
	e->port = p;
	e->port_len = eq - p;
	return parse_address(eq + 1, end, e->addr);
}

/**
 * ruxc_address_for_port() - the address set for a receiver
 * @text: the radio_address parameter
 * @port: name of the receiver's USB device
 * @addr: its address, if one is set
 * @entry: number of the refused entry, from 1
 * @problem: what is wrong with it
 *
 * Every entry is checked, whichever port it names.
 *
 * Return: 1 if @text sets an address for @port, 0 if not, or -EINVAL.
 */
int ruxc_address_for_port(const char *text, const char *port, u8 *addr,
			  int *entry, const char **problem)
{
	const char *p, *q, *end;
	struct entry e, before;
	int found = 0;

	*problem = NULL;
	*entry = 1;
	if (!*text)
		return 0;
	for (p = text; ; p = end + 1, (*entry)++) {
		end = strchrnul(p, ',');
		*problem = parse_entry(p, end, &e);
		if (*problem)
			return -EINVAL;
		/* Earlier entries are well-formed. */
		for (q = text; q < p; q = strchrnul(q, ',') + 1) {
			parse_entry(q, strchrnul(q, ','), &before);
			if (before.port_len == e.port_len &&
			    !memcmp(before.port, e.port, e.port_len))
				*problem = "radio_address: the same USB port twice";
			else if (!memcmp(before.addr, e.addr, RUXC_ADDR_LEN))
				*problem = "radio_address: the same address twice";
			if (*problem)
				return -EINVAL;
		}
		if (strlen(port) == e.port_len &&
		    !memcmp(port, e.port, e.port_len)) {
			memcpy(addr, e.addr, RUXC_ADDR_LEN);
			found = 1;
		}
		if (!*end)
			return found;
	}
}
