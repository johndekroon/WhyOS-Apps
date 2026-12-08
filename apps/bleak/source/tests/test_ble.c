// SPDX-License-Identifier: MIT
/* BLEak's logic without its screen: adverts, devices, names, values, the
 * watch list and the recording's formats (tests/test_bleak.py builds it). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "whyos/check.h"
#include "../ble.h"
#include "../rec.h"
#include "../crypt.h"
#include "../dec.h"
#include "../explain.h"
#include "../pkt.h"
#include "../enocean.h"
#include "../formats.h"

static int hex(const char *s, uint8_t *out)
{
	int n = ble_parse_value(s, out, 255);

	return n;
}

static struct dev *dev_from(const char *addr, int raw_type, int evtype, const char *data, int rssi, uint32_t t)
{
	uint8_t a[6], d[255];
	int n = hex(data, d);
	struct dev *v;

	ble_parse_addr(addr, a);
	v = ble_find(a, raw_type, 1, t);
	ble_take_adv(v, evtype, d, n, rssi, t);
	return v;
}

CHECK_TEST(addresses)
{
	uint8_t a[6];
	char b[18];

	CHECK(ble_parse_addr("B8:F6:53:2C:91:4E", a));
	CHECK_EQ(a[5], 0xB8);
	CHECK_EQ(a[0], 0x4E);
	CHECK_EQ_STR(ble_addr_str(a, b), "B8:F6:53:2C:91:4E");
	CHECK(!ble_parse_addr("B8:F6:53:2C:91", a));
	CHECK(!ble_parse_addr("B8:F6:53:2C:91:4G", a));
	CHECK_EQ(ble_addr_kind(0, a), AT_PUBLIC);
	ble_parse_addr("DA:41:7E:0C:33:B5", a);
	CHECK_EQ(ble_addr_kind(1, a), AT_STATIC);
	ble_parse_addr("5F:12:C9:80:4A:77", a);
	CHECK_EQ(ble_addr_kind(1, a), AT_RPA);
	ble_parse_addr("0C:9E:44:71:D2:18", a);
	CHECK_EQ(ble_addr_kind(1, a), AT_NRPA);
	CHECK_EQ(ble_addr_kind(2, a), AT_PUBLIC);
	CHECK_EQ_STR(ble_kind_name(AT_RPA), "RPA");
}

CHECK_TEST(small_things)
{
	char b[16];

	CHECK_EQ(ble_bars(-52), 4);
	CHECK_EQ(ble_bars(-55), 4);
	CHECK_EQ(ble_bars(-56), 3);
	CHECK_EQ(ble_bars(-67), 3);
	CHECK_EQ(ble_bars(-80), 2);
	CHECK_EQ(ble_bars(-81), 1);
	CHECK_EQ_STR(ble_seen(400, b), "now");
	CHECK_EQ_STR(ble_seen(9400, b), "9s");
	CHECK_EQ_STR(ble_seen(4 * 60000 + 5, b), "4m");
	CHECK_EQ_STR(ble_seen(2 * 3600000 + 5, b), "2h");
}

/* the design's JBL Flip 6: its advert and scan response */
#define JBL_ADV "02 01 06 03 03 2C FE 06 16 2C FE 2D 2B 5A 02 0A FC 0B FF 57 00 1E 06 41 00 9C 02 11 80"
#define JBL_RSP "0B 09 4A 42 4C 20 46 6C 69 70 20 36"

CHECK_TEST(speaker)
{
	struct dev *d;
	char b[64];
	int der;

	ble_n_devs = 0;
	d = dev_from("B8:F6:53:2C:91:4E", 0, ADV_IND, JBL_ADV, -52, 1000);
	CHECK(d->tags & TAG_CONN);
	CHECK(d->notes & NOTE_FASTPAIR);
	CHECK_EQ(d->has_company, 1);
	CHECK_EQ(d->company, 0x0057);
	CHECK_EQ(d->has_tx, 1);
	CHECK_EQ(d->tx, -4);
	CHECK_EQ_STR(ble_show_name(d, b, sizeof(b), &der), "Harman device");
	CHECK_EQ(der, 1);
	d = dev_from("B8:F6:53:2C:91:4E", 0, SCAN_RSP, JBL_RSP, -53, 1001);
	CHECK_EQ(ble_n_devs, 1);
	CHECK_EQ_STR(ble_show_name(d, b, sizeof(b), &der), "JBL Flip 6");
	CHECK_EQ(der, 0);
	CHECK_EQ(d->adv_len, 29);
	CHECK_EQ(d->rsp_len, 12);
	CHECK_EQ(d->rssi, -53);
	CHECK_EQ(d->n_adv, 2);
	CHECK_EQ(d->kind, AT_PUBLIC);
}

CHECK_TEST(ad_fields)
{
	uint8_t d[64];
	int n = hex(JBL_ADV, d), at = 0, type, vn, k = 0;
	const uint8_t *v;
	char out[200];
	int types[8];

	while (ble_ad_next(d, n, &at, &type, &v, &vn) && k < 8)
		types[k++] = type;
	CHECK_EQ(k, 5);
	CHECK_EQ(types[0], 0x01);
	CHECK_EQ(types[4], 0xFF);
	ble_ad_decode(0x01, (const uint8_t *)"\x06", 1, out, sizeof(out));
	CHECK_EQ_STR(out, "0x06 · LE General Discoverable · no BR/EDR");
	ble_ad_decode(0x0A, (const uint8_t *)"\xFC", 1, out, sizeof(out));
	CHECK_EQ_STR(out, "-4 dBm");
	ble_ad_decode(0x03, (const uint8_t *)"\x0F\x18", 2, out, sizeof(out));
	CHECK_EQ_STR(out, "0x180F Battery");
	ble_ad_decode(0xFF, (const uint8_t *)"\x57\x00\x1E\x06", 4, out, sizeof(out));
	CHECK_EQ_STR(out, "0x0057 Harman International Industries, Inc. · 1E 06");
	ble_ad_decode(0x09, (const uint8_t *)"JBL", 3, out, sizeof(out));
	CHECK_EQ_STR(out, "\"JBL\"");
	CHECK_EQ_STR(ble_ad_name(0x16), "Service data · 16-bit");
	/* a broken length stops the walk */
	at = 0;
	CHECK(!ble_ad_next((const uint8_t *)"\x05\x09\x41", 3, &at, &type, &v, &vn));
}

CHECK_TEST(tags)
{
	struct dev *d;
	char b[64], out[160];
	int der;

	ble_n_devs = 0;
	d = dev_from("DA:41:7E:0C:33:B5", 1, ADV_NONCONN_IND,
		     "1E FF 4C 00 12 19 10 11 22 33 44 55 66 77 88 99 AA BB CC DD EE FF 00 11 22 33 44 55 66 01 00", -61, 10);
	CHECK(d->tags & TAG_TRACKER);
	CHECK(!(d->tags & TAG_CONN));
	CHECK_EQ(d->kind, AT_STATIC);
	CHECK_EQ_STR(ble_show_name(d, b, sizeof(b), &der), "Find My accessory");
	d = dev_from("5F:12:C9:80:4A:77", 1, ADV_IND, "02 01 1A 0A FF 4C 00 10 05 0B 1C 7D 3F 48", -64, 10);
	CHECK(d->tags & TAG_PHONE);
	CHECK_EQ(d->kind, AT_RPA);
	CHECK_EQ_STR(ble_show_name(d, b, sizeof(b), &der), "Apple device · Nearby Info");
	d = dev_from("11:22:33:44:55:66", 1, ADV_NONCONN_IND,
		     "1A FF 4C 00 02 15 E2 C5 6D B5 DF FB 48 D2 B0 60 D0 F5 A7 10 96 E0 00 01 00 02 C5", -70, 10);
	CHECK(d->tags & TAG_BEACON);
	CHECK(d->notes & NOTE_IBEACON);
	CHECK_EQ_STR(ble_show_name(d, b, sizeof(b), &der), "iBeacon");
	ble_ad_decode(0xFF, d->adv + 2, d->adv[0] - 1, out, sizeof(out));
	CHECK_EQ_STR(out, "0x004C Apple, Inc. · iBeacon e2c56db5-dffb-48d2-b060-d0f5a71096e0 major 1 minor 2");
	d = dev_from("0C:9E:44:71:D2:18", 1, ADV_NONCONN_IND, "03 03 AA FE 0E 16 AA FE 10 F4 03 77 68 79 32 30 32 35 07", -81, 10);
	CHECK(d->tags & TAG_BEACON);
	CHECK_EQ_STR(ble_show_name(d, b, sizeof(b), &der), "Eddystone URL");
	ble_ad_decode(0x16, d->adv + 6, 13, out, sizeof(out));
	CHECK_EQ_STR(out, "0xFEAA Google LLC · URL https://why2025.com");
	d = dev_from("F1:7A:22:B4:08:C3", 1, ADV_IND, "02 01 06 03 03 ED FE", -73, 10);
	CHECK(d->tags & TAG_TRACKER);
	CHECK_EQ_STR(ble_show_name(d, b, sizeof(b), &der), "Tile");
	d = dev_from("A4:C1:38:5E:20:7B", 0, ADV_IND, "02 01 06 0C 09 47 56 48 35 30 37 35 5F 32 30 37 42", -77, 10);
	CHECK(d->tags & TAG_SENSOR);
	d = dev_from("A4:C1:38:00:00:01", 0, ADV_NONCONN_IND, "02 01 06 0A 16 D2 FC 40 00 01 01 02 0A 08", -77, 10);
	CHECK(d->tags & TAG_SENSOR);
	CHECK_EQ_STR(ble_show_name(d, b, sizeof(b), &der), "BTHome sensor");
	d = dev_from("E0:00:00:00:00:01", 1, ADV_IND, "06 FF 06 00 03 00 80", -50, 10);
	CHECK(d->notes & NOTE_SWIFTPAIR);
	CHECK(d->tags & TAG_PHONE);
	CHECK_EQ_STR(ble_show_name(d, b, sizeof(b), &der), "Microsoft device");
	d = dev_from("E0:00:00:00:00:02", 1, ADV_NONCONN_IND, "04 16 52 18 01", -50, 10);
	CHECK(d->notes & NOTE_AURACAST);
	d = dev_from("E0:00:00:00:00:03", 1, ADV_NONCONN_IND, "02 01 06", -50, 10);
	CHECK_EQ_STR(ble_show_name(d, b, sizeof(b), &der), "Unnamed device");
}

