/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The radio_address parameter and counterfeit addresses; ruxc_address.c. */
#ifndef RUXC_ADDRESS_H
#define RUXC_ADDRESS_H

#include <linux/types.h>

#include "ruxc_wlan.h"

bool ruxc_address_counterfeit(const u8 *addr);
int ruxc_address_for_port(const char *text, const char *port, u8 *addr,
			  int *entry, const char **problem);

#endif /* RUXC_ADDRESS_H */
