/* SPDX-License-Identifier: MIT */
/*
 * zcl.h — the Zigbee Cluster Library as far as zigbeed needs it: data types,
 * the names of common clusters, attributes and commands, and what an
 * attribute means for a device's state.
 */
#ifndef ZCL_H
#define ZCL_H

#include <stdbool.h>
#include <stdint.h>

#include "json.h"

#define PROFILE_ZDO		0x0000
#define PROFILE_HA		0x0104

/* clusters */
#define CL_BASIC		0x0000
#define CL_POWER		0x0001
#define CL_IDENTIFY		0x0003
#define CL_GROUPS		0x0004
#define CL_SCENES		0x0005
#define CL_ONOFF		0x0006
#define CL_LEVEL		0x0008
#define CL_OTA			0x0019
#define CL_COLOR		0x0300
#define CL_ILLUMINANCE		0x0400
#define CL_TEMPERATURE		0x0402
#define CL_PRESSURE		0x0403
#define CL_HUMIDITY		0x0405
#define CL_OCCUPANCY		0x0406
#define CL_IAS_ZONE		0x0500
#define CL_METERING		0x0702
#define CL_ELECTRICAL		0x0b04

/* global commands */
#define ZCL_READ		0x00
#define ZCL_READ_RSP		0x01
#define ZCL_WRITE		0x02
#define ZCL_WRITE_RSP		0x04
#define ZCL_CONFIG_REPORT	0x06
#define ZCL_CONFIG_REPORT_RSP	0x07
#define ZCL_REPORT		0x0a
#define ZCL_DEFAULT_RSP		0x0b

/* frame control */
#define ZCL_SPECIFIC		0x01
#define ZCL_MANUF		0x04
#define ZCL_TO_CLIENT		0x08
#define ZCL_NO_DEFAULT_RSP	0x10

struct zcl_hdr {
	uint8_t fc;
	uint16_t manuf;
	uint8_t tsn, cmd;
	int len;		/* header length */
};

int zcl_parse(const uint8_t *p, int len, struct zcl_hdr *h);
int zcl_build_hdr(uint8_t *out, uint8_t fc, uint16_t manuf, uint8_t tsn, uint8_t cmd);

/* The size of a value of this type at p (len bytes left), or -1. */
int zcl_value_size(uint8_t type, const uint8_t *p, int len);
/* An analog type: reporting takes a reportable change for it. */
bool zcl_type_analog(uint8_t type);
/* The value as JSON (number, bool, string or hex). */
void zcl_value_json(struct jbuf *b, const char *key, uint8_t type, const uint8_t *p, int size);
/* Encodes a JSON value as type into out; returns its size or -1. */
int zcl_value_encode(uint8_t type, const struct jnode *v, uint8_t *out, int max);
/* A type by name ("uint8", "bool", ...) or number. */
int zcl_type_parse(const char *s);
const char *zcl_type_name(uint8_t type);

const char *zcl_cluster_name(uint16_t cluster);
const char *zcl_attr_name(uint16_t cluster, uint16_t attr);
/* A short description of a command for the traffic view ("On", "Report"). */
const char *zcl_cmd_name(uint16_t cluster, const struct zcl_hdr *h);
const char *zdo_name(uint16_t cluster);

/* What an attribute means for a device's state: writes "key": value into b
 * (on, level, color_temp, temperature, humidity, ...) and returns 1, or 0
 * when it means nothing there. */
int zcl_state(struct jbuf *b, uint16_t cluster, uint16_t attr, uint8_t type, const uint8_t *p, int size);

#endif