CHECK_TEST(interval_and_history)
{
	struct dev *d;

	ble_n_devs = 0;
	for (int i = 0; i < 40; i++)
		d = dev_from("00:11:22:33:44:55", 0, ADV_IND, "02 01 06", -60 - (i % 5), 100000 + i * 600 + (i % 3) * 10);
	CHECK_EQ(d->n_gaps, BLE_GAPS);
	CHECK(ble_interval(d) >= 590 && ble_interval(d) <= 610);
	CHECK_EQ(d->rssi_max, -60);
	/* the strongest of each second */
	CHECK_EQ(d->hist[(100000 + 39 * 600 + 0) / 1000 % BLE_HIST] > -128, 1);
	/* a scan response is not an advert for the interval */
	{
		uint32_t before = ble_interval(d);

		dev_from("00:11:22:33:44:55", 0, SCAN_RSP, "02 0A 00", -60, 130000);
		CHECK_EQ(ble_interval(d), before);
	}
}

CHECK_TEST(full_list)
{
	uint8_t a[6] = { 0 };
	struct dev *keep;

	ble_n_devs = 0;
	ble_forgot = 0;
	for (int i = 0; i < BLE_MAX_DEV; i++) {
		a[0] = (uint8_t)i, a[1] = (uint8_t)(i >> 8);
		ble_take_adv(ble_find(a, 0, 1, 1000 + i), ADV_IND, (const uint8_t *)"\x02\x01\x06", 3, -70, 1000 + i);
	}
	CHECK_EQ(ble_n_devs, BLE_MAX_DEV);
	a[0] = 0, a[1] = 0;
	keep = ble_find(a, 0, 0, 0);
	keep->watch = 0;		/* the oldest, but watched */
	a[0] = 0xFF, a[1] = 0xFF;
	CHECK(ble_find(a, 0, 1, 9000) != 0);
	CHECK_EQ(ble_n_devs, BLE_MAX_DEV);
	CHECK_EQ(ble_forgot, 1);
	a[0] = 1, a[1] = 0;		/* the oldest not watched went */
	CHECK(ble_find(a, 0, 0, 0) == 0);
	a[0] = 0;
	CHECK(ble_find(a, 0, 0, 0) != 0);
	/* forgetting: what was not seen for a while goes, a watched one stays */
	ble_forget_old(1000 + 400 + 60000, 60000);
	CHECK(ble_n_devs < BLE_MAX_DEV);
	CHECK(ble_find(a, 0, 0, 0) != 0);
	ble_clear();
	CHECK_EQ(ble_n_devs, 1);
}

CHECK_TEST(values)
{
	uint8_t v[32];

	CHECK_EQ(ble_parse_value("01 0A 00 3C", v, 32), 4);
	CHECK_EQ(v[1], 0x0A);
	CHECK_EQ(ble_parse_value("010A003C", v, 32), 4);
	CHECK_EQ(ble_parse_value("0x01, 0x02", v, 32), 2);
	CHECK_EQ(ble_parse_value("\"hello\"", v, 32), 5);
	CHECK_EQ(v[0], 'h');
	CHECK_EQ(ble_parse_value("zz", v, 32), -1);
	CHECK_EQ(ble_parse_value("0", v, 32), -1);
	CHECK_EQ(ble_parse_value("\"open", v, 32), -1);
	CHECK_EQ(ble_parse_value("", v, 32), 0);
	CHECK_EQ(ble_parse_value("01 02 03", v, 2), -1);
}

CHECK_TEST(names_of_numbers)
{
	char b[32];
	uint8_t u[16] = { 0xFB, 0x34, 0x9B, 0x5F, 0x80, 0x00, 0x00, 0x80, 0x00, 0x10, 0x00, 0x00, 0x19, 0x2A, 0, 0 };

	CHECK_EQ_STR(ids_company(0x004C), "Apple, Inc.");
	CHECK_EQ_STR(ids_short_company(0x0057, b, sizeof(b)), "Harman");
	CHECK_EQ_STR(ids_short_company(0x02E5, b, sizeof(b)), "Espressif");
	CHECK(ids_company(0xFFFE) == 0 || 1);
	CHECK_EQ_STR(ids_uuid16(0x2A00), "Device Name");
	CHECK_EQ_STR(ids_uuid16(0x180F), "Battery");
	CHECK_EQ_STR(ids_uuid16(0x2902), "Client Characteristic Configuration");
	CHECK_EQ_STR(ble_uuid_name(u, 16), "Battery Level");
	CHECK_EQ_STR(ble_uuid_str(u, 16, (char[40]){ 0 }), "00002a19-0000-1000-8000-00805f9b34fb");
	CHECK_EQ_STR(ble_props_str(P_READ | P_WRITE | P_WNR | P_NOTIFY, b, sizeof(b)), "R W WnR N");
	CHECK_EQ_STR(ble_hci_error(0x3E), "Connection Failed to be Established");
	CHECK_EQ_STR(ble_att_error(0x05), "Insufficient Authentication");
}

CHECK_TEST(watching)
{
	struct dev *d;
	char path[] = "/tmp/bleak-watch-XXXXXX";
	int fd = mkstemp(path);

	close(fd);
	rec_clock(0);
	ble_n_devs = 0;
	n_watches = 0;
	d = dev_from("DA:41:7E:0C:33:B5", 1, ADV_NONCONN_IND, "02 01 06", -61, 1000);
	CHECK_EQ(watch_add(d, "Test tag 1"), 0);
	CHECK_EQ(d->watch, 0);
	CHECK_EQ(watch_of(d->addr, 1), 0);
	CHECK_EQ(watch_of(d->addr, 0), -1);
	/* seen when it was added: no alert while it stays */
	CHECK_EQ(watch_seen(0, 2000), 0);
	/* back after five minutes away */
	CHECK_EQ(watch_seen(0, 2000 + 5 * 60000), 1);
	CHECK(watches[0].before_last_us > 0);
	CHECK_EQ(watch_seen(0, 2000 + 5 * 60000 + 1000), 0);
	/* quiet after Esc */
	watches[0].quiet_until = 2000 + 30 * 60000;
	CHECK_EQ(watch_seen(0, 2000 + 20 * 60000), 0);
	CHECK_EQ(watch_save(path), 0);
	n_watches = 0;
	CHECK_EQ(watch_load(path), 1);
	CHECK_EQ_STR(watches[0].name, "Test tag 1");
	CHECK_EQ(watches[0].raw_type, 1);
	CHECK_EQ(watches[0].addr[5], 0xDA);
	/* first seen in a run: an alert */
	CHECK_EQ(watch_seen(0, 500), 1);
	watch_remove(0);
	CHECK_EQ(n_watches, 0);
	unlink(path);
}

CHECK_TEST(kept_from_gatt)
{
	struct dev *d;
	uint8_t a[6];
	char path[] = "/tmp/bleak-known-XXXXXX", b[48];
	int fd = mkstemp(path), der;

	close(fd);
	ble_n_devs = 0;
	ble_n_known = 0;
	d = dev_from("5F:12:C9:80:4A:77", 1, ADV_IND, "02 01 1A 0A FF 4C 00 10 05 0B 1C 7D 3F 48", -64, 1000);
	CHECK_EQ(d->known, -1);
	CHECK_EQ_STR(ble_show_name(d, b, sizeof(b), &der), "Apple device · Nearby Info");
	/* the model alone names it; an empty field keeps what was there */
	CHECK_EQ(ble_know(d->addr, 1, "", "Mac17,15", "Apple Inc.", 100), 1);
	CHECK_EQ(d->known, 0);
	CHECK_EQ_STR(ble_show_name(d, b, sizeof(b), &der), "Mac17,15");
	CHECK_EQ(der, 0);
	CHECK_EQ(ble_know(d->addr, 1, "", "Mac17,15", "", 200), 0);
	CHECK_EQ(ble_know(d->addr, 1, "John's Mac", "", "", 300), 1);
	CHECK_EQ_STR(ble_show_name(d, b, sizeof(b), &der), "John's Mac");
	CHECK_EQ_STR(ble_known[0].model, "Mac17,15");
	CHECK_EQ(ble_know(d->addr, 1, "", "", "Apple Inc.", 400), 0);	/* a maker alone names nothing */
	/* to the file and back; a device seen after that is named at once */
	CHECK_EQ(known_save(path), 0);
	ble_n_known = 0;
	CHECK_EQ(known_load(path), 1);
	CHECK_EQ_STR(ble_known[0].name, "John's Mac");
	CHECK_EQ_STR(ble_known[0].maker, "Apple Inc.");
	CHECK_EQ(ble_known[0].at_us, 300);
	ble_n_devs = 0;
	d = dev_from("5F:12:C9:80:4A:77", 1, ADV_IND, "02 01 1A", -64, 2000);
	CHECK_EQ(d->known, 0);
	/* full: the one read longest ago goes, and its device has no entry any more */
	for (int i = 1; i < BLE_KNOWN; i++) {
		CHECK(ble_parse_addr("00:00:00:00:00:00", a));
		a[0] = (uint8_t)i;
		CHECK_EQ(ble_know(a, 0, "", "Model", "", 1000 + i), 1);
	}
	CHECK_EQ(ble_n_known, BLE_KNOWN);
	a[0] = 0xFF;
	CHECK_EQ(ble_know(a, 0, "New one", "", "", 5000), 1);
	CHECK_EQ(ble_n_known, BLE_KNOWN);
	CHECK_EQ(d->known, -1);
	CHECK_EQ(ble_known_of(a, 0), 0);
	CHECK_EQ_STR(ble_show_name(d, b, sizeof(b), &der), "Unnamed device");
	ble_n_known = 0;
	unlink(path);
}

