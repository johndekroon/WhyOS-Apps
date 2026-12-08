/* SPDX-License-Identifier: MIT */
/*
 * HCI packets decoded for BLEak's packet view: commands and events (with the
 * advertising reports and their AD fields), ACL, L2CAP, ATT, the LE signalling
 * channel and SMP, from the Core specification (5.4: Vol 4 Part E, Vol 3 Parts
 * A, F and H). What it does not know it shows as bytes.
 */
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "ble.h"
#include "dec.h"
#include "enocean.h"
#include "formats.h"

const char *(*dec_handle_name)(int conn, int handle);

static const uint8_t *P;	/* the packet */
static int N;
static struct dec *D;

/* a byte of the packet; 0 past its end */
static int B(int at)
{
	return at >= 0 && at < N ? P[at] : 0;
}

static uint16_t u16(int at)
{
	return at + 2 <= N ? (uint16_t)(P[at] | P[at + 1] << 8) : 0;
}

static struct dfield *field(int depth, int off, int len, const char *label, const char *fmt, ...)
	__attribute__((format(printf, 5, 6)));
static struct dfield *field(int depth, int off, int len, const char *label, const char *fmt, ...)
{
	struct dfield *f;
	va_list ap;

	if (D->n == DEC_FIELDS || off >= N)
		return 0;
	if (off + len > N)
		len = N - off;
	f = &D->f[D->n++];
	f->depth = (uint8_t)depth;
	f->off = (uint16_t)off;
	f->len = (uint16_t)(len > 0 ? len : 0);
	snprintf(f->label, sizeof(f->label), "%s", label);
	va_start(ap, fmt);
	vsnprintf(f->value, sizeof(f->value), fmt, ap);
	va_end(ap);
	return f;
}

