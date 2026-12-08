/* SPDX-License-Identifier: MIT */
/*
 * What a packet and its fields mean, in a few sentences each, for the help
 * on BLEak's packet screen (explain.c): what the packet is, what it does,
 * and what a field is for and what its value says, from the Core
 * specification (5.4) and the Assigned Numbers.
 */
#pragma once

#include <stdint.h>

#include "dec.h"

/* The packet (d decoded from it); in: from the controller. 1 when it knows its kind, 0 a general text */
int ex_packet(const uint8_t *h4, int len, int in, const struct dec *d, char *buf, int size);
/* Field i of d. 1 when it knows the field, 0 a general text */
int ex_field(const uint8_t *h4, int len, const struct dec *d, int i, char *buf, int size);