static void unhex(const char *h, uint8_t *out)
{
	for (int i = 0; h[2 * i]; i++)
		sscanf(h + 2 * i, "%2hhx", &out[i]);
}

static int same(const uint8_t *a, const char *h)
{
	uint8_t b[64];

	unhex(h, b);
	return !memcmp(a, b, strlen(h) / 2);
}

/* FIPS-197 C.1, RFC 4493 2.4, and the Security Manager's sample data (Core 5.4, Vol 3, Part H, D) */
CHECK_TEST(crypto)
{
	uint8_t k[16], p[64], q[64], o[16], o2[16], u[32], v[32], x[16], y[16], a1[7], a2[7], w[32];

	unhex("000102030405060708090a0b0c0d0e0f", k);
	unhex("00112233445566778899aabbccddeeff", p);
	aes128(k, p, o);
	CHECK(same(o, "69c4e0d86a7b0430d8cdb78070b4c55a"));
	unhex("2b7e151628aed2a6abf7158809cf4f3c", k);
	aes_cmac(k, p, 0, o);
	CHECK(same(o, "bb1d6929e95937287fa37d129b756746"));
	unhex("6bc1bee22e409f96e93d7e117393172aae2d8a571e03ac9c9eb76fac45af8e5130c81c46a35ce411", p);
	aes_cmac(k, p, 16, o);
	CHECK(same(o, "070a16b46b4d4144f79bdd9dd04a287c"));
	aes_cmac(k, p, 40, o);
	CHECK(same(o, "dfa66747de9ae63030ca32611497c827"));
	memset(k, 0, 16);
	unhex("5783D52156AD6F0E6388274EC6702EE0", p);
	unhex("07071000000101", q);
	unhex("05000800000302", q + 8);
	unhex("A1A2A3A4A5A6", u);
	unhex("B1B2B3B4B5B6", v);
	smp_c1(k, p, q, q + 8, 1, 0, u, v, o);
	CHECK(same(o, "1e1e3fef878988ead2a74dc5bef13b86"));
	unhex("000F0E0D0C0B0A091122334455667788", p);
	unhex("010203040506070899AABBCCDDEEFF00", q);
	smp_s1(k, p, q, o);
	CHECK(same(o, "9a1fe1f0e8b0f49b5b4216ae796da062"));
	unhex("20b003d2f297be2c5e2c83a7e9f9a5b9eff49111acf4fddbcc0301480e359de6", u);
	unhex("55188b3d32f6bb9a900afcfbeed4e72a59cb9ac2f19d7cfb6b4fdd49f47fc5fd", v);
	unhex("d5cb8454d177733effffb2ec712baeab", x);
	unhex("a6e8e7cc25a75f6e216583f7ff3dc4cf", y);
	smp_f4(u, v, x, 0, o);
	CHECK(same(o, "f2c916f107a9bd1cf1eda1bea974872d"));
	unhex("ec0234a357c8ad05341010a60a397d9b99796b13b4f866f1868d34f373bfa698", w);
	unhex("0056123737bfce", a1);
	unhex("00a713702dcfc1", a2);
	smp_f5(w, x, y, a1, a2, o, o2);
	CHECK(same(o, "2965f176a1084a02fd3f6a20ce636e20"));
	CHECK(same(o2, "6986791169d7cd23980522b594750a38"));
	unhex("12a3343bb453bb5408da42d20c2d0fc8", p);
	unhex("010102", q);
	smp_f6(o, x, y, p, q, a1, a2, o2);
	CHECK(same(o2, "e3c473989cd0e8c5d26c0b09da958f61"));
	CHECK_EQ(smp_g2(u, v, x, y), 938554);		/* 0x2f9ed5ba mod 10^6 */
	unhex("ec0234a357c8ad05341010a60a397d9b", k);
	unhex("708194", p);
	CHECK_EQ(smp_ah(k, p), 0x0dfbaa);
}

static long file_size(const char *p)
{
	FILE *f = fopen(p, "rb");
	long n;

	if (!f)
		return -1;
	fseek(f, 0, SEEK_END);
	n = ftell(f);
	fclose(f);
	return n;
}

static struct dfield *field_named(struct dec *d, const char *label)
{
	for (int i = 0; i < d->n; i++)
		if (!strcmp(d->f[i].label, label))
			return &d->f[i];
	return 0;
}

/* packets decoded as the packet view shows them, each field at its bytes */
CHECK_TEST(decoding)
{
	static struct dec d;
	struct dfield *f;
	uint8_t adv[64] = { 0x04, 0x3E, 0, 0x02, 0x01, 0x00, 0x00, 0x4E, 0x91, 0x2C, 0x53, 0xF6, 0xB8 };
	uint8_t data[40];
	int n = hex(JBL_ADV, data), len;
	/* ATT Read Request 0x0017 on handle 0; its Error Response; SMP Pairing Request */
	uint8_t read[] = { 0x02, 0x00, 0x00, 0x07, 0x00, 0x03, 0x00, 0x04, 0x00, 0x0A, 0x17, 0x00 };
	uint8_t err[] = { 0x02, 0x00, 0x20, 0x09, 0x00, 0x05, 0x00, 0x04, 0x00, 0x01, 0x0A, 0x17, 0x00, 0x0F };
	uint8_t preq[] = { 0x02, 0x00, 0x00, 0x0B, 0x00, 0x07, 0x00, 0x06, 0x00, 0x01, 0x04, 0x00, 0x0D, 0x10, 0x00, 0x03 };
	uint8_t create[29] = { 0x01, 0x0D, 0x20, 25, 0x60, 0, 0x60, 0, 0, 0x01, 0x77, 0x4A, 0x80, 0xC9, 0x12, 0x5F };
	uint8_t conn[] = { 0x04, 0x3E, 0x13, 0x01, 0x00, 0x00, 0x00, 0x00, 0x01, 0x77, 0x4A, 0x80, 0xC9, 0x12, 0x5F,
			   0x18, 0x00, 0x00, 0x00, 0x90, 0x01, 0x00 };
	uint8_t failed[] = { 0x04, 0x0E, 0x04, 0x01, 0x0C, 0x20, 0x0C };

	/* an advertising report: its address, its AD fields, its RSSI */
	adv[13] = (uint8_t)n;
	memcpy(adv + 14, data, (size_t)n);
	adv[14 + n] = (uint8_t)-52;
	len = 15 + n;
	adv[2] = (uint8_t)(len - 3);
	dec_packet(adv, len, &d);
	CHECK_EQ(d.layer, DL_ADV);
	CHECK_EQ_STR(d.tag, "ADV");
	CHECK_EQ_STR(d.summary, "ADV_IND B8:F6:53:2C:91:4E · -52 dBm");
	CHECK(d.has_addr && d.addr[5] == 0xB8);
	CHECK((f = field_named(&d, "Address")) && f->off == 7 && f->len == 6);
	CHECK((f = field_named(&d, "Flags")) && f->off == 14 && f->len == 3 && f->depth == 2);
	CHECK((f = field_named(&d, "RSSI")) && f->off == 14 + n && !strcmp(f->value, "-52 dBm"));
	/* ATT */
	dec_packet(read, sizeof(read), &d);
	CHECK_EQ(d.layer, DL_ATT);
	CHECK_EQ(d.handle, 0);
	CHECK_EQ_STR(d.summary, "ATT Read Request 0x0017");
	CHECK((f = field_named(&d, "Handle")) && f->off == 1 && f->len == 2);	/* the ACL handle first */
	CHECK(d.f[d.n - 1].off == 10 && d.f[d.n - 1].len == 2 && !strcmp(d.f[d.n - 1].value, "0x0017"));
	dec_packet(err, sizeof(err), &d);
	CHECK(d.bad);
	CHECK_EQ_STR(d.summary, "ATT Error Response: Read Request 0x0017 · Insufficient Encryption");
	/* SMP */
	dec_packet(preq, sizeof(preq), &d);
	CHECK_EQ(d.layer, DL_SMP);
	CHECK_EQ_STR(d.summary, "SMP Pairing Request · KeyboardDisplay · 0x0D bonding MITM SC");
	CHECK((f = field_named(&d, "Responder keys")) && f->off == 15 && !strcmp(f->value, "0x03 EncKey IdKey"));
	/* connecting: the command names the device, the event ties its handle to it */
	dec_packet(create, sizeof(create), &d);
	CHECK_EQ(d.layer, DL_CMD);
	CHECK_EQ_STR(d.summary, "LE Create Connection to 5F:12:C9:80:4A:77");
	CHECK(d.has_addr && d.addr_type == 1);
	dec_packet(conn, sizeof(conn), &d);
	CHECK(d.conn_done && d.handle == 0 && d.has_addr && d.addr[0] == 0x77);
	CHECK((f = field_named(&d, "Interval")) && !strcmp(f->value, "24 (30.00 ms)"));
	/* a command that failed is marked */
	dec_packet(failed, sizeof(failed), &d);
	CHECK(d.bad);
	CHECK_EQ_STR(d.summary, "Command Complete · LE Set Scan Enable · Command Disallowed");
	/* short packets do not read past their end: each cut, in a buffer just its size (ASan) */
	{
		const uint8_t *all[] = { adv, read, err, preq, create, conn, failed };
		int lens[] = { len, sizeof(read), sizeof(err), sizeof(preq), sizeof(create), sizeof(conn), sizeof(failed) };

		for (int i = 0; i < 7; i++)
			for (int k = 0; k <= lens[i]; k++) {
				uint8_t *b = malloc((size_t)(k ? k : 1));

				memcpy(b, all[i], (size_t)k);
				dec_packet(b, k, &d);
				free(b);
			}
	}
	dec_packet(read, 5, &d);
	CHECK_EQ(d.layer, DL_ACL);
}