static void say(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void say(const char *fmt, ...)
{
	va_list ap;

	va_start(ap, fmt);
	vsnprintf(D->summary, sizeof(D->summary), fmt, ap);
	va_end(ap);
}

/* bytes as hex, "…" past what fits */
static const char *hex(int at, int n, char *buf, int size)
{
	int k = 0;

	buf[0] = 0;
	for (int i = 0; i < n && at + i < N; i++) {
		if (k + 4 >= size) {
			snprintf(buf + k, (size_t)(size - k), "…");
			break;
		}
		k += snprintf(buf + k, (size_t)(size - k), i ? " %02X" : "%02X", B(at + i));
	}
	return buf;
}

/* a value: its text in quotes when it is all printable, else its bytes */
static const char *value(int at, int n, char *buf, int size)
{
	int text;

	if (n > N - at)
		n = N - at > 0 ? N - at : 0;
	text = n > 1;			/* one byte is a number more often than a letter */

	for (int i = 0; i < n && at + i < N; i++)
		if (B(at + i) < 0x20 || B(at + i) > 0x7E)
			text = 0;
	if (text) {
		snprintf(buf, (size_t)size, "\"%.*s\"", n < size - 3 ? n : size - 3, (const char *)P + at);
		return buf;
	}
	return n ? hex(at, n, buf, size) : "(empty)";
}

static const char *addr_at(int at, char *buf)
{
	return at + 6 <= N ? ble_addr_str(P + at, buf) : "?";
}

static void about(int at, int type)
{
	if (at + 6 > N)
		return;
	memcpy(D->addr, P + at, 6);
	D->has_addr = 1;
	D->addr_type = type;
}

/* connection intervals are in 1.25 ms: "7.50" without floating point */
static const char *ms125(int v, char *buf)
{
	sprintf(buf, "%d.%02d", v * 125 / 100, v * 125 % 100);
	return buf;
}

static const char *addr_type_name(int t)
{
	switch (t) {
	case 0: return "public";
	case 1: return "random";
	case 2: return "public identity";
	case 3: return "random identity";
	case 0xFF: return "anonymous";
	}
	return "?";
}

/* ---- names ---------------------------------------------------------------------------------- */

static const char *op_name(int op)
{
	static const struct { uint16_t op; const char *name; } ops[] = {
		{ 0x0406, "Disconnect" }, { 0x041D, "Read Remote Version Information" },
		{ 0x0C01, "Set Event Mask" }, { 0x0C03, "Reset" }, { 0x0C63, "Set Event Mask Page 2" },
		{ 0x1001, "Read Local Version Information" }, { 0x1002, "Read Local Supported Commands" },
		{ 0x1003, "Read Local Supported Features" }, { 0x1009, "Read BD_ADDR" }, { 0x1405, "Read RSSI" },
		{ 0x1408, "Read Encryption Key Size" },
		{ 0x2001, "LE Set Event Mask" }, { 0x2002, "LE Read Buffer Size" },
		{ 0x2003, "LE Read Local Supported Features" }, { 0x2005, "LE Set Random Address" },
		{ 0x2006, "LE Set Advertising Parameters" }, { 0x2007, "LE Read Advertising Channel TX Power" },
		{ 0x2008, "LE Set Advertising Data" }, { 0x2009, "LE Set Scan Response Data" },
		{ 0x200A, "LE Set Advertising Enable" }, { 0x200B, "LE Set Scan Parameters" },
		{ 0x200C, "LE Set Scan Enable" }, { 0x200D, "LE Create Connection" },
		{ 0x200E, "LE Create Connection Cancel" }, { 0x200F, "LE Read Filter Accept List Size" },
		{ 0x2013, "LE Connection Update" }, { 0x2016, "LE Read Remote Features" }, { 0x2017, "LE Encrypt" },
		{ 0x2018, "LE Rand" }, { 0x2019, "LE Enable Encryption" }, { 0x201A, "LE Long Term Key Request Reply" },
		{ 0x201B, "LE Long Term Key Request Negative Reply" }, { 0x201C, "LE Read Supported States" },
		{ 0x201E, "LE Transmitter Test" }, { 0x201F, "LE Test End" }, { 0x2022, "LE Set Data Length" },
		{ 0x2025, "LE Read Local P-256 Public Key" }, { 0x2026, "LE Generate DHKey" },
		{ 0x202D, "LE Set Address Resolution Enable" }, { 0x2030, "LE Read PHY" }, { 0x2032, "LE Set PHY" },
		{ 0x2034, "LE Transmitter Test v2" }, { 0x2035, "LE Set Advertising Set Random Address" },
		{ 0x2036, "LE Set Extended Advertising Parameters" }, { 0x2037, "LE Set Extended Advertising Data" },
		{ 0x2038, "LE Set Extended Scan Response Data" }, { 0x2039, "LE Set Extended Advertising Enable" },
		{ 0x203E, "LE Set Periodic Advertising Parameters" }, { 0x203F, "LE Set Periodic Advertising Data" },
		{ 0x2040, "LE Set Periodic Advertising Enable" }, { 0x2041, "LE Set Extended Scan Parameters" },
		{ 0x2042, "LE Set Extended Scan Enable" }, { 0x2043, "LE Extended Create Connection" },
		{ 0x2044, "LE Periodic Advertising Create Sync" }, { 0x2045, "LE Periodic Advertising Create Sync Cancel" },
		{ 0x2046, "LE Periodic Advertising Terminate Sync" },
		{ 0x2068, "LE Create BIG" }, { 0x206A, "LE Terminate BIG" }, { 0x206E, "LE Setup ISO Data Path" },
	};

	for (size_t i = 0; i < sizeof(ops) / sizeof(ops[0]); i++)
		if (ops[i].op == op)
			return ops[i].name;
	return 0;
}

static const char *op_text(int op, char *buf)
{
	const char *n = op_name(op);

	if (n)
		return n;
	sprintf(buf, "command 0x%04X", op);
	return buf;
}

static const char *event_name(int code)
{
	switch (code) {
	case 0x05: return "Disconnection Complete";
	case 0x08: return "Encryption Change";
	case 0x0C: return "Read Remote Version Information Complete";
	case 0x0E: return "Command Complete";
	case 0x0F: return "Command Status";
	case 0x10: return "Hardware Error";
	case 0x13: return "Number of Completed Packets";
	case 0x1A: return "Data Buffer Overflow";
	case 0x30: return "Encryption Key Refresh Complete";
	case 0x3E: return "LE Meta";
	case 0x59: return "Encryption Change v2";
	case 0xFF: return "Vendor";
	}
	return 0;
}

static const char *meta_name(int sub)
{
	switch (sub) {
	case 0x01: return "LE Connection Complete";
	case 0x02: return "LE Advertising Report";
	case 0x03: return "LE Connection Update Complete";
	case 0x04: return "LE Read Remote Features Complete";
	case 0x05: return "LE Long Term Key Request";
	case 0x06: return "LE Remote Connection Parameter Request";
	case 0x07: return "LE Data Length Change";
	case 0x08: return "LE Read Local P-256 Public Key Complete";
	case 0x09: return "LE Generate DHKey Complete";
	case 0x0A: return "LE Enhanced Connection Complete";
	case 0x0C: return "LE PHY Update Complete";
	case 0x0D: return "LE Extended Advertising Report";
	case 0x0E: return "LE Periodic Advertising Sync Established";
	case 0x0F: return "LE Periodic Advertising Report";
	case 0x10: return "LE Periodic Advertising Sync Lost";
	case 0x12: return "LE Advertising Set Terminated";
	case 0x13: return "LE Scan Request Received";
	case 0x14: return "LE Channel Selection Algorithm";
	case 0x22: return "LE BIGInfo Advertising Report";
	}
	return 0;
}

static const char *adv_type_name(int t)
{
	static const char *const n[] = { "ADV_IND", "ADV_DIRECT_IND", "ADV_SCAN_IND", "ADV_NONCONN_IND", "SCAN_RSP" };

	return t >= 0 && t <= 4 ? n[t] : "?";
}

static const char *att_name(int op)
{
	switch (op) {
	case 0x01: return "Error Response";
	case 0x02: return "Exchange MTU Request";
	case 0x03: return "Exchange MTU Response";
	case 0x04: return "Find Information Request";
	case 0x05: return "Find Information Response";
	case 0x06: return "Find By Type Value Request";
	case 0x07: return "Find By Type Value Response";
	case 0x08: return "Read By Type Request";
	case 0x09: return "Read By Type Response";
	case 0x0A: return "Read Request";
	case 0x0B: return "Read Response";
	case 0x0C: return "Read Blob Request";
	case 0x0D: return "Read Blob Response";
	case 0x0E: return "Read Multiple Request";
	case 0x0F: return "Read Multiple Response";
	case 0x10: return "Read By Group Type Request";
	case 0x11: return "Read By Group Type Response";
	case 0x12: return "Write Request";
	case 0x13: return "Write Response";
	case 0x16: return "Prepare Write Request";
	case 0x17: return "Prepare Write Response";
	case 0x18: return "Execute Write Request";
	case 0x19: return "Execute Write Response";
	case 0x1B: return "Handle Value Notification";
	case 0x1D: return "Handle Value Indication";
	case 0x1E: return "Handle Value Confirmation";
	case 0x52: return "Write Command";
	case 0xD2: return "Signed Write Command";
	}
	return 0;
}

static const char *smp_name(int code)
{
	static const char *const n[] = {
		0, "Pairing Request", "Pairing Response", "Pairing Confirm", "Pairing Random", "Pairing Failed",
		"Encryption Information", "Central Identification", "Identity Information",
		"Identity Address Information", "Signing Information", "Security Request", "Pairing Public Key",
		"Pairing DHKey Check", "Keypress Notification",
	};

	return code > 0 && code < (int)(sizeof(n) / sizeof(n[0])) ? n[code] : 0;
}

const char *dec_layer_name(int layer)
{
	static const char *const n[] = { "Adverts", "HCI commands", "HCI events", "ACL", "L2CAP signalling", "ATT",
					 "SMP" };

	return layer >= 0 && layer < DL_N ? n[layer] : "?";
}

/* ---- ATT ------------------------------------------------------------------------------------ */

static const char *handle_text(int h, char *buf, int size)
{
	const char *n = dec_handle_name && D->handle >= 0 ? dec_handle_name(D->handle, h) : 0;

	snprintf(buf, (size_t)size, n ? "0x%04X (%s)" : "0x%04X", h, n ? n : "");
	return buf;
}

/* the GATT declarations, which the Assigned Numbers list among the attribute types */
static const char *decl_name(const uint8_t *u, int n)
{
	int v = n == 2 ? u[0] | u[1] << 8 : -1;

	switch (v) {
	case 0x2800: return "Primary Service";
	case 0x2801: return "Secondary Service";
	case 0x2802: return "Include";
	case 0x2803: return "Characteristic";
	}
	return 0;
}

static const char *uuid_at(int at, int n, char *buf)
{
	const char *name;
	char u[40];

	if (n > N - at)
		n = N - at > 0 ? N - at : 0;
	if (n != 2 && n != 16) {
		snprintf(buf, 80, "?");
		return buf;
	}
	name = decl_name(P + at, n) ? decl_name(P + at, n) : ble_uuid_name(P + at, n);
	ble_uuid_str(P + at, n, u);
	if (name)
		snprintf(buf, 80, "%s (%s)", u, name);
	else
		snprintf(buf, 80, "%s", u);
	return buf;
}

static void att(int at, int n)
{
	int op = at < N ? B(at) : 0, e = at + n;
	const char *name = att_name(op);
	char b[96], c[96];

	D->layer = DL_ATT;
	D->tag = "ATT";
	field(1, at, n, "ATT", "%s", name ? name : "unknown opcode");
	field(2, at, 1, "Opcode", "0x%02X%s%s", op, name ? " " : "", name ? name : "");
	switch (op) {
	case 0x01: {
		int req = at + 1 < N ? B(at + 1) : 0, h = u16(at + 2), code = at + 4 < N ? B(at + 4) : 0;

		int range = req == 0x04 || req == 0x06 || req == 0x08 || req == 0x10;

		D->bad = code != 0x0A;	/* Attribute Not Found ends every discovery: no error */
		if (range)
			snprintf(b, sizeof(b), "0x%04X", h);
		else
			handle_text(h, b, sizeof(b));
		field(2, at + 1, 1, "Request", "0x%02X %s", req, att_name(req) ? att_name(req) : "");
		field(2, at + 2, 2, "Handle", "%s", b);
		field(2, at + 4, 1, "Error", "0x%02X %s", code, ble_att_error(code));
		say("ATT Error Response: %s %s · %s", att_name(req) ? att_name(req) : "?", b, ble_att_error(code));
		return;
	}
	case 0x02: case 0x03:
		field(2, at + 1, 2, op == 2 ? "Client MTU" : "Server MTU", "%d", u16(at + 1));
		say("ATT %s · MTU %d", name, u16(at + 1));
		return;
	case 0x04: case 0x08: case 0x10: case 0x06:
		field(2, at + 1, 2, "Starting handle", "0x%04X", u16(at + 1));
		field(2, at + 3, 2, "Ending handle", "0x%04X", u16(at + 3));
		if (op == 0x08 || op == 0x10)
			field(2, at + 5, e - at - 5, op == 0x10 ? "Group type" : "Type", "%s", uuid_at(at + 5, e - at - 5, c));
		if (op == 0x06) {
			field(2, at + 5, 2, "Type", "%s", uuid_at(at + 5, 2, c));
			field(2, at + 7, e - at - 7, "Value", "%s", value(at + 7, e - at - 7, b, sizeof(b)));
		}
		say("ATT %s 0x%04X–0x%04X%s%s", name, u16(at + 1), u16(at + 3), op == 0x08 || op == 0x10 ? " · " : "",
		    op == 0x08 || op == 0x10 ? uuid_at(at + 5, e - at - 5, c) : "");
		return;
	case 0x05: {
		int fmt = at + 1 < N ? B(at + 1) : 1, step = fmt == 2 ? 18 : 4, k = 0;

		field(2, at + 1, 1, "Format", "%s", fmt == 2 ? "128-bit UUIDs" : "16-bit UUIDs");
		for (int i = at + 2; i + step <= e; i += step, k++)
			field(2, i, step, "Handle", "0x%04X · %s", u16(i), uuid_at(i + 2, step - 2, c));
		say("ATT %s · %d handle%s", name, k, k == 1 ? "" : "s");
		return;
	}
	case 0x09: case 0x11: {
		int len = at + 1 < N ? B(at + 1) : 0, k = 0;

		field(2, at + 1, 1, "Length", "%d", len);
		for (int i = at + 2; len && i + len <= e; i += len, k++) {
			if (op == 0x11)
				field(2, i, len, "Service", "0x%04X–0x%04X · %s", u16(i), u16(i + 2),
				      uuid_at(i + 4, len - 4, c));
			else if (len == 7 || len == 21)		/* a characteristic declaration */
				field(2, i, len, "Characteristic", "0x%04X · %s · value 0x%04X · %s", u16(i),
				      ble_props_str(B(i + 2), b, sizeof(b)), u16(i + 3), uuid_at(i + 5, len - 5, c));
			else
				field(2, i, len, "Handle", "0x%04X · %s", u16(i), value(i + 2, len - 2, b, sizeof(b)));
		}
		say("ATT %s · %d %s", name, k, op == 0x11 ? (k == 1 ? "service" : "services") : (k == 1 ? "item" : "items"));
		return;
	}
	case 0x0A: case 0x0C:
		field(2, at + 1, 2, "Handle", "%s", handle_text(u16(at + 1), b, sizeof(b)));
		if (op == 0x0C)
			field(2, at + 3, 2, "Offset", "%d", u16(at + 3));
		say("ATT %s %s", name, handle_text(u16(at + 1), b, sizeof(b)));
		return;
	case 0x0B: case 0x0D:
		field(2, at + 1, e - at - 1, "Value", "%s", value(at + 1, e - at - 1, b, sizeof(b)));
		say("ATT %s · %s", name, value(at + 1, e - at - 1, b, sizeof(b)));
		return;
	case 0x12: case 0x52: case 0x1B: case 0x1D: case 0x16: case 0x17:
		field(2, at + 1, 2, "Handle", "%s", handle_text(u16(at + 1), c, sizeof(c)));
		if (op == 0x16 || op == 0x17) {
			field(2, at + 3, 2, "Offset", "%d", u16(at + 3));
			field(2, at + 5, e - at - 5, "Value", "%s", value(at + 5, e - at - 5, b, sizeof(b)));
		} else {
			field(2, at + 3, e - at - 3, "Value", "%s", value(at + 3, e - at - 3, b, sizeof(b)));
		}
		say("ATT %s %s · %s", name, handle_text(u16(at + 1), c, sizeof(c)),
		    value(op == 0x16 || op == 0x17 ? at + 5 : at + 3, op == 0x16 || op == 0x17 ? e - at - 5 : e - at - 3,
			  b, sizeof(b)));
		return;
	case 0x18:
		field(2, at + 1, 1, "Flags", "%s", at + 1 < N && B(at + 1) ? "write" : "cancel");
		break;
	}
	if (n > 1)
		field(2, at + 1, n - 1, "Parameters", "%s", hex(at + 1, n - 1, b, sizeof(b)));
	say("ATT %s", name ? name : "unknown opcode");
}

/* ---- SMP ------------------------------------------------------------------------------------ */

static const char *io_name(int io)
{
	static const char *const n[] = { "DisplayOnly", "DisplayYesNo", "KeyboardOnly", "NoInputNoOutput",
					 "KeyboardDisplay" };

	return io >= 0 && io <= 4 ? n[io] : "?";
}

static const char *auth_text(int a, char *buf)
{
	sprintf(buf, "0x%02X%s%s%s%s", a, a & 1 ? " bonding" : "", a & 4 ? " MITM" : "", a & 8 ? " SC" : "",
		a & 16 ? " keypress" : "");
	return buf;
}

static const char *keys_text(int k, char *buf)
{
	sprintf(buf, "0x%02X%s%s%s", k, k & 1 ? " EncKey" : "", k & 2 ? " IdKey" : "", k & 4 ? " SignKey" : "");
	return buf;
}

static void smp(int at, int n)
{
	int code = at < N ? B(at) : 0, e = at + n;
	const char *name = smp_name(code);
	char b[96];

	D->layer = DL_SMP;
	D->tag = "SMP";
	field(1, at, n, "SMP", "%s", name ? name : "unknown code");
	field(2, at, 1, "Code", "0x%02X%s%s", code, name ? " " : "", name ? name : "");
	switch (code) {
	case 0x01: case 0x02:
		field(2, at + 1, 1, "IO capability", "%s", io_name(B(at + 1)));
		field(2, at + 2, 1, "OOB data", "%s", at + 2 < N && B(at + 2) ? "present" : "none");
		field(2, at + 3, 1, "AuthReq", "%s", auth_text(at + 3 < N ? B(at + 3) : 0, b));
		field(2, at + 4, 1, "Max key size", "%d", at + 4 < N ? B(at + 4) : 0);
		field(2, at + 5, 1, "Initiator keys", "%s", keys_text(at + 5 < N ? B(at + 5) : 0, b));
		field(2, at + 6, 1, "Responder keys", "%s", keys_text(at + 6 < N ? B(at + 6) : 0, b));
		say("SMP %s · %s · %s", name, io_name(at + 1 < N ? B(at + 1) : 9), auth_text(at + 3 < N ? B(at + 3) : 0, b));
		return;
	case 0x05:
		D->bad = 1;
		field(2, at + 1, 1, "Reason", "0x%02X %s", at + 1 < N ? B(at + 1) : 0,
		      ble_pair_error(at + 1 < N ? B(at + 1) : 0));
		say("SMP Pairing Failed · %s", ble_pair_error(at + 1 < N ? B(at + 1) : 0));
		return;
	case 0x07:
		field(2, at + 1, 2, "EDIV", "0x%04X", u16(at + 1));
		field(2, at + 3, 8, "Rand", "%s", hex(at + 3, 8, b, sizeof(b)));
		break;
	case 0x09:
		field(2, at + 1, 1, "Address type", "%s", addr_type_name(at + 1 < N ? B(at + 1) : 9));
		field(2, at + 2, 6, "Identity address", "%s", addr_at(at + 2, b));
		say("SMP %s · %s", name, addr_at(at + 2, b));
		return;
	case 0x0B:
		field(2, at + 1, 1, "AuthReq", "%s", auth_text(at + 1 < N ? B(at + 1) : 0, b));
		say("SMP Security Request · %s", auth_text(at + 1 < N ? B(at + 1) : 0, b));
		return;
	case 0x0C:
		field(2, at + 1, 32, "Public key X", "%s", hex(at + 1, 32, b, sizeof(b)));
		field(2, at + 33, 32, "Public key Y", "%s", hex(at + 33, 32, b, sizeof(b)));
		break;
	case 0x03: case 0x04: case 0x06: case 0x08: case 0x0A: case 0x0D: {
		static const char *const what[] = { [3] = "Confirm value", [4] = "Random value", [6] = "LTK",
						     [8] = "IRK", [10] = "CSRK", [13] = "DHKey check" };

		field(2, at + 1, 16, what[code], "%s", hex(at + 1, 16, b, sizeof(b)));
		break;
	}
	default:
		if (n > 1)
			field(2, at + 1, e - at - 1, "Parameters", "%s", hex(at + 1, e - at - 1, b, sizeof(b)));
	}
	say("SMP %s", name ? name : "unknown code");
}

/* ---- L2CAP ---------------------------------------------------------------------------------- */

static void signalling(int at, int n)
{
	int code = at < N ? B(at) : 0;
	const char *name = code == 0x01 ? "Command Reject" : code == 0x06 ? "Disconnection Request" :
			   code == 0x12 ? "Connection Parameter Update Request" :
			   code == 0x13 ? "Connection Parameter Update Response" :
			   code == 0x14 ? "LE Credit Based Connection Request" :
			   code == 0x15 ? "LE Credit Based Connection Response" : "signalling";
	char b[96], m[16], m2[16];

	D->layer = DL_L2CAP;
	D->tag = "L2CAP";
	field(1, at, n, "LE signalling", "%s", name);
	field(2, at + 1, 1, "Identifier", "%d", at + 1 < N ? B(at + 1) : 0);
	if (code == 0x12) {
		field(2, at + 4, 2, "Interval min", "%d (%s ms)", u16(at + 4), ms125(u16(at + 4), m));
		field(2, at + 6, 2, "Interval max", "%d (%s ms)", u16(at + 6), ms125(u16(at + 6), m));
		field(2, at + 8, 2, "Latency", "%d", u16(at + 8));
		field(2, at + 10, 2, "Timeout", "%d ms", u16(at + 10) * 10);
		say("L2CAP %s · %s–%s ms", name, ms125(u16(at + 4), m), ms125(u16(at + 6), m2));
		return;
	}
	if (code == 0x13) {
		field(2, at + 4, 2, "Result", "%s", u16(at + 4) ? "rejected" : "accepted");
		D->bad = u16(at + 4) != 0;
	} else if (n > 4) {
		field(2, at + 4, n - 4, "Data", "%s", hex(at + 4, n - 4, b, sizeof(b)));
	}
	say("L2CAP %s", name);
}

static void acl(void)
{
	int h = u16(1), pb = h >> 12 & 3, len = u16(3), at = 5;
	char b[96];

	D->layer = DL_ACL;
	D->tag = "ACL";
	D->handle = h & 0x0FFF;
	field(0, 1, 2, "Handle", "0x%03X · %s", h & 0x0FFF, pb == 1 ? "continuing" : "first fragment");
	field(0, 3, 2, "Data length", "%d", len);
	if (pb == 1) {
		field(1, 5, N - 5, "Fragment", "%s", hex(5, N - 5, b, sizeof(b)));
		say("ACL continuing fragment · %d bytes", len);
		return;
	}
	{
		int l = u16(at), cid = u16(at + 2);

		field(1, at, 2, "L2CAP length", "%d", l);
		field(1, at + 2, 2, "Channel", "0x%04X%s", cid, cid == 4 ? " ATT" : cid == 5 ? " LE signalling" :
		      cid == 6 ? " SMP" : "");
		at += 4;
		if (l > N - at)
			l = N - at;
		if (cid == 4 && l > 0)
			att(at, l);
		else if (cid == 6 && l > 0)
			smp(at, l);
		else if (cid == 5 && l > 0)
			signalling(at, l);
		else
			say("ACL · channel 0x%04X · %d bytes", cid, l);
	}
}

/* ---- HCI ------------------------------------------------------------------------------------ */

static void command(void)
{
	int op = u16(1), plen = N > 3 ? B(3) : 0, at = 4;
	char b[96], c[40];

	D->layer = DL_CMD;
	D->tag = "CMD";
	field(0, 1, 2, "Opcode", "0x%04X %s (OGF 0x%02X, OCF 0x%03X)", op, op_text(op, c), op >> 10, op & 0x3FF);
	field(0, 3, 1, "Parameter length", "%d", plen);
	say("%s", op_text(op, c));
	switch (op) {
	case 0x0406:
		field(1, at, 2, "Handle", "0x%03X", u16(at) & 0x0FFF);
		field(1, at + 2, 1, "Reason", "0x%02X %s", B(at + 2), ble_hci_error(B(at + 2)));
		D->handle = u16(at) & 0x0FFF;
		say("Disconnect 0x%03X · %s", D->handle, ble_hci_error(at + 2 < N ? B(at + 2) : 0));
		return;
	case 0x200B: case 0x2041:
		field(1, at, plen, "Parameters", "%s", hex(at, plen, b, sizeof(b)));
		return;
	case 0x200C: case 0x2042:
		field(1, at, 1, "Enable", "%s", at < N && B(at) ? "on" : "off");
		field(1, at + 1, 1, "Filter duplicates", "%s", at + 1 < N && B(at + 1) ? "yes" : "no");
		say("%s · %s", op_text(op, c), at < N && B(at) ? "on" : "off");
		return;
	case 0x200D:
		field(1, at, 2, "Scan interval", "%d", u16(at));
		field(1, at + 2, 2, "Scan window", "%d", u16(at + 2));
		field(1, at + 5, 1, "Peer address type", "%s", addr_type_name(at + 5 < N ? B(at + 5) : 9));
		field(1, at + 6, 6, "Peer address", "%s", addr_at(at + 6, b));
		field(1, at + 13, 2, "Interval min", "%d", u16(at + 13));
		field(1, at + 15, 2, "Interval max", "%d", u16(at + 15));
		field(1, at + 19, 2, "Supervision timeout", "%d ms", u16(at + 19) * 10);
		about(at + 6, at + 5 < N ? B(at + 5) : 0);
		say("LE Create Connection to %s", addr_at(at + 6, b));
		return;
	case 0x2019:
		field(1, at, 2, "Handle", "0x%03X", u16(at) & 0x0FFF);
		field(1, at + 2, 8, "Rand", "%s", hex(at + 2, 8, b, sizeof(b)));
		field(1, at + 10, 2, "EDIV", "0x%04X", u16(at + 10));
		field(1, at + 12, 16, "LTK", "%s", hex(at + 12, 16, b, sizeof(b)));
		D->handle = u16(at) & 0x0FFF;
		return;
	case 0x2026:
		field(1, at, 32, "Remote key X", "%s", hex(at, 32, b, sizeof(b)));
		field(1, at + 32, 32, "Remote key Y", "%s", hex(at + 32, 32, b, sizeof(b)));
		return;
	}
	if (plen)
		field(1, at, plen, "Parameters", "%s", hex(at, plen, b, sizeof(b)));
}

/* an EnOcean telegram's parts, under its manufacturer data; its line in name when there is none */
static void enocean(const uint8_t *addr, const uint8_t *v, int n, char *name, int name_size)
{
	struct eno e;
	uint8_t plain[ENO_DATA];
	char b[64];
	int at = (int)(v - P), k, ok = 0, enc = 0, has = 0;

	if (eno_parse(addr, v, n, &e) <= ENO_OTHER)
		return;
	field(3, at + 2, 4, "Sequence counter", "%u", (unsigned)e.seq);
	if (e.kind == ENO_SWITCH_LEARN || e.kind == ENO_SENSOR_LEARN) {
		for (int i = 0, q = 0; i < 16; i++)
			q += snprintf(b + q, sizeof(b) - q, "%02X", e.key[i]);
		field(3, (int)(e.key - P), 16, "Security key", "%s", b);
		field(3, (int)(e.addr - P), 6, "Static address", "%s", ble_addr_str(e.addr, b));
	} else {
		if ((k = eno_key_of(addr)) >= 0) {
			has = 1;
			ok = eno_check(eno_keys[k].key, addr, &e, plain, &enc);
		}
		if (e.kind == ENO_SWITCH) {
			field(3, (int)(e.data - P), 1, "Switch status", "0x%02X %s%s", ok ? plain[0] : e.data[0],
			      eno_switch(ok ? plain[0] : e.data[0], b, sizeof(b)), enc ? " (encrypted)" : "");
			if (e.data_len > 1)
				field(3, (int)(e.data - P) + 1, e.data_len - 1, "Optional data", "%d bytes", e.data_len - 1);
		} else {
			for (int i = 0; i < e.n; i++) {
				const char *nm = eno_field_name(e.f[i].type);
				char l[28];

				if (nm)
					snprintf(l, sizeof(l), "%s", nm);
				else
					snprintf(l, sizeof(l), "Type 0x%02X", e.f[i].type);
				eno_field_value(e.f[i].type, e.data + e.f[i].off, e.f[i].len, b, sizeof(b));
				field(3, (int)(e.data - P) + e.f[i].off - 1, e.f[i].len + 1, l, "%s", b);
			}
		}
		field(3, (int)(e.sig - P), 4, "Signature", "%02X%02X%02X%02X · %s", e.sig[0], e.sig[1], e.sig[2], e.sig[3],
		      !has ? "no key to check it" : ok ? "valid" : "does not check out");
	}
	if (!name[0]) {
		eno_describe(&e, ok ? plain : 0, b, sizeof(b));
		snprintf(name, (size_t)name_size, "EnOcean %s", b);
	}
}

/* what formats.c reads in an AD structure, under it; its name when the packet has none */
static void formats(const uint8_t *addr, int type, const uint8_t *v, int n, char *name, int name_size)
{
	struct fm m;

	if (!fm_ad(addr, 0, type, v, n, &m) || !m.n)
		return;
	for (int i = 0; i < m.n; i++)
		field(3, (int)(v - P) - 2, n + 2, m.f[i].label, "%s", m.f[i].value);
	if (!name[0] && m.name[0])
		snprintf(name, (size_t)name_size, "%s", m.name);
}

static void adv_report(int at, int end)
{
	int num = at < N ? B(at) : 0;
	char b[96], a[18], name[40] = "";

	field(1, at, 1, "Reports", "%d", num);
	at++;
	for (int r = 0; r < num && at + 9 <= end; r++) {
		int t = B(at), len = B(at + 8), ad = at + 9, k = 0, type, vlen, shown = len > end - ad ? end - ad : len;
		int rssi = at + 9 + len < N ? (int8_t)B(at + 9 + len) : 0;
		const uint8_t *v;

		field(1, at, 1, "Event type", "%d %s", t, adv_type_name(t));
		field(1, at + 1, 1, "Address type", "%s", addr_type_name(B(at + 1)));
		field(1, at + 2, 6, "Address", "%s", addr_at(at + 2, a));
		field(1, at + 8, 1, "Data length", "%d", len);
		about(at + 2, B(at + 1));
		while (shown > 0 && ble_ad_next(P + ad, shown, &k, &type, &v, &vlen)) {
			int off = (int)(v - P) - 2;

			ble_ad_addr = P + at + 2;
			ble_ad_decode(type, v, vlen, b, sizeof(b));
			ble_ad_addr = 0;
			field(2, off, vlen + 2, ble_ad_name(type), "%s", b);
			if ((type == 0x09 || type == 0x08) && !name[0])
				snprintf(name, sizeof(name), "%.*s", vlen < 38 ? vlen : 38, (const char *)v);
			if (type == 0xFF && vlen >= 2 && (v[0] | v[1] << 8) == 0x03DA)
				enocean(P + at + 2, v, vlen, name, sizeof(name));
			else
				formats(P + at + 2, type, v, vlen, name, sizeof(name));
		}
		field(1, at + 9 + len, 1, "RSSI", "%d dBm", rssi);
		if (!r)
			say("%s %s · %d dBm%s%s", adv_type_name(t), ble_addr_str(P + at + 2, a), rssi, name[0] ? " · " : "",
			    name);
		at += 10 + len;
	}
}

static void ext_adv_report(int at, int end)
{
	int num = at < N ? B(at) : 0;
	char b[96], a[18], m[16], name[40] = "";

	field(1, at, 1, "Reports", "%d", num);
	at++;
	for (int r = 0; r < num && at + 24 <= end; r++) {
		int t = u16(at), len = B(at + 23), ad = at + 24, k = 0, type, vlen, rssi = (int8_t)B(at + 13);
		int shown = len > end - ad ? end - ad : len;
		const uint8_t *v;

		field(1, at, 2, "Event type", "0x%04X%s%s%s%s%s", t, t & 1 ? " connectable" : "", t & 2 ? " scannable" : "",
		      t & 4 ? " directed" : "", t & 8 ? " scan response" : "", t & 16 ? " legacy" : "");
		field(1, at + 2, 1, "Address type", "%s", addr_type_name(B(at + 2)));
		field(1, at + 3, 6, "Address", "%s", addr_at(at + 3, a));
		field(1, at + 9, 1, "Primary PHY", "%s", B(at + 9) == 3 ? "Coded" : "1M");
		field(1, at + 10, 1, "Secondary PHY", "%d", B(at + 10));
		field(1, at + 11, 1, "Advertising SID", "%d", B(at + 11));
		field(1, at + 12, 1, "TX power", "%d", (int8_t)B(at + 12));
		field(1, at + 13, 1, "RSSI", "%d dBm", rssi);
		if (u16(at + 14))
			field(1, at + 14, 2, "Periodic interval", "%d (%s ms)", u16(at + 14), ms125(u16(at + 14), m));
		field(1, at + 23, 1, "Data length", "%d", len);
		about(at + 3, B(at + 2));
		while (shown > 0 && ble_ad_next(P + ad, shown, &k, &type, &v, &vlen)) {
			int off = (int)(v - P) - 2;

			ble_ad_addr = P + at + 3;
			ble_ad_decode(type, v, vlen, b, sizeof(b));
			ble_ad_addr = 0;
			field(2, off, vlen + 2, ble_ad_name(type), "%s", b);
			if ((type == 0x09 || type == 0x08) && !name[0])
				snprintf(name, sizeof(name), "%.*s", vlen < 38 ? vlen : 38, (const char *)v);
			if (type == 0xFF && vlen >= 2 && (v[0] | v[1] << 8) == 0x03DA)
				enocean(P + at + 3, v, vlen, name, sizeof(name));
			else
				formats(P + at + 3, type, v, vlen, name, sizeof(name));
		}
		if (!r)
			say("%s %s · %d dBm%s%s", t & 16 ? "ADV (legacy)" : "ADV_EXT", ble_addr_str(P + at + 3, a), rssi,
			    name[0] ? " · " : "", name);
		at += 24 + len;
	}
}

/* a periodic advertising report: the train's data, AD structures like an advert's */
static void pa_report(int at, int end)
{
	static const char *const st[] = { "complete", "more to come", "incomplete, cut off" };
	int len = B(at + 6), ad = at + 7, k = 0, type, vlen, shown = len > end - ad ? end - ad : len;
	char b[96], name[40] = "";
	const uint8_t *v;

	field(1, at, 2, "Sync handle", "0x%04X", u16(at));
	field(1, at + 2, 1, "TX power", "%d", (int8_t)B(at + 2));
	field(1, at + 3, 1, "RSSI", "%d dBm", (int8_t)B(at + 3));
	field(1, at + 5, 1, "Data status", "%s", B(at + 5) < 3 ? st[B(at + 5)] : "?");
	field(1, at + 6, 1, "Data length", "%d", len);
	while (shown > 0 && ble_ad_next(P + ad, shown, &k, &type, &v, &vlen)) {
		ble_ad_decode(type, v, vlen, b, sizeof(b));
		field(2, (int)(v - P) - 2, vlen + 2, ble_ad_name(type), "%s", b);
		formats(0, type, v, vlen, name, sizeof(name));
	}
	say("PA sync 0x%04X · %d dBm · %d bytes%s", u16(at), (int8_t)B(at + 3), len, B(at + 5) == 1 ? ", more to come" :
	    B(at + 5) == 2 ? ", cut off" : "");
}

static void meta(int at, int end)
{
	int sub = at < N ? B(at) : 0;
	const char *name = meta_name(sub);
	char b[96], a[18], m[16];

	field(1, at, 1, "Subevent", "0x%02X %s", sub, name ? name : "");
	at++;
	switch (sub) {
	case 0x02:
		D->layer = DL_ADV;
		D->tag = "ADV";
		adv_report(at, end);
		return;
	case 0x0D:
		D->layer = DL_ADV;
		D->tag = "ADV";
		ext_adv_report(at, end);
		return;
	case 0x01: case 0x0A:
		field(1, at, 1, "Status", "0x%02X %s", B(at), B(at) ? ble_hci_error(B(at)) : "success");
		field(1, at + 1, 2, "Handle", "0x%03X", u16(at + 1) & 0x0FFF);
		field(1, at + 3, 1, "Role", "%s", at + 3 < N && B(at + 3) ? "peripheral" : "central");
		field(1, at + 4, 1, "Peer address type", "%s", addr_type_name(at + 4 < N ? B(at + 4) : 9));
		field(1, at + 5, 6, "Peer address", "%s", addr_at(at + 5, a));
		{
			int k = sub == 0x0A ? at + 23 : at + 11;

			field(1, k, 2, "Interval", "%d (%s ms)", u16(k), ms125(u16(k), m));
			field(1, k + 2, 2, "Latency", "%d", u16(k + 2));
			field(1, k + 4, 2, "Supervision timeout", "%d ms", u16(k + 4) * 10);
		}
		D->bad = B(at) != 0;
		if (!B(at)) {
			D->handle = u16(at + 1) & 0x0FFF;
			D->conn_done = 1;
		}
		about(at + 5, at + 4 < N ? B(at + 4) : 0);
		say("%s · %s · %s", name, addr_at(at + 5, a), B(at) ? ble_hci_error(B(at)) : "connected");
		return;
	case 0x03:
		field(1, at, 1, "Status", "0x%02X", B(at));
		field(1, at + 1, 2, "Handle", "0x%03X", u16(at + 1) & 0x0FFF);
		field(1, at + 3, 2, "Interval", "%d (%s ms)", u16(at + 3), ms125(u16(at + 3), m));
		field(1, at + 5, 2, "Latency", "%d", u16(at + 5));
		field(1, at + 7, 2, "Supervision timeout", "%d ms", u16(at + 7) * 10);
		D->handle = u16(at + 1) & 0x0FFF;
		say("%s · %s ms", name, ms125(u16(at + 3), m));
		return;
	case 0x07:
		field(1, at, 2, "Handle", "0x%03X", u16(at) & 0x0FFF);
		field(1, at + 2, 2, "Max TX octets", "%d", u16(at + 2));
		field(1, at + 6, 2, "Max RX octets", "%d", u16(at + 6));
		D->handle = u16(at) & 0x0FFF;
		return;
	case 0x08:
		field(1, at, 1, "Status", "0x%02X", B(at));
		field(1, at + 1, 32, "Key X", "%s", hex(at + 1, 32, b, sizeof(b)));
		field(1, at + 33, 32, "Key Y", "%s", hex(at + 33, 32, b, sizeof(b)));
		D->bad = B(at) != 0;
		return;
	case 0x09:
		field(1, at, 1, "Status", "0x%02X", B(at));
		field(1, at + 1, 32, "DHKey", "%s", hex(at + 1, 32, b, sizeof(b)));
		D->bad = B(at) != 0;
		return;
	case 0x0E:
		field(1, at, 1, "Status", "0x%02X %s", B(at), B(at) ? ble_hci_error(B(at)) : "success");
		field(1, at + 1, 2, "Sync handle", "0x%04X", u16(at + 1));
		field(1, at + 3, 1, "Advertising SID", "%d", B(at + 3));
		field(1, at + 4, 1, "Address type", "%s", addr_type_name(at + 4 < N ? B(at + 4) : 9));
		field(1, at + 5, 6, "Address", "%s", addr_at(at + 5, a));
		field(1, at + 11, 1, "PHY", "%d", at + 11 < N ? B(at + 11) : 0);
		field(1, at + 12, 2, "Periodic interval", "%d (%s ms)", u16(at + 12), ms125(u16(at + 12), m));
		D->bad = B(at) != 0;
		about(at + 5, at + 4 < N ? B(at + 4) : 0);
		say("PA sync · %s · %s", addr_at(at + 5, a), B(at) ? ble_hci_error(B(at)) : "established");
		return;
	case 0x0F:
		D->layer = DL_ADV;
		D->tag = "PA";
		pa_report(at, end);
		return;
	case 0x10:
		field(1, at, 2, "Sync handle", "0x%04X", u16(at));
		D->bad = 1;
		say("PA sync 0x%04X lost", u16(at));
		return;
	case 0x22:
		field(1, at, 2, "Sync handle", "0x%04X", u16(at));
		field(1, at + 2, 1, "BISes", "%d", at + 2 < N ? B(at + 2) : 0);
		field(1, at + 3, 1, "Subevents (NSE)", "%d", at + 3 < N ? B(at + 3) : 0);
		field(1, at + 4, 2, "ISO interval", "%d (%s ms)", u16(at + 4), ms125(u16(at + 4), m));
		field(1, at + 6, 1, "Burst number (BN)", "%d", at + 6 < N ? B(at + 6) : 0);
		field(1, at + 7, 1, "Pre-transmission offset", "%d", at + 7 < N ? B(at + 7) : 0);
		field(1, at + 8, 1, "Repetitions (IRC)", "%d", at + 8 < N ? B(at + 8) : 0);
		field(1, at + 9, 2, "Max PDU", "%d", u16(at + 9));
		field(1, at + 11, 3, "SDU interval", "%d µs", u16(at + 11) | (at + 13 < N ? B(at + 13) : 0) << 16);
		field(1, at + 14, 2, "Max SDU", "%d", u16(at + 14));
		field(1, at + 16, 1, "PHY", "%d", at + 16 < N ? B(at + 16) : 0);
		field(1, at + 17, 1, "Framing", "%s", at + 17 < N && B(at + 17) ? "framed" : "unframed");
		field(1, at + 18, 1, "Broadcast encryption", "%s", at + 18 < N && B(at + 18) ? "encrypted" : "open");
		D->tag = "PA";
		say("BIGInfo · %d BIS · %s ms · %s", at + 2 < N ? B(at + 2) : 0, ms125(u16(at + 4), m),
		    at + 18 < N && B(at + 18) ? "encrypted" : "open");
		return;
	case 0x0C:
		field(1, at, 1, "Status", "0x%02X", B(at));
		field(1, at + 1, 2, "Handle", "0x%03X", u16(at + 1) & 0x0FFF);
		field(1, at + 3, 1, "TX PHY", "%d", at + 3 < N ? B(at + 3) : 0);
		field(1, at + 4, 1, "RX PHY", "%d", at + 4 < N ? B(at + 4) : 0);
		D->handle = u16(at + 1) & 0x0FFF;
		return;
	}
	if (end > at)
		field(1, at, end - at, "Parameters", "%s", hex(at, end - at, b, sizeof(b)));
}

static void event(void)
{
	int code = N > 1 ? B(1) : 0, plen = N > 2 ? B(2) : 0, at = 3, end = 3 + plen;
	const char *name = event_name(code);
	char b[96], c[40];

	D->layer = DL_EVT;
	D->tag = "EVT";
	if (end > N)
		end = N;
	field(0, 1, 1, "Event", "0x%02X %s", code, name ? name : "");
	field(0, 2, 1, "Parameter length", "%d", plen);
	say("%s", name ? name : "event");
	switch (code) {
	case 0x0E: {
		int op = u16(at + 1), st = at + 3 < end ? B(at + 3) : 0;

		field(1, at, 1, "Command packets", "%d", B(at));
		field(1, at + 1, 2, "Opcode", "0x%04X %s", op, op_text(op, c));
		if (at + 3 < end)
			field(1, at + 3, 1, "Status", "0x%02X %s", st, st ? ble_hci_error(st) : "success");
		if (op == 0x1009 && st == 0 && at + 10 <= end)
			field(1, at + 4, 6, "BD_ADDR", "%s", addr_at(at + 4, b));
		else if (end > at + 4)
			field(1, at + 4, end - at - 4, "Return parameters", "%s", hex(at + 4, end - at - 4, b, sizeof(b)));
		D->bad = st != 0;
		say("Command Complete · %s%s%s", op_text(op, c), st ? " · " : "", st ? ble_hci_error(st) : "");
		return;
	}
	case 0x0F: {
		int st = B(at), op = u16(at + 2);

		field(1, at, 1, "Status", "0x%02X %s", st, st ? ble_hci_error(st) : "pending");
		field(1, at + 1, 1, "Command packets", "%d", at + 1 < N ? B(at + 1) : 0);
		field(1, at + 2, 2, "Opcode", "0x%04X %s", op, op_text(op, c));
		D->bad = st != 0;
		say("Command Status · %s%s%s", op_text(op, c), st ? " · " : "", st ? ble_hci_error(st) : "");
		return;
	}
	case 0x05:
		field(1, at, 1, "Status", "0x%02X", B(at));
		field(1, at + 1, 2, "Handle", "0x%03X", u16(at + 1) & 0x0FFF);
		field(1, at + 3, 1, "Reason", "0x%02X %s", at + 3 < N ? B(at + 3) : 0, ble_hci_error(at + 3 < N ? B(at + 3) : 0));
		D->handle = u16(at + 1) & 0x0FFF;
		say("Disconnection Complete 0x%03X · %s", D->handle, ble_hci_error(at + 3 < N ? B(at + 3) : 0));
		return;
	case 0x08: case 0x59:
		field(1, at, 1, "Status", "0x%02X %s", B(at), B(at) ? ble_hci_error(B(at)) : "success");
		field(1, at + 1, 2, "Handle", "0x%03X", u16(at + 1) & 0x0FFF);
		field(1, at + 3, 1, "Encryption", "%s", at + 3 < N && B(at + 3) ? "on" : "off");
		D->handle = u16(at + 1) & 0x0FFF;
		D->bad = B(at) != 0;
		say("Encryption Change · %s", B(at) ? ble_hci_error(B(at)) : at + 3 < N && B(at + 3) ? "on" : "off");
		return;
	case 0x30:
		field(1, at, 1, "Status", "0x%02X", B(at));
		field(1, at + 1, 2, "Handle", "0x%03X", u16(at + 1) & 0x0FFF);
		D->handle = u16(at + 1) & 0x0FFF;
		return;
	case 0x13: {
		int n = at < N ? B(at) : 0;

		field(1, at, 1, "Handles", "%d", n);
		for (int i = 0; i < n && at + 1 + 4 * i + 4 <= end; i++)
			field(1, at + 1 + 4 * i, 4, "Completed", "0x%03X · %d", u16(at + 1 + 4 * i) & 0x0FFF,
			      u16(at + 3 + 4 * i));
		if (n)
			D->handle = u16(at + 1) & 0x0FFF;
		return;
	}
	case 0x3E:
		meta(at, end);
		return;
	case 0x10:
		D->bad = 1;
		break;
	}
	if (end > at)
		field(1, at, end - at, "Parameters", "%s", hex(at, end - at, b, sizeof(b)));
}

void dec_packet(const uint8_t *h4, int len, struct dec *d)
{
	P = h4;
	N = len;
	D = d;
	d->n = 0;
	d->bad = 0;
	d->has_addr = 0;
	d->handle = -1;
	d->conn_done = 0;
	d->summary[0] = 0;
	d->layer = DL_EVT;
	d->tag = "?";
	if (len < 1)
		return;
	field(0, 0, 1, "Packet type", "%d %s", h4[0], h4[0] == 1 ? "command" : h4[0] == 2 ? "ACL data" :
	      h4[0] == 4 ? "event" : h4[0] == 5 ? "ISO data" : "?");
	switch (h4[0]) {
	case 1:
		command();
		break;
	case 2:
		acl();
		break;
	case 4:
		event();
		break;
	default:
		d->layer = DL_ACL;
		d->tag = "ISO";
		say("packet type %d · %d bytes", h4[0], len);
	}
}