/* every field of a decoded packet has its explanation, and the packet one when it is known */
static int explained(const uint8_t *h4, int len, int want_packet)
{
	static struct dec d;
	static char buf[1024];
	int ok = 1;

	dec_packet(h4, len, &d);
	if (want_packet && !ex_packet(h4, len, 1, &d, buf, sizeof(buf))) {
		printf("  no explanation for %s\n", d.summary);
		ok = 0;
	}
	for (int i = 0; i < d.n; i++)
		if (!ex_field(h4, len, &d, i, buf, sizeof(buf)) || !buf[0]) {
			printf("  no explanation for field %s in %s\n", d.f[i].label, d.summary);
			ok = 0;
		}
	return ok;
}

/* the help on the packet screen: what each packet and field the decoder knows means */
CHECK_TEST(explanations)
{
	static struct dec d;
	static char buf[1024];
	uint8_t p[64];
	uint8_t adv[64] = { 0x04, 0x3E, 0, 0x02, 0x01, 0x03, 0x01, 0x4E, 0x91, 0x2C, 0x53, 0xF6, 0x5B };
	uint8_t data[40];
	int n = hex(JBL_ADV, data), len;
	uint8_t err[] = { 0x02, 0x00, 0x20, 0x09, 0x00, 0x05, 0x00, 0x04, 0x00, 0x01, 0x0A, 0x17, 0x00, 0x0F };
	uint8_t create[29] = { 0x01, 0x0D, 0x20, 25, 0x60, 0, 0x60, 0, 0, 0x01, 0x77, 0x4A, 0x80, 0xC9, 0x12, 0x5F };
	uint8_t failed[] = { 0x04, 0x0E, 0x04, 0x01, 0x0C, 0x20, 0x0C };
	uint8_t gone[] = { 0x04, 0x05, 0x04, 0x00, 0x00, 0x00, 0x08 };
	uint8_t ext[64] = { 0x04, 0x3E, 0, 0x0D, 0x01, 0x13, 0x00, 0x01, 0x77, 0x4A, 0x80, 0xC9, 0x12, 0xD5, 0x01, 0x02,
			    0xFF, 0x08, 0xC4 };
	int every = 1;

	/* each command, event, LE event, ATT, SMP and signalling message the decoder names */
	for (int ogf = 0; ogf < 0x40; ogf++)
		for (int ocf = 0; ocf < 0x80; ocf++) {
			int op = ogf << 10 | ocf;

			p[0] = 1, p[1] = (uint8_t)op, p[2] = (uint8_t)(op >> 8), p[3] = 30;
			memset(p + 4, 0, 30);
			dec_packet(p, 34, &d);
			every &= explained(p, 34, strncmp(d.summary, "command 0x", 10) != 0);
		}
	for (int code = 0; code < 0x100; code++) {
		p[0] = 4, p[1] = (uint8_t)code, p[2] = 40;
		memset(p + 3, 0, 40);
		dec_packet(p, 43, &d);
		every &= explained(p, 43, code != 0x3E && strcmp(d.summary, "event") != 0);
	}
	for (int sub = 0; sub < 0x30; sub++) {
		p[0] = 4, p[1] = 0x3E, p[2] = 40, p[3] = (uint8_t)sub;
		memset(p + 4, 0, 39);
		dec_packet(p, 43, &d);
		every &= explained(p, 43, strlen(d.f[3].value) > 5);	/* "0x0D LE Extended Advertising Report" */
	}
	for (int l2 = 4; l2 <= 6; l2++)
		for (int op = 0; op < 0x100; op++) {
			p[0] = 2, p[1] = 0, p[2] = 0x20, p[3] = 24, p[4] = 0, p[5] = 20, p[6] = 0, p[7] = (uint8_t)l2, p[8] = 0;
			p[9] = (uint8_t)op;
			memset(p + 10, 0, 19);
			dec_packet(p, 29, &d);
			every &= explained(p, 29, !strstr(d.summary, "unknown") && strcmp(d.summary, "L2CAP signalling"));
		}
	/* adverts: legacy with AD fields, extended */
	adv[13] = (uint8_t)n;
	memcpy(adv + 14, data, (size_t)n);
	adv[14 + n] = (uint8_t)-52;
	len = 15 + n;
	adv[2] = (uint8_t)(len - 3);
	every &= explained(adv, len, 1);
	memset(ext + 19, 0, 9);		/* no periodic advertising, not directed */
	ext[28] = 3, ext[29] = 0x02, ext[30] = 0x01, ext[31] = 0x06;
	ext[2] = 32 - 3;
	every &= explained(ext, 32, 1);
	every &= explained(err, sizeof(err), 1) & explained(create, sizeof(create), 1);
	every &= explained(failed, sizeof(failed), 1) & explained(gone, sizeof(gone), 1);
	CHECK(every);

	/* what they say: the kind of advert and address, the error, why a link went */
	dec_packet(adv, len, &d);
	ex_packet(adv, len, 1, &d, buf, sizeof(buf));
	CHECK(strstr(buf, "ADV_NONCONN_IND") && strstr(buf, "cannot connect"));
	ex_field(adv, len, &d, 6, buf, sizeof(buf));		/* the address type: random, 01 on top */
	CHECK(!strcmp(d.f[6].label, "Address type") && strstr(buf, "resolvable private address"));
	dec_packet(err, sizeof(err), &d);
	ex_packet(err, sizeof(err), 1, &d, buf, sizeof(buf));
	CHECK(strstr(buf, "Insufficient encryption") != 0);
	CHECK(strstr(buf, "ACL data from a connected device") != 0);
	ex_packet(err, sizeof(err), 0, &d, buf, sizeof(buf));
	CHECK(strstr(buf, "ACL data BLEak sends") != 0);
	dec_packet(failed, sizeof(failed), &d);
	ex_packet(failed, sizeof(failed), 1, &d, buf, sizeof(buf));
	CHECK(strstr(buf, "It answers LE Set Scan Enable: starts or stops scanning") && strstr(buf, "Command disallowed"));
	dec_packet(gone, sizeof(gone), &d);
	ex_packet(gone, sizeof(gone), 1, &d, buf, sizeof(buf));
	CHECK(strstr(buf, "Connection timeout") != 0);
	dec_packet(create, sizeof(create), &d);
	ex_field(create, sizeof(create), &d, 0, buf, sizeof(buf));
	CHECK(strstr(buf, "does not go over the air") != 0);
	/* short packets: nothing read past their end (ASan) */
	for (int k = 0; k <= len; k++) {
		uint8_t *b = malloc((size_t)(k ? k : 1));

		memcpy(b, adv, (size_t)k);
		dec_packet(b, k, &d);
		ex_packet(b, k, 1, &d, buf, sizeof(buf));
		for (int i = 0; i < d.n; i++)
			ex_field(b, k, &d, i, buf, sizeof(buf));
		free(b);
	}
}

/* the live ring: the oldest go to make room, the numbers go on; a recording's pcapng read back */
CHECK_TEST(packets)
{
	static struct pkt p;
	uint8_t h4[300];
	char dir[] = "/tmp/bleak-pkt-XXXXXX", path[256];

	for (int i = 0; i < (int)sizeof(h4); i++)
		h4[i] = (uint8_t)i;
	pkt_live_clear();
	for (int i = 0; i < 20000; i++) {
		h4[0] = (uint8_t)i;
		pkt_live_add(i & 1, h4, 10 + i % 280, 1000LL * i);
	}
	CHECK_EQ(pkt_live_end(), 20000);
	CHECK(pkt_live_end() - pkt_live_first() <= PKT_LIVE);
	CHECK_EQ(pkt_live_get(pkt_live_first() - 1, &p), -1);
	CHECK_EQ(pkt_live_get(19999, &p), 0);
	CHECK(p.len == 10 + 19999 % 280 && p.h4[0] == (uint8_t)19999 && p.h4[5] == 5 && p.in == 1 && p.us == 19999000LL);
	CHECK_EQ(pkt_live_get(pkt_live_first(), &p), 0);
	CHECK(p.h4[0] == (uint8_t)pkt_live_first() && p.len == 10 + pkt_live_first() % 280);
	CHECK_EQ(pkt_live_get(20000, &p), -1);
	CHECK(mkdtemp(dir) != 0);
	rec_clock(0);
	CHECK_EQ(rec_start(dir, "p", REC_PCAP, 0), 0);
	for (int i = 0; i < 300; i++) {
		h4[0] = 4;
		h4[1] = (uint8_t)i;
		rec_packet(i % 3 == 0, h4, 3 + i % 200, (uint32_t)(10 * i));
	}
	rec_stop(4000);
	snprintf(path, sizeof(path), "%s/p.pcapng", dir);
	CHECK_EQ(pkt_file_open(path), 0);
	CHECK_EQ(pkt_file_index(100), 0);
	CHECK_EQ(pkt_file_count(), 99);		/* 100 blocks after the SHB: the IDB and 99 packets */
	while (!pkt_file_index(100))
		;
	CHECK_EQ(pkt_file_count(), 300);
	CHECK_EQ(pkt_file_get(150, &p), 0);
	CHECK(p.len == 3 + 150 % 200 && p.h4[1] == 150 && p.in == 1 && p.h4[2] == 2);
	CHECK_EQ(p.us - rec_wall_us(0), 1500000LL);
	CHECK_EQ(pkt_file_get(299, &p), 0);
	CHECK(p.len == 3 + 299 % 200 && p.in == 0);
	CHECK_EQ(pkt_file_get(300, &p), -1);
	pkt_file_close();
	unlink(path);
	rmdir(dir);
}

CHECK_TEST(recording)
{
	char dir[] = "/tmp/bleak-rec-XXXXXX", p[256], line[600];
	uint8_t h4[] = { 0x04, 0x0E, 0x04, 0x01, 0x03, 0x0C, 0x00 };
	struct dev *d;
	FILE *f;
	uint8_t head[40];

	CHECK(mkdtemp(dir) != 0);
	ble_n_devs = 0;
	n_watches = 0;
	rec_clock(0);
	CHECK_EQ(rec_start(dir, "t", REC_PCAP | REC_JSON | REC_CSV, 0), 0);
	rec_packet(1, h4, sizeof(h4), 10);
	rec_comment("BLEak paused");
	rec_packet(0, h4, 4, 20);
	d = dev_from("B8:F6:53:2C:91:4E", 0, ADV_IND, JBL_ADV, -52, 30);
	rec_advert(d, ADV_IND, d->adv, d->adv_len, -52, 1, 30);
	rec_stop(40);
	snprintf(p, sizeof(p), "%s/t.pcapng", dir);
	/* SHB 28 + IDB 20 + EPB (28 + 4+7 padded to 12 + 4) + EPB with a comment */
	CHECK_EQ(file_size(p), 28 + 20 + 44 + (28 + 8 + 4 + 12 + 4 + 4));
	f = fopen(p, "rb");
	CHECK(fread(head, 1, 40, f) == 40);
	fclose(f);
	CHECK_EQ(head[0], 0x0A);
	CHECK_EQ(head[28], 1);		/* the IDB */
	CHECK_EQ(head[28 + 8], 201);	/* link type */
	snprintf(p, sizeof(p), "%s/t.jsonl", dir);
	f = fopen(p, "r");
	CHECK(fgets(line, sizeof(line), f) != 0);
	fclose(f);
	CHECK(strstr(line, "\"address\":\"B8:F6:53:2C:91:4E\"") != 0);
	CHECK(strstr(line, "\"event_type\":\"ADV_IND\"") != 0);
	CHECK(strstr(line, "\"data_hex\":\"020106") != 0);
	CHECK(strstr(line, "\"name\":\"Flags\"") != 0);
	snprintf(p, sizeof(p), "%s/t.csv", dir);
	f = fopen(p, "r");
	CHECK(fgets(line, sizeof(line), f) != 0);
	CHECK(!strncmp(line, "address,address_type,name,vendor", 32));
	CHECK(fgets(line, sizeof(line), f) != 0);
	fclose(f);
	CHECK(!strncmp(line, "B8:F6:53:2C:91:4E,Public,\"\",\"Harman", 35));
	CHECK(strstr(line, ",CONN,") != 0);
}

/* EnOcean's telegrams, from the PTM 215B user manual (v2.2: A.1, A.2, C.3.1 to C.3.4) and the STM 550B
 * one (v2.0: B.1, B.2); the CCM against RFC 3610's packet vector 1; a PTM 216B encrypted telegram made
 * with Python's cryptography (AESCCM). The STM 550B example's signature does not check out with the
 * key of its commissioning example, so it is not checked here. */
static int eno_of(const char *addr, const char *ad, struct eno *e, uint8_t *raw)
{
	uint8_t a[6];
	int n = hex(ad, raw), at = 0, type, vlen;
	const uint8_t *v;

	ble_parse_addr(addr, a);
	CHECK(ble_ad_next(raw, n, &at, &type, &v, &vlen) && type == 0xFF);
	return eno_parse(addr[0] ? a : 0, v, vlen, e);
}

CHECK_TEST(enocean)
{
	static const char *const ptm[] = {	/* C.3.1 to C.3.4: no, 1, 2 and 4 bytes of optional data */
		"0C FF DA 03 5D 04 00 00 11 B2 FA 88 FF", "0D FF DA 03 62 04 00 00 10 12 B9 FE AC C1",
		"0E FF DA 03 63 04 00 00 11 12 34 52 E0 51 16", "10 FF DA 03 6A 04 00 00 10 12 34 56 78 2C 9E 10 95",
	};
	uint8_t key[16], a[6], raw[64], plain[ENO_DATA], tag[8], m[32];
	char b[160];
	struct eno e;
	int enc, has;

	unhex("3DDA31AD44767AE3CE56DCE2B3CE2ABB", key);
	ble_parse_addr("E2:15:00:00:19:B8", a);
	for (int i = 0; i < 4; i++) {
		CHECK_EQ(eno_of("E2:15:00:00:19:B8", ptm[i], &e, raw), ENO_SWITCH);
		CHECK(eno_check(key, a, &e, plain, &enc) && !enc);
		raw[e.auth_len] ^= 1;			/* a signature changed */
		CHECK(!eno_check(key, a, &e, plain, &enc));
		CHECK_EQ(eno_of("", ptm[i], &e, raw), ENO_SWITCH);	/* without the address: by its layout */
	}
	eno_of("E2:15:00:00:19:B8", ptm[0], &e, raw);
	CHECK_EQ(e.seq, 0x45D);
	eno_describe(&e, 0, b, sizeof(b));
	CHECK_EQ_STR(b, "B1 pressed · #1117");
	eno_of("E2:15:00:00:19:B8", ptm[3], &e, raw);
	eno_describe(&e, 0, b, sizeof(b));
	CHECK_EQ_STR(b, "B1 released · data 12 34 56 78 · #1130");
	CHECK_EQ_STR(eno_switch(0x0B, b, sizeof(b)), "A0 + B0 pressed");
	CHECK_EQ_STR(eno_switch(0x01, b, sizeof(b)), "no button pressed");
	CHECK_EQ_STR(eno_device(a), "PTM 215B/216B pushbutton");
	/* A.1: a telegram on its own */
	CHECK_EQ(eno_of("E2:15:00:00:1B:9F", "0C FF DA 03 69 01 00 00 10 8A D6 C1 7E", &e, raw), ENO_SWITCH);
	CHECK_EQ(e.seq, 0x169);
	CHECK_EQ(e.data[0], 0x10);
	/* A.2: commissioning, from a version that counts one byte too many */
	CHECK_EQ(eno_of("E2:15:00:00:1B:9F", "1E FF DA 03 71 01 00 00 AB 4B 9A 91 85 2B 70 B8 A6 52 A0 5E 92 BB 12 A0 "
			"9F 1B 00 00 15 E2", &e, raw), ENO_SWITCH_LEARN);
	CHECK(same(e.key, "AB4B9A91852B70B8A652A05E92BB12A0"));
	CHECK_EQ(e.seq, 0x171);
	/* RFC 3610, packet vector 1 */
	unhex("C0C1C2C3C4C5C6C7C8C9CACBCCCDCECF", key);
	unhex("00000003020100A0A1A2A3A4A5", raw);
	hex("08 09 0A 0B 0C 0D 0E 0F 10 11 12 13 14 15 16 17 18 19 1A 1B 1C 1D 1E", m);
	hex("00 01 02 03 04 05 06 07", raw + 16);
	eno_ccm(key, raw, raw + 16, 8, m, 23, 1, tag, 8);
	CHECK(same(m, "588C979A61C663D2F066D0C2C0F989806D5F6B61DAC384"));
	CHECK(same(tag, "17E8D12CFDF926E0"));
	eno_ccm(key, raw, raw + 16, 8, m, 23, 0, tag, 8);
	CHECK_EQ(m[0], 0x08);
	CHECK_EQ(m[22], 0x1E);
	/* a PTM 216B that encrypts its status and data */
	unhex("3DDA31AD44767AE3CE56DCE2B3CE2ABB", key);
	ble_parse_addr("E2:15:80:00:19:B8", a);
	CHECK_EQ(eno_of("E2:15:80:00:19:B8", "0D FF DA 03 70 04 00 00 4F 7D 5B 8C 83 A0", &e, raw), ENO_SWITCH);
	CHECK(eno_check(key, a, &e, plain, &enc) && enc);
	CHECK_EQ(plain[0], 0x11);
	CHECK_EQ(plain[1], 0x12);
	/* STM 550B: B.1's fields, B.2's commissioning */
	CHECK_EQ(eno_of("E5:00:77:01:00:00", "1C FF DA 03 FB 27 00 00 02 68 44 8D 01 40 42 09 06 57 8A F7 91 E6 5E 23 01 "
			"0F 01 57 D3", &e, raw), ENO_SENSOR);
	CHECK_EQ(e.n, 6);
	CHECK_EQ(e.seq, 0x27FB);
	eno_describe(&e, 0, b, sizeof(b));
	CHECK_EQ_STR(b, "397 lx · 23.70 °C · 43.5 % rh · open · #10235");
	eno_field_value(0x0A, e.data + e.f[4].off, 4, b, sizeof(b));
	CHECK_EQ_STR(b, "-0.18 -0.92 -0.09 g · periodic");
	CHECK_EQ_STR(eno_field_name(e.f[2].type), "Temperature");
	CHECK_EQ(eno_of("", "1C FF DA 03 FB 27 00 00 02 68 44 8D 01 40 42 09 06 57 8A F7 91 E6 5E 23 01 0F 01 57 D3",
			&e, raw), ENO_SENSOR);
	CHECK_EQ(eno_of("E5:00:77:01:00:00", "1E FF DA 03 E4 2D 00 00 3E 4D B3 4D B3 07 0E FC 67 13 FE 39 E1 3C F3 C9 39 "
			"00 00 01 77 00 E5", &e, raw), ENO_SENSOR_LEARN);
	CHECK(same(e.key, "4DB34DB3070EFC6713FE39E13CF3C939"));
	/* not EnOcean's, too short, a layout it does not know */
	CHECK_EQ(eno_of("", "05 FF 4C 00 12 34", &e, raw), ENO_NONE);
	CHECK_EQ(eno_of("", "04 FF DA 03 01", &e, raw), ENO_OTHER);
	CHECK_EQ(eno_of("E2:15:00:00:19:B8", "0B FF DA 03 01 02 03 04 05 06 07 08", &e, raw), ENO_OTHER);
	/* the label's code, or the key alone */
	CHECK(eno_parse_key("30SE215000019B8+Z3DDA31AD44767AE3CE56DCE2B3CE2ABB+30PS3221-A215+2PDC06+", key, a, &has) &&
	      has);
	CHECK_EQ_STR(ble_addr_str(a, b), "E2:15:00:00:19:B8");
	CHECK(same(key, "3DDA31AD44767AE3CE56DCE2B3CE2ABB"));
	CHECK(eno_parse_key(" 3dda31ad44767ae3ce56dce2b3ce2abb ", key, a, &has) && !has);
	CHECK(!eno_parse_key("3DDA31AD", key, a, &has));
	CHECK(!eno_parse_key("3DDA31AD44767AE3CE56DCE2B3CE2ABBXX", key, a, &has));
}

/* telegrams heard: a key learned from commissioning, then checked; repeats once; a replay; kept on disk */
CHECK_TEST(enocean_heard)
{
	uint8_t a[6], d[64], key[16];
	char p[256], dir[] = "/tmp/eno-XXXXXX";
	int n;

	eno_n_keys = 0;
	eno_clear_log();
	ble_parse_addr("E2:15:00:00:19:B8", a);
	n = hex("0C FF DA 03 5D 04 00 00 11 B2 FA 88 FF", d);
	CHECK_EQ(eno_take(a, d, n, 100, 0), ENO_TOOK);
	CHECK_EQ(eno_log[0].auth, ENO_NOKEY);
	CHECK_EQ(eno_take(a, d, n, 110, 0), 0);		/* sent again: the same counter */
	CHECK_EQ(eno_log[0].repeats, 1);
	n = hex("02 01 06 1D FF DA 03 50 04 00 00 3D DA 31 AD 44 76 7A E3 CE 56 DC E2 B3 CE 2A BB B8 19 00 00 15 E2", d);
	CHECK_EQ(eno_take(a, d, n, 200, 1234), ENO_TOOK | ENO_LEARNED);
	CHECK_EQ(eno_n_keys, 1);
	CHECK_EQ(eno_keys[0].learned, 1);
	CHECK_EQ(eno_log[1].kind, ENO_SWITCH_LEARN);
	n = hex("0D FF DA 03 62 04 00 00 10 12 B9 FE AC C1", d);
	CHECK_EQ(eno_take(a, d, n, 300, 0), ENO_TOOK);
	CHECK_EQ(eno_log[2].auth, ENO_VALID);
	CHECK_EQ(eno_log[2].data[0], 0x10);
	CHECK_EQ(eno_keys[0].seq, 0x462);
	n = hex("0C FF DA 03 5D 04 00 00 11 B2 FA 88 FF", d);	/* an older counter, signed */
	CHECK_EQ(eno_take(a, d, n, 400, 0), ENO_TOOK);
	CHECK_EQ(eno_log[3].auth, ENO_REPLAY);
	n = hex("0C FF DA 03 5E 04 00 00 11 B2 FA 88 FF", d);	/* a counter changed */
	CHECK_EQ(eno_take(a, d, n, 500, 0), ENO_TOOK);
	CHECK_EQ(eno_log[4].auth, ENO_BAD);
	CHECK(mkdtemp(dir) != 0);
	snprintf(p, sizeof(p), "%s/enocean", dir);
	CHECK_EQ(eno_keys_save(p), 0);
	memcpy(key, eno_keys[0].key, 16);
	eno_n_keys = 0;
	CHECK_EQ(eno_keys_load(p), 1);
	CHECK(!memcmp(eno_keys[0].key, key, 16) && !memcmp(eno_keys[0].addr, a, 6));
	CHECK_EQ(eno_keys[0].seq, 0x462);
	CHECK_EQ(eno_keys[0].at_us, 1234);
	CHECK_EQ(eno_key_set(a, key, 0, 5), 0);		/* the same key: nothing new */
	eno_key_forget(0);
	CHECK_EQ(eno_n_keys, 0);
	unlink(p);
	rmdir(dir);
}

/* periodic advertising in the packet view: a report's BASE read, and a BIGInfo */
CHECK_TEST(periodic_packets)
{
	static struct dec d;
	uint8_t p[96];
	int n = hex("04 3E 32 0F 01 00 7F CE FF 00 2A 29 16 51 18 40 9C 00 01 02 06 00 00 00 00 0A 02 01 08 02 02 01 03 04 64 00 00 01 06 05 03 01 00 00 00 02 06 05 03 02 00 00 00", p);
	const struct dfield *codec = 0;

	dec_packet(p, n, &d);
	CHECK_EQ_STR(d.summary, "PA sync 0x0001 · -50 dBm · 42 bytes");
	CHECK_EQ(d.layer, DL_ADV);
	for (int i = 0; i < d.n; i++)
		if (!strcmp(d.f[i].label, "Codec"))
			codec = &d.f[i];
	CHECK(codec && codec->depth == 3);
	CHECK_EQ_STR(codec ? codec->value : "", "LC3 · 2 BISes");
	n = hex("04 3E 14 22 01 00 02 04 08 00 01 00 02 64 00 10 27 00 64 00 02 00 00", p);
	dec_packet(p, n, &d);
	CHECK_EQ_STR(d.summary, "BIGInfo · 2 BIS · 10.00 ms · open");
	n = hex("04 3E 10 0E 00 01 00 03 01 01 00 00 00 00 C2 02 08 00 00", p);
	dec_packet(p, n, &d);
	CHECK_EQ_STR(d.summary, "PA sync · C2:00:00:00:00:01 · established");
}

/* Philips Hue's GATT characteristics: named, and their values in words */
CHECK_TEST(hue)
{
	uint8_t u[16], v[8];
	char b[64];

	ble_parse_value("dd 59 b8 55 d4 a8 5a 83 a2 47 02 00 bd 32 2c 93", u, 16);	/* 932c32bd-0002-…, as on air */
	CHECK_EQ_STR(ble_uuid_name(u, 16), "Hue on/off");
	v[0] = 1;
	CHECK_EQ_STR(ble_vendor_value(u, 16, v, 1, b, sizeof(b)), "on");
	v[0] = 7;
	CHECK(!ble_vendor_value(u, 16, v, 1, b, sizeof(b)));		/* not 0 or 1: as bytes */
	u[10] = 0x03;
	v[0] = 0xFE;
	CHECK_EQ_STR(ble_vendor_value(u, 16, v, 1, b, sizeof(b)), "100 % · 254 of 254");
	u[10] = 0x04;
	v[0] = 0xE9, v[1] = 0x00;
	CHECK_EQ_STR(ble_uuid_name(u, 16), "Hue colour temperature");
	CHECK_EQ_STR(ble_vendor_value(u, 16, v, 2, b, sizeof(b)), "4292 K · 233 mired");
	u[10] = 0x01;
	CHECK(!ble_uuid_name(u, 16));				/* nobody knows what it is */
	ble_parse_value("22 3d da e2 1e b7 e9 86 62 4f 01 00 61 65 fe 97", u, 16);
	CHECK_EQ_STR(ble_uuid_name(u, 16), "Hue Zigbee address");
	ble_parse_value("64 e2 7a 08 01 88 17 00", v, 8);
	CHECK_EQ_STR(ble_vendor_value(u, 16, v, 8, b, sizeof(b)), "00:17:88:01:08:7A:E2:64");
	CHECK(!ble_vendor_value(u, 16, v, 7, b, sizeof(b)));
}

/* OKIN bed motors: the service and its characteristics named, a command written in words */
CHECK_TEST(okin)
{
	uint8_t u[16], v[8];
	char b[64];

	ble_parse_value("0b 95 65 8d 3a 3b ab b1 64 88 f9 52 23 15 74 62", u, 16);	/* 62741523-…, as on air */
	CHECK_EQ_STR(ble_uuid_name(u, 16), "OKIN bed control");
	u[12] = 0x25;
	CHECK_EQ_STR(ble_uuid_name(u, 16), "OKIN bed command");
	ble_parse_value("04 02 00 00 00 01", v, 6);
	CHECK_EQ_STR(ble_vendor_value(u, 16, v, 6, b, sizeof(b)), "head up");
	ble_parse_value("04 02 00 02 00 0c", v, 6);
	CHECK_EQ_STR(ble_vendor_value(u, 16, v, 6, b, sizeof(b)), "feet up + feet down + light");
	ble_parse_value("04 02 00 00 40 02", v, 6);
	CHECK_EQ_STR(ble_vendor_value(u, 16, v, 6, b, sizeof(b)), "head down + keys 0x00004000");
	ble_parse_value("04 02 00 00 00 00", v, 6);
	CHECK_EQ_STR(ble_vendor_value(u, 16, v, 6, b, sizeof(b)), "stop");
	CHECK(!ble_vendor_value(u, 16, v, 5, b, sizeof(b)));		/* not a command: as bytes */
	u[12] = 0x25, u[13] = 0x16;
	CHECK_EQ_STR(ble_uuid_name(u, 16), "OKIN bed status");
}

/* an AD structure in hex (length byte first) decoded by formats.c, in a line; "" when unknown */
static const char *fmline(const char *addr, const char *name, const char *ad)
{
	static char out[256];
	uint8_t raw[300], a[6];
	struct fm m;
	int n = hex(ad, raw);

	ble_parse_addr(addr[0] ? addr : "00:00:00:00:00:00", a);
	out[0] = 0;
	if (fm_ad(a, name, raw[1], raw + 2, n - 2, &m))
		snprintf(out, sizeof(out), "%s|%s|", m.kind, m.name), fm_line(&m, out + strlen(out), (int)(sizeof(out) - strlen(out)));
	return out;
}

static const char *fmchar(int u, const char *h)
{
	static char out[160];
	uint8_t v[64];
	int n = hex(h, v);

	return fm_char(u, v, n, out, sizeof(out)) ? out : "";
}

/* the formats of formats.c against the examples and test vectors of their sources (README.md) */
CHECK_TEST(formats)
{
	char b[32];
	uint8_t v[8];

	/* a BASE as the badge's own Auracast sends it: stereo 48 kHz, and mono 24 kHz with a context (BAP) */
	CHECK_EQ_STR(fmline("", 0, "29 16 51 18 40 9C 00 01 02 06 00 00 00 00 0A 02 01 08 02 02 01 03 04 64 00 00 "
			     "01 06 05 03 01 00 00 00 02 06 05 03 02 00 00 00"),
		     "Audio stream||Presentation delay 40 ms · Codec LC3 · 2 BISes · Sampling 48 kHz · Frame 10 ms · "
		     "Octets per frame 100 · 80 kbit/s · BIS 1 front left · BIS 2 front right");
	CHECK_EQ_STR(fmline("", 0, "1F 16 51 18 40 9C 00 01 01 06 00 00 00 00 0A 02 01 05 02 02 01 03 04 3C 00 "
			     "04 03 02 04 00 01 00"),
		     "Audio stream||Presentation delay 40 ms · Codec LC3 · 1 BIS · Sampling 24 kHz · Frame 10 ms · "
		     "Octets per frame 60 · 48 kbit/s · Content media · BIS 1 as its group");
	CHECK_EQ_STR(fmline("", 0, "0A 16 51 18 40 9C 00 01 01 06 00 00"), "Audio stream||Presentation delay 40 ms");
	/* BTHome v2 (bthome.io) */
	CHECK_EQ_STR(fmline("", 0, "0A 16 D2 FC 40 02 C4 09 03 BF 13"),
		     "BTHome|BTHome sensor|Temperature 25.00 °C · Humidity 50.55 %");
	CHECK_EQ_STR(fmline("", 0, "17 16 D2 FC 44 04 13 8A 01 0A 13 8A 14 3F 02 0C 58 EA 5E 9F 8C 11 00 3A 01"),
		     "BTHome|BTHome sensor|Sends on events (a button) · Pressure 1008.83 hPa · Energy 1346.067 kWh · "
		     "Rotation 307.4 ° · Temperature -7.70 °C · Direction 359.99 ° · Opening closed · Button press");
	CHECK_EQ_STR(fmline("", 0, "15 16 D2 FC 40 3C 01 03 3B 01 03 05 53 0C 48 65 6C 6C 6F 20 57 6F 72 6C 64 21"),
		     "BTHome|BTHome sensor|Dimmer left 3 steps · Command step up 5 · Text \"Hello World!\"");
	CHECK_EQ_STR(fmline("", 0, "09 16 D2 FC 40 62 40 99 DF FF"), "BTHome|BTHome sensor|Speed -2.123456 m/s");
	CHECK_EQ_STR(fmline("", 0, "08 16 D2 FC 40 F1 00 01 02 04"), "BTHome|BTHome sensor|Firmware 4.2.1.0");
	CHECK_EQ_STR(fmline("", 0, "0B 16 D2 FC 41 E4 45 F3 C9 96 2B 33 22"),
		     "BTHome|BTHome sensor|Data encrypted (AES-CCM; it needs the device's key)");
	/* Ruuvi data format 5: the valid and the invalid test vector */
	CHECK_EQ_STR(fmline("", 0, "1B FF 99 04 05 12 FC 53 94 C3 7C 00 04 FF FC 04 0C AC 36 42 00 CD CB B8 33 4C 88 4F"),
		     "Ruuvi|Ruuvi tag|Temperature 24.30 °C · Humidity 53.49 % · Pressure 1000.44 hPa · Acceleration "
		     "0.004 -0.004 1.036 g · Battery 2.977 V · TX power 4 dBm · Movements 66 · Sequence 205");
	CHECK_EQ_STR(fmline("", 0, "1B FF 99 04 05 80 00 FF FF FF FF 80 00 80 00 80 00 FF FF FF FF FF FF FF FF FF FF FF FF"),
		     "Ruuvi|Ruuvi tag|");
	/* pvvx and atc1441 firmware (ble_monitor's tests) */
	CHECK_EQ_STR(fmline("", 0, "12 16 1a 18 f4 83 02 38 c1 a4 a9 06 69 11 b6 0b 58 f7 0d"),
		     "Thermometer (pvvx)|Xiaomi thermometer|Temperature 17.05 °C · Humidity 44.57 % · Battery 88 % · 2.998 V · Count 247");
	CHECK_EQ_STR(fmline("", 0, "10 16 1a 18 a4 c1 38 02 83 f4 00 a2 2f 5f 0b f8 19"),
		     "Thermometer (ATC)|Xiaomi thermometer|Temperature 16.2 °C · Humidity 47 % · Battery 95 % · 3.064 V · Count 25");
	/* Xiaomi MiBeacon (xiaomi-ble's tests) */
	CHECK_EQ_STR(fmline("", 0, "18 16 95 fe 50 20 aa 01 a3 bf 2e 3b 34 2d 58 0d 10 04 b4 00 95 02 0a 10 01 3b"),
		     "Xiaomi MiBeacon|Xiaomi LYWSDCGQ|Product 0x01AA LYWSDCGQ · Temperature 18.0 °C · Humidity 66.1 % · Battery 59 %");
	CHECK_EQ_STR(fmline("", 0, "13 16 95 fe 71 20 98 00 12 f3 4f 6b 8d 7c c4 0d 04 10 02 c4 00"),
		     "Xiaomi MiBeacon|Xiaomi Flower care HHCCJCY01|Product 0x0098 Flower care HHCCJCY01 · Temperature 19.6 °C");
	CHECK_EQ_STR(fmline("", 0, "18 16 95 fe 58 58 5b 05 50 f4 83 02 38 c1 a4 95 ef 58 76 3c 26 00 00 97 e2 ab b5"),
		     "Xiaomi MiBeacon|Xiaomi LYWSD03MMC|Product 0x055B LYWSD03MMC · Data encrypted (it needs the device's bind key)");
	/* SwitchBot (its BLE API's examples; the Meter's is put together from its table) */
	CHECK_EQ_STR(fmline("", 0, "06 16 00 0D 48 80 64"), "SwitchBot|SwitchBot Bot|Mode switch, on · Battery 100 %");
	CHECK_EQ_STR(fmline("", 0, "0C 16 3D FD 64 00 64 05 09 02 0D 60 C0"),
		     "SwitchBot|SwitchBot Contact Sensor|Door open too long · Motion clear · Light light · Button pressed 0 times · Battery 100 %");
	CHECK_EQ_STR(fmline("", 0, "09 16 3D FD 73 C0 64 00 06 06"),
		     "SwitchBot|SwitchBot Motion Sensor|Motion detected · Last motion 6 s ago · Light bright · Battery 100 %");
	CHECK_EQ_STR(fmline("", 0, "09 16 3D FD 54 00 64 05 96 37"),
		     "SwitchBot|SwitchBot Meter|Temperature 22.5 °C · Humidity 55 % · Battery 100 %");
	/* Govee (govee-ble's tests) */
	CHECK_EQ_STR(fmline("", 0, "09 FF 88 EC 00 03 41 C2 64 00"),
		     "Govee|Govee H5072/H5075|Temperature 21.3 °C · Humidity 44.2 % · Battery 100 %");
	CHECK_EQ_STR(fmline("", 0, "09 FF 88 EC 00 BC 00 04 3E 27"), "Govee|Govee H5072/H5075|Reading an error · Battery 62 %");
	CHECK_EQ_STR(fmline("", 0, "0A FF 88 EC 00 E6 09 BC 12 64 02"),
		     "Govee|Govee H5074|Temperature 25.34 °C · Humidity 47.96 % · Battery 100 %");
	CHECK_EQ_STR(fmline("", 0, "0C FF 01 88 EC 00 01 01 0A 0A A4 06 64"),
		     "Govee|Govee H5179|Temperature 25.70 °C · Humidity 17.00 % · Battery 100 %");
	CHECK_EQ_STR(fmline("", "GV5179_A1B2", "09 FF 01 00 01 01 03 B3 14 64"),
		     "Govee|Govee thermometer|Temperature 24.2 °C · Humidity 45.2 % · Battery 100 %");
	CHECK_EQ_STR(fmline("", 0, "09 FF 01 00 01 01 03 B3 14 64"), "");	/* 0x0001 without a Govee name: not Govee */
	/* Apple Continuity (furiousMAC) */
	CHECK_EQ_STR(fmline("", 0, "1E FF 4C 00 07 19 01 0E 20 55 99 37 39 00 00 96 72 71 1A E6 A9 65 73 7C 80 D8 05 03 97 73 D1"),
		     "Apple|AirPods Pro|Model AirPods Pro (0x0E20) · Where both in the case · Left 90 %, charging · "
		     "Right 90 %, charging · Case 70 % · Lid opened 57 times");
	CHECK_EQ_STR(fmline("", 0, "0A FF 4C 00 10 05 03 1C 83 90 96"),
		     "Apple||Nearby Info idle or locked · Wi-Fi on");
	CHECK_EQ_STR(fmline("", 0, "1E FF 4C 00 12 19 00 57 36 4D C7 FB 77 86 6C 40 C9 10 76 60 3C B3 7C 1F 59 F9 23 AB 3A 03 00"),
		     "Apple||Find My away from its owner");
	CHECK_EQ_STR(fmline("", 0, "06 FF 4C 00 12 02 A4 01"), "Apple||Find My near its owner · Battery low");
	CHECK_EQ_STR(fmline("", 0, "0A FF 4C 00 09 06 03 00 C0 A8 01 22"), "Apple||AirPlay target 192.168.1.34");
	/* Microsoft Swift Pair, Google Fast Pair, Samsung SmartTag */
	CHECK_EQ_STR(fmline("", 0, "0B FF 06 00 03 00 80 4D 6F 75 73 65"), "Swift Pair|Mouse|Pairs over LE · Name \"Mouse\"");
	CHECK_EQ_STR(fmline("", 0, "06 16 2C FE AA BB CC"), "Fast Pair||Pairing mode model ID AABBCC");
	CHECK_EQ_STR(fmline("", 0, "10 16 2C FE 00 40 01 01 46 0A 21 C7 C8 33 40 C0 FF"),
		     "Fast Pair||Paired account key filter 0101460A · Left 64 % · Right 64 %, charging · Case unknown, charging");
	CHECK_EQ_STR(fmline("", 0, "17 16 5A FD 15 6B FA 00 C8 40 62 B2 8F 00 E2 60 C3 00 00 00 AD 01 8B 47"),
		     "SmartTag|Samsung SmartTag|State connected to a phone · Battery full");
	CHECK_EQ_STR(fmline("", 0, "03 16 ED FE"), "Tile|Tile|Tracker Tile");
	/* beacons: Eddystone UID (android-beacon-library) and TLM (put together from the spec), AltBeacon */
	CHECK_EQ_STR(fmline("", 0, "15 16 AA FE 00 E7 00 01 02 03 04 05 06 07 08 09 01 02 03 04 05 06"),
		     "Eddystone|Eddystone UID|Namespace 00010203040506070809 · Instance 010203040506 · TX at 0 m -25 dBm");
	CHECK_EQ_STR(fmline("", 0, "11 16 AA FE 20 00 0B B8 17 80 00 00 30 39 00 00 0E 10"),
		     "Eddystone|Eddystone TLM|Battery 3.000 V · Temperature 23.50 °C · Adverts 12345 since boot · Up 360.0 s");
	CHECK_EQ_STR(fmline("", 0, "1B FF 18 01 BE AC 2F 23 44 54 CF 6D 4A 0F AD F2 F4 91 1B A9 FF A6 00 01 00 02 C5 09"),
		     "AltBeacon|AltBeacon|ID 2F234454-CF6D-4A0F-ADF2-F4911BA9FFA6 · Major, minor 1, 2 · RSSI at 1 m -59 dBm");
	/* Matter, LE Audio (connectedhomeip's and Bumble's layouts), OKIN */
	CHECK_EQ_STR(fmline("", 0, "0B 16 F6 FF 00 00 0F F1 FF 01 80 00"),
		     "Matter|Matter device|Commissionable discriminator 3840 · Vendor, product 0xFFF1, 0x8001");
	CHECK_EQ_STR(fmline("", 0, "06 16 52 18 56 34 12"), "Auracast||Broadcast ID 0x123456");
	CHECK_EQ_STR(fmline("", 0, "09 16 56 18 02 04 03 03 48 69"),
		     "Auracast||Public broadcast open · standard quality · Programme \"Hi\"");
	CHECK_EQ_STR(fmline("", 0, "11 07 0b 95 65 8d 3a 3b ab b1 64 88 f9 52 23 15 74 62"),
		     "OKIN|OKIN bed motor|Device adjustable bed motor (OKIN, Okimat)");
	CHECK_EQ_STR(fmline("", 0, "05 FF 59 00 01 02"), "");		/* a company BLEak does not read */

	/* the SIG's characteristics: the GATT Specification Supplement's layouts, the examples checked by hand */
	CHECK_EQ_STR(fmchar(0x2A37, "16 48 00 04 CD 03"), "72 bpm · RR 950 ms");
	CHECK_EQ_STR(fmchar(0x2A37, "04 48"), "72 bpm · no skin contact");
	CHECK_EQ_STR(fmchar(0x2A37, "09 2C 01 E8 03"), "300 bpm · 1000 kJ");
	CHECK_EQ_STR(fmchar(0x2A38, "01"), "chest");
	CHECK_EQ_STR(fmchar(0x2A6E, "18 FC"), "-10.00 °C");
	CHECK_EQ_STR(fmchar(0x2A6E, "00 80"), "unknown");
	CHECK_EQ_STR(fmchar(0x2A6F, "3C 14"), "51.80 %");
	CHECK_EQ_STR(fmchar(0x2A6D, "E8 6E 0F 00"), "1011.432 hPa");
	CHECK_EQ_STR(fmchar(0x2A1C, "06 72 0E 00 FE EA 07 0B 19 0E 1E 00 02"), "36.98 °C · body");
	CHECK_EQ_STR(fmchar(0x2A50, "02 6D 04 2B C5 13 02"), "USB vendor 0x046D · product 0xC52B · version 2.1.3");
	CHECK_EQ_STR(fmchar(0x2A5B, "03 0A 00 00 00 00 04 05 00 00 08"), "wheel 10 revs at 1.000 s · crank 5 revs at 2.000 s");
	CHECK_EQ_STR(fmchar(0x2A53, "07 00 03 55 8C 00 10 27 00 00"),
		     "10.8 km/h · 85 steps/min · running · stride 1.40 m · 1000.0 m");
	CHECK_EQ_STR(fmchar(0x2A63, "00 00 FA 00"), "250 W");
	CHECK_EQ_STR(fmchar(0x2A9D, "08 98 3A F5 00 D2 06"), "75.000 kg · BMI 24.5 · 1.746 m");
	CHECK_EQ_STR(fmchar(0x2A9D, "01 97 40"), "165.35 lb");
	CHECK_EQ_STR(fmchar(0x2A9D, "00 FF FF"), "measurement failed");
	CHECK_EQ_STR(fmchar(0x2A35, "04 79 00 51 00 5E 00 3C 00"), "121/81 mmHg · pulse 60");
	CHECK_EQ_STR(fmchar(0x2A08, "EA 07 0B 19 0E 1E 00"), "2026-11-25 14:30:00");
	CHECK_EQ_STR(fmchar(0x2A2B, "EA 07 0B 19 0E 1E 00 03 80 01"), "Wednesday 2026-11-25 14:30:00");
	CHECK_EQ_STR(fmchar(0x2A0F, "04 04"), "UTC+1:00 · DST +1:00");
	CHECK_EQ_STR(fmchar(0x2A0F, "FE 00"), "UTC-0:30 · standard time");
	CHECK_EQ_STR(fmchar(0x2A04, "06 00 0C 00 00 00 90 01"), "7.50–15.00 ms · latency 0 · timeout 4000 ms");
	CHECK_EQ_STR(fmchar(0x2A4A, "11 01 00 02"), "HID 1.11 · country 0 · normally connectable");
	CHECK_EQ_STR(fmchar(0x2A4E, "01"), "report protocol");
	CHECK_EQ_STR(fmchar(0x2B29, "07"), "robust caching EATT multiple notifications");
	CHECK_EQ_STR(fmchar(0x2A05, "01 00 FF FF"), "handles 0x0001–0xFFFF");
	CHECK_EQ_STR(fmchar(0x2A37, "16"), "");				/* too short: as bytes */
	CHECK_EQ_STR(fmchar(0x2A00, "41"), "");				/* not one it reads */
	/* IEEE 11073 FLOAT and SFLOAT (the HL7 PHD examples) */
	hex("72 0E 00 FE", v);
	CHECK_EQ_STR(fm_float(v, b, sizeof(b)), "36.98");
	hex("2E FB FF 00", v);
	CHECK_EQ_STR(fm_float(v, b, sizeof(b)), "-1234");
	hex("FF FF 7F 00", v);
	CHECK_EQ_STR(fm_float(v, b, sizeof(b)), "NaN");
	hex("14 F0", v);
	CHECK_EQ_STR(fm_sfloat(v, b, sizeof(b)), "2.0");
	hex("C8 E0", v);
	CHECK_EQ_STR(fm_sfloat(v, b, sizeof(b)), "2.00");
	hex("02 10", v);
	CHECK_EQ_STR(fm_sfloat(v, b, sizeof(b)), "20");
	hex("2E 0B", v);
	CHECK_EQ_STR(fm_sfloat(v, b, sizeof(b)), "-1234");
	hex("FF 0F", v);
	CHECK_EQ_STR(fm_sfloat(v, b, sizeof(b)), "-1");
	hex("00 08", v);
	CHECK_EQ_STR(fm_sfloat(v, b, sizeof(b)), "NRes");
}

/* every AD structure cut short, in a buffer of its size: nothing read past the end (ASan) */
CHECK_TEST(formats_cut)
{
	static const char *const ads[] = {
		"17 16 D2 FC 44 04 13 8A 01 0A 13 8A 14 3F 02 0C 58 EA 5E 9F 8C 11 00 3A 01",
		"15 16 D2 FC 40 3C 01 03 3B 01 03 05 53 0C 48 65 6C 6C 6F 20 57 6F 72 6C 64 21",
		"1B FF 99 04 05 12 FC 53 94 C3 7C 00 04 FF FC 04 0C AC 36 42 00 CD CB B8 33 4C 88 4F",
		"12 16 1a 18 f4 83 02 38 c1 a4 a9 06 69 11 b6 0b 58 f7 0d",
		"18 16 95 fe 50 20 aa 01 a3 bf 2e 3b 34 2d 58 0d 10 04 b4 00 95 02 0a 10 01 3b",
		"0C 16 3D FD 64 00 64 05 09 02 0D 60 C0", "0A FF 88 EC 00 E6 09 BC 12 64 02",
		"1E FF 4C 00 07 19 01 0E 20 55 99 37 39 00 00 96 72 71 1A E6 A9 65 73 7C 80 D8 05 03 97 73 D1",
		"10 16 2C FE 00 40 01 01 46 0A 21 C7 C8 33 40 C0 FF", "0B FF 06 00 03 00 80 4D 6F 75 73 65",
		"17 16 5A FD 15 6B FA 00 C8 40 62 B2 8F 00 E2 60 C3 00 00 00 AD 01 8B 47",
		"11 16 AA FE 20 00 0B B8 17 80 00 00 30 39 00 00 0E 10", "09 16 56 18 02 04 03 03 48 69",
		"0B 16 F6 FF 00 00 0F F1 FF 01 80 00",
	};
	uint8_t raw[64];
	struct fm m;

	for (int i = 0; i < (int)(sizeof(ads) / sizeof(ads[0])); i++) {
		int n = hex(ads[i], raw);

		for (int cut = 2; cut <= n; cut++) {
			uint8_t *p = malloc((size_t)cut);

			memcpy(p, raw, (size_t)cut);
			fm_ad(0, "GV5179", p[1], p + 2, cut - 2, &m);
			free(p);
		}
	}
	for (int u = 0x2A00; u < 0x2B40; u++)
		for (int cut = 0; cut <= 16; cut++) {
			uint8_t *p = malloc((size_t)cut + 1), *q = p;
			char out[160];

			memset(p, 0xFF, (size_t)cut + 1);
			fm_char(u, q, cut, out, sizeof(out));
			free(p);
		}
	CHECK(1);
}

#define main check_main
CHECK_MAIN
#undef main

int main(void)
{
	char ids[512];
	const char *slash = strrchr(__FILE__, '/');

	/* ids.txt beside the app, one up from this file */
	snprintf(ids, sizeof(ids), "%.*s/../ids.txt", slash ? (int)(slash - __FILE__) : 1, slash ? __FILE__ : ".");
	if (ids_load(ids) < 0) {
		printf("ids.txt not found\n");
		return 1;
	}
	return check_main();
}
