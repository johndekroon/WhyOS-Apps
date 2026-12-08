// SPDX-License-Identifier: MIT
/*
 * BLEak — which Bluetooth LE devices are near the badge, what each one
 * sends and what it gives away when you connect (sdapps/bleak/README.md).
 *
 * Screens: the scan list (type to filter, ■ options, ▲ pause, ✕ hunt), a
 * device in three tabs (Overview, Data, Raw), Hunt (find one device by its
 * signal), GATT (services and characteristics of a connected device) and
 * one characteristic (its value, notifications, writing), and the forms
 * Filter and Record. ble.h does the Bluetooth, rec.h the files; this file
 * only shows them.
 */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <time.h>
#include <unistd.h>

#include "whyos.h"
#include "ble.h"
#include "rec.h"
#include "sound.h"
#include "dec.h"
#include "explain.h"
#include "enocean.h"
#include "formats.h"
#include "pkt.h"

#define TICK_MS		100
#define LIST_MS		1000	/* the list redraws at most this often */
#define ORDER_MS	3000	/* and changes its order at most this often */
#define HOLD_MS		5000	/* nor within this long of a key that moves the focus */
#define PASS_DB16	(6 * 16)	/* by signal, a device passes another only this much stronger */

static uint32_t now;

/* ---- the settings ----------------------------------------------------------------- */

static void scan_changed(void);
static void list_changed(void);
static void follow_changed(void);

static const wos_setting settings[] = {
	{ "scan", "Scan type", "Active asks for scan responses; the device can see the badge", WOS_CHOICE, "active",
	  "active=Active|passive=Passive", .changed = scan_changed },
	{ "phy", "PHY", "Coded reaches further, needs extended scanning", WOS_CHOICE, "1m", "1m=1M|coded=1M + Coded",
	  .changed = scan_changed },
	{ "radio", "Radio time", "Balanced leaves room for Wi-Fi", WOS_CHOICE, "balanced",
	  "balanced=Balanced|continuous=Continuous", .changed = scan_changed },
	{ "hide", "Hide weaker than", "In the list and its filter; -100 shows everything", WOS_SLIDER, "-100", .min = -100,
	  .max = -30, .step = 5, .changed = list_changed, .unit = "dBm" },
	{ "forget", "Forget devices after", "Not seen for this long", WOS_CHOICE, "5",
	  "1=1 min|5=5 min|15=15 min|60=1 hour|0=Never" },
	{ "follow", "Follow address changes", "Guess which new address is a device that changed it", WOS_SWITCH, "1",
	  .changed = follow_changed },
	{ "alert_sound", "Alert sound", "When a watched device shows up", WOS_SWITCH, "1" },
	{ "hunt_sound", "Hunt sound", "Ticks faster as the signal gets stronger", WOS_SWITCH, "1" },
	{ 0 }
};

static const wos_setting filter_fields[] = {
	{ "f_conn", "Connectable only", 0, WOS_SWITCH, "0", .changed = list_changed },
	{ "f_named", "With a name only", 0, WOS_SWITCH, "0", .changed = list_changed },
	{ "f_nophones", "Hide phones and computers", "Apple Continuity, Microsoft Swift Pair", WOS_SWITCH, "0",
	  .changed = list_changed },
	{ "f_trackers", "Trackers only", "Find My, Tile, SmartTag, Google network", WOS_SWITCH, "0",
	  .changed = list_changed },
	{ "f_watched", "Watched only", 0, WOS_SWITCH, "0", .changed = list_changed },
	{ "f_min", "Weakest signal", "-100 shows everything; Settings › Hide weaker than hides too", WOS_SLIDER, "-100",
	  .min = -100, .max = -30, .step = 5, .changed = list_changed, .unit = "dBm" },
	{ 0 }
};

static const wos_setting rec_fields[] = {
	{ "rec_name", "Name", "Letters, digits and -; spaces become -", WOS_TEXT, "" },
	{ "rec_pcap", "pcapng", "Every HCI packet: BLEak's packet view and Wireshark open it", WOS_SWITCH, "1" },
	{ "rec_csv", "CSV", "One row per device, written at the stop", WOS_SWITCH, "1" },
	{ "rec_json", "JSON lines", "Every advert, decoded", WOS_SWITCH, "1" },
	{ 0 }
};

static void apply_cfg(void)
{
	ble_cfg.active = strcmp(wos_get("scan", 0), "passive") != 0;
	ble_cfg.coded = !strcmp(wos_get("phy", 0), "coded");
	ble_cfg.continuous = !strcmp(wos_get("radio", 0), "continuous");
	ble_follow_on = (int)wos_get_int("follow", 1);
}

static void follow_changed(void)
{
	apply_cfg();
}

static void scan_changed(void)
{
	apply_cfg();
	ble_rescan();
}

/* ---- the log and the files ----------------------------------------------------------- */

static void log_line(const char *line)
{
	char b[WOS_LOG_LEN], t[16];

	snprintf(b, sizeof(b), "%s %s", rec_time(now, t, 1), line);
	wos_log(b);
}

static void on_packet(int in, const uint8_t *h4, int len)
{
	rec_packet(in, h4, len, now);
	pkt_live_add(in, h4, len, rec_wall_us(now));
}

static wos_screen list_s, dev_s, hunt_s, gatt_s, char_s, filter_s, rec_s, recording_s, recs_s, recv_s, pk_s, pd_s,
	pf_s, kept_s;
static void alert(int w, struct dev *d);
static void eno_save(void);

static void on_advert(struct dev *d, int evtype, const uint8_t *data, int len, int rssi, int phy)
{
	rec_advert(d, evtype, data, len, rssi, phy, now);
	if (d->watch < 0 && n_watches)
		d->watch = (int8_t)watch_of(d->addr, d->raw_type);
	if (d->watch >= 0 && evtype != SCAN_RSP && watch_seen(d->watch, now))
		alert(d->watch, d);
	if (evtype != SCAN_RSP && (d->notes & NOTE_ENOCEAN) &&
	    eno_take(d->addr, data, len, now, rec_wall_us(now)) & ENO_LEARNED) {
		char a[18], line[96];

		snprintf(line, sizeof(line), "EnOcean key of %s learned from its commissioning telegram",
			 ble_addr_str(d->addr, a));
		log_line(line);
		wos_message("EnOcean key learned");
		eno_save();
	}
}

static const char *watch_path(void)
{
	static char p[160];

	return wos_path(WOS_CONFIG, "watch", p, sizeof(p)) ? p : 0;
}

static const char *bonds_path(void)
{
	static char p[160];

	return wos_path(WOS_CONFIG, "bonds", p, sizeof(p)) ? p : 0;
}

static void bonds_changed(void)
{
	if (bonds_path())
		bonds_save(bonds_path());
}

static const char *known_path(void)
{
	static char p[160];

	return wos_path(WOS_CONFIG, "known", p, sizeof(p)) ? p : 0;
}

/* EnOcean keys: APP_CONFIG, like the bonds */
static const char *eno_path(void)
{
	static char p[160];

	return wos_path(WOS_CONFIG, "enocean", p, sizeof(p)) ? p : 0;
}

static void eno_save(void)
{
	if (eno_keys_dirty && eno_path())
		eno_keys_save(eno_path());
}

/* ---- the scan list ----------------------------------------------------------------------- */

static int view[BLE_MAX_DEV], n_view;
static int list_top;		/* the first row in view */
static uint32_t viewed_at, ordered_at, moved_at;
static char filt[32];
static int filt_len;
static int paused;
static uint8_t focus_addr[6];
static int focus_has;
static int sort_by;		/* SORT_* */
enum { SORT_SIGNAL, SORT_LAST, SORT_FIRST, SORT_NAME, SORT_VENDOR, SORT_ADVERTS };
static const char *const sort_names[] = { "Signal", "Last seen", "First seen", "Name", "Vendor", "Adverts" };
static const char *const sort_keys[] = { "signal", "last", "first", "name", "vendor", "adverts" };

static void list_changed(void)
{
	viewed_at = 0;		/* now, not in a second */
	ordered_at = 0;
}

static int lower(int c)
{
	return c >= 'A' && c <= 'Z' ? c + 32 : c;
}

static int has_text(const char *hay, const char *needle)
{
	for (; *hay; hay++) {
		int i = 0;

		while (needle[i] && lower((unsigned char)hay[i]) == lower((unsigned char)needle[i]))
			i++;
		if (!needle[i])
			return 1;
	}
	return 0;
}

static const char *vendor_of(const struct dev *d, char *buf, int size)
{
	if (d->has_company && ids_short_company(d->company, buf, size))
		return buf;
	buf[0] = 0;			/* no manufacturer data: no vendor */
	return buf;
}

/* the Filter form's filters that are on (and Settings › Hide weaker than): how many, and in words */
static int form_filters(char *out, int size)
{
	static const struct { const char *key, *what; } sw[] = {
		{ "f_conn", "connectable only" }, { "f_named", "with a name only" },
		{ "f_nophones", "no phones" }, { "f_trackers", "trackers only" }, { "f_watched", "watched only" },
	};
	int n = 0, min = (int)wos_get_int("f_min", -100), hide = (int)wos_get_int("hide", -100);
	const char *one = 0;
	static char weak[32];

	for (size_t i = 0; i < sizeof(sw) / sizeof(sw[0]); i++)
		if (wos_get_int(sw[i].key, 0)) {
			n++;
			one = sw[i].what;
		}
	if (min > -100 || hide > -100) {
		snprintf(weak, sizeof(weak), "from %d dBm", min > hide ? min : hide);
		n++;
		one = weak;
	}
	if (out && n == 1)
		snprintf(out, (size_t)size, "%s", one);
	else if (out)
		snprintf(out, (size_t)size, "%d filters", n);
	return n;
}

static int shown(const struct dev *d)
{
	char b[48], a[18];
	int der;

	if (d->rssi < wos_get_int("hide", -100) || d->rssi < wos_get_int("f_min", -100))
		return 0;
	if (wos_get_int("f_conn", 0) && !(d->tags & TAG_CONN))
		return 0;
	if (wos_get_int("f_named", 0) && !d->name[0])
		return 0;
	if (wos_get_int("f_nophones", 0) && (d->tags & TAG_PHONE))
		return 0;
	if (wos_get_int("f_trackers", 0) && !(d->tags & TAG_TRACKER))
		return 0;
	if (wos_get_int("f_watched", 0) && d->watch < 0)
		return 0;
	if (!filt_len)
		return 1;
	return has_text(ble_show_name(d, b, sizeof(b), &der), filt) || has_text(ble_addr_str(d->addr, a), filt) ||
	       has_text(vendor_of(d, b, sizeof(b)), filt) ||
	       (d->has_company && ids_company(d->company) && has_text(ids_company(d->company), filt));
}

static int cmp_dev(const void *pa, const void *pb)
{
	const struct dev *a = &ble_devs[*(const int *)pa], *b = &ble_devs[*(const int *)pb];
	char na[48], nb[48];
	int da, db, r = 0;

	switch (sort_by) {
	case SORT_SIGNAL:
		r = b->rssi - a->rssi;
		break;
	case SORT_LAST:
		r = (int32_t)(b->last_ms - a->last_ms);
		break;
	case SORT_FIRST:
		r = (int32_t)(b->first_ms - a->first_ms);
		break;
	case SORT_NAME:
		ble_show_name(a, na, sizeof(na), &da);
		ble_show_name(b, nb, sizeof(nb), &db);
		r = da != db ? da - db : strcasecmp(na, nb);	/* unnamed last */
		break;
	case SORT_VENDOR:		/* A to Z, none last */
		vendor_of(a, na, sizeof(na));
		vendor_of(b, nb, sizeof(nb));
		r = !na[0] != !nb[0] ? !na[0] - !nb[0] : strcasecmp(na, nb);
		break;
	case SORT_ADVERTS:
		r = (int)b->n_adv - (int)a->n_adv;
		break;
	}
	return r ? r : memcmp(a->addr, b->addr, 6);
}

static int cmp_rank(const void *pa, const void *pb)
{
	const struct dev *a = &ble_devs[*(const int *)pa], *b = &ble_devs[*(const int *)pb];

	return (int)a->rank - (int)b->rank;
}

/*
 * By signal the order follows the smoothed signal, and a device passes the
 * one above it only when it is PASS_DB16 stronger: a signal that wavers by
 * a few dB leaves the list as it is. A new device finds its place at once.
 */
static void signal_order(void)
{
	qsort(view, (size_t)n_view, sizeof(view[0]), cmp_rank);
	for (int i = 1; i < n_view; i++)
		for (int j = i; j > 0; j--) {
			const struct dev *a = &ble_devs[view[j]], *b = &ble_devs[view[j - 1]];
			int t;

			if (a->rssi16 <= b->rssi16 + (a->rank == 0xFFFF ? 0 : PASS_DB16))
				break;
			t = view[j];
			view[j] = view[j - 1];
			view[j - 1] = t;
		}
}

/* the list as shown: filtered every second, sorted every three (in between
 * the order stays and newcomers go at the end), not while the focus moves,
 * the focus on its device */
static void rebuild(void)
{
	int resort = !ordered_at || (now - ordered_at >= ORDER_MS && now - moved_at >= HOLD_MS);

	n_view = 0;
	for (int i = 0; i < ble_n_devs; i++)
		if (shown(&ble_devs[i]))
			view[n_view++] = i;
	if (resort && sort_by == SORT_SIGNAL) {
		signal_order();
		ordered_at = now;
	} else if (resort) {
		qsort(view, (size_t)n_view, sizeof(view[0]), cmp_dev);
		ordered_at = now;
	} else {
		qsort(view, (size_t)n_view, sizeof(view[0]), cmp_rank);
	}
	{			/* an address that changed goes right under the one it became */
		static int moved[BLE_MAX_DEV], out[BLE_MAX_DEV];
		int n_moved = 0, n = 0;

		for (int i = 0; i < n_view; i++) {
			const struct dev *d = &ble_devs[view[i]];
			const struct dev *to = d->has_next ? ble_find(d->next, 1, 0, now) : 0;

			if (to && shown(to))
				moved[n_moved++] = view[i];
		}
		if (n_moved) {
			for (int i = 0; i < n_view; i++) {
				const struct dev *d = &ble_devs[view[i]];
				int skip = 0;

				for (int k = 0; k < n_moved; k++)
					skip |= moved[k] == view[i];
				if (skip)
					continue;
				out[n++] = view[i];
				for (int k = 0; k < n_moved; k++)
					if (!memcmp(ble_devs[moved[k]].next, d->addr, 6))
						out[n++] = moved[k];
			}
			if (n == n_view)	/* every one placed: a chain of changes could leave one out */
				memcpy(view, out, sizeof(view[0]) * (size_t)n);
		}
	}
	for (int i = 0; i < n_view; i++)
		ble_devs[view[i]].rank = (uint16_t)i;
	viewed_at = now;
	if (focus_has)
		for (int i = 0; i < n_view; i++)
			if (!memcmp(ble_devs[view[i]].addr, focus_addr, 6)) {
				list_top += i - list_s.focus;	/* the focus stays where it was on the screen */
				list_s.focus = i;
			}
}

static struct dev *at_row(int i)
{
	return i >= 0 && i < n_view && view[i] < ble_n_devs ? &ble_devs[view[i]] : 0;
}

/* one row for the state when there are no devices to show */
static int state_row(void)
{
	return ble.state != BLE_SCANNING && ble.state != BLE_IDLE && ble.state != BLE_CONNECTING &&
	       ble.state != BLE_CONNECTED ? 1 : !n_view;
}

static const struct wb_icon *bars_icon(int rssi)
{
	static const struct wb_icon *const ic[] = { &r_sig0, &r_sig1, &r_sig2, &r_sig3 };

	return ic[ble_bars(rssi) - 1];
}

static const char *tags_word(int t)
{
	return t & TAG_TRACKER ? "TRACKER" : t & TAG_BEACON ? "BEACON" : t & TAG_SENSOR ? "SENSOR" :
	       t & TAG_CONN ? "CONN" : 0;
}

static void list_row(int i, wos_row *r)
{
	static char label[48], sub[96], value[24], a[18], v[40], s[8];
	struct dev *d;
	int der;
	const char *tag;

	if (state_row()) {
		r->kind = WOS_ROW_INFO;
		r->icon = &r_bluetooth;
		switch (ble.state) {
		case BLE_OFF:
		case BLE_OPENING:
		case BLE_SETUP:
			r->label = "Starting Bluetooth…";
			snprintf(sub, sizeof(sub), "The C6 starts its controller on first use · try %d", ble.tries ? ble.tries : 1);
			r->sub = sub;
			break;
		case BLE_BUSY:
			r->label = "Bluetooth is in use";
			r->sub = "Another program holds the controller: the Bluetooth broadcast output, or ble_scan, "
				 "ble_adv or auracast in the Terminal. Stop it, then Enter.";
			break;
		case BLE_FAILED:
			if (ble.err == EACCES || ble.err == EPERM) {
				r->label = "Bluetooth is off on the badge";
				r->sub = "The logo key, then Settings › Connection › Bluetooth turns it on; back in BLEak, "
					 "Enter starts it.";
				break;
			}
			r->label = "Bluetooth did not start";
			snprintf(sub, sizeof(sub), "%s%s%s · Enter tries again", ble.why ? ble.why : "no controller",
				 ble.err ? ": " : "", ble.err ? (ble.bind_err ? strerror(ble.err) :
				 ble.err < 0x100 ? ble_hci_error(ble.err) : "") : "");
			r->sub = sub;
			break;
		default:
			if (ble_n_devs && n_view == 0) {
				int forms = form_filters(0, 0);

				snprintf(label, sizeof(label), "No devices match%s%s%s", filt_len ? " \"" : "",
					 filt, filt_len ? "\"" : "");
				r->label = label;
				snprintf(sub, sizeof(sub), "%s%s%s", filt_len ? "The filter looks at name, address and vendor. "
					 "Esc clears it." : "", forms ? (filt_len ? " ■ Filter… hides some too." :
					 "■ Filter… hides them all: ▲ there shows every device.") : "",
					 paused ? " The scan is paused: ▲ starts it again." : "");
				r->sub = sub[0] == ' ' ? sub + 1 : sub;
			} else {
				r->label = paused ? "Paused" : "Listening…";
				r->sub = paused ? "The scan is paused: the list does not change until ▲ starts it again." :
					 "No adverts yet. Devices show up as soon as they send one.";
			}
		}
		return;
	}
	if (!(d = at_row(i))) {
		r->label = "";
		r->kind = WOS_ROW_INFO;
		return;
	}
	ble_show_name(d, label, sizeof(label), &der);
	tag = tags_word(d->tags);
	vendor_of(d, v, sizeof(v));
	snprintf(sub, sizeof(sub), "%s%s%s · %s%s%s%s%s%s", tag ? tag : "", tag ? " · " : "", ble_addr_str(d->addr, a),
		 ble_kind_name(d->kind), v[0] ? " · " : "", v, d->watch >= 0 ? " · WATCHED" : "",
		 d->bond >= 0 ? " · PAIRED" : "", d->has_prev ? " · FOLLOWED" : d->has_next ? " · ADDRESS CHANGED" : "");
	snprintf(value, sizeof(value), "%d %s", d->rssi, ble_seen(now - d->last_ms, s));
	r->label = label;
	r->sub = sub;
	r->value = value;
	r->icon = bars_icon(d->rssi);
	r->kind = WOS_ROW_PLAIN;
}

static void open_device(int i);
static void open_hunt(int i);
static void connect_dev(int i);

static void list_choose(int i)
{
	if (ble.state == BLE_BUSY || ble.state == BLE_FAILED) {
		ble_start(getenv("BLEAK_HCI"), now);
		ble_scan(!paused);
		return;
	}
	if (at_row(i) && !state_row())
		open_device(i);
}

static void toggle_pause(int arg)
{
	(void)arg;
	paused = !paused;
	ble_scan(!paused);
	log_line(paused ? "scan paused" : "scan on");
	list_changed();
}

static void close_done(int c)
{
	if (c == 1)
		wos_quit();
}

/* typing filters; Backspace takes a letter back, Esc the whole filter */
static int list_key(int code, int ch)
{
	if (code == WOS_KEY_UP || code == WOS_KEY_DOWN || code == WOS_KEY_LEFT || code == WOS_KEY_RIGHT)
		moved_at = now;		/* the order holds while you look */
	if (code == WOS_KEY_ESC && !filt_len && rec.on) {	/* closing would end the recording: ask */
		static char body[160];

		snprintf(body, sizeof(body), "The recording %s stops and is saved. The logo key leaves BLEak running "
			 "instead, and the recording goes on.", rec.name);
		wos_ask("Close BLEak?", body, "Keep BLEak open|Stop recording and close", 0, 1, close_done);
		return 1;
	}
	if (code == WOS_KEY_ESC && filt_len) {
		filt_len = 0;
		filt[0] = 0;
		list_changed();
		return 1;
	}
	if (code == WOS_KEY_BACKSPACE && filt_len) {
		filt[--filt_len] = 0;
		list_changed();
		return 1;
	}
	if ((ch > ' ' || (ch == ' ' && filt_len)) && ch < 0x7f && filt_len < (int)sizeof(filt) - 1 && code != WOS_KEY_ENTER) {
		filt[filt_len++] = (char)ch;
		filt[filt_len] = 0;
		list_s.focus = 0;
		focus_has = 0;
		list_changed();
		return 1;
	}
	return 0;
}

/* the options */
static void opt_details(int i) { if (at_row(i) && !state_row()) open_device(i); }
static void opt_connect(int i) { if (at_row(i) && !state_row()) connect_dev(i); }
static void opt_hunt(int i) { if (at_row(i) && !state_row()) open_hunt(i); }
static void watch_dialog(struct dev *d);
static void opt_watch(int i) { if (at_row(i) && !state_row()) watch_dialog(at_row(i)); }
static void save_adverts(struct dev *d);
static void opt_save(int i) { if (at_row(i) && !state_row()) save_adverts(at_row(i)); }

static void opt_filter(int i)
{
	(void)i;
	wos_push(&filter_s);
}

static void sort_done(int c)
{
	if (c < 0)
		return;
	sort_by = c;
	wos_set("sort", sort_keys[c]);
	list_changed();
}

static void opt_sort(int i)
{
	(void)i;
	static const char *const ways[] = { "Signal, strongest first", "Last seen, newest first", "First seen, newest first",
					    "Name, A to Z, unnamed last", "Vendor, A to Z", "Adverts, most first" };
	static char choices[256];
	int k = 0;

	for (int w = 0; w < 6; w++)	/* the present one says so */
		k += snprintf(choices + k, sizeof(choices) - (size_t)k, "%s%s%s", w ? "|" : "", ways[w],
			      w == sort_by ? " (now)" : "");
	wos_ask("Sort by", 0, choices, sort_by, -1, sort_done);
}

static void rec_stopped(void);
static void open_recordings(int i);

static void opt_record(int i)
{
	char name[64];

	(void)i;
	if (rec.on) {			/* the recording that runs: ▲ stops it there */
		recording_s.focus = 0;
		wos_push(&recording_s);
		return;
	}
	rec_default_name(name, sizeof(name));
	wos_set("rec_name", name);
	wos_push(&rec_s);
}

static void clear_done(int c)
{
	if (c == 1) {
		ble_clear();
		log_line("list cleared");
		list_changed();
	}
}

static void opt_clear(int i)
{
	(void)i;
	wos_ask("Clear the list?", "Every device goes from the list; watched ones stay.", "Keep|Clear", 0, 1, clear_done);
}

static void opt_packets(int i);
static void identify(int arg);
static void open_kept(int i);
static void open_packets(int file, const char *name, const char *dev);

static void opt_unwatch(int i)
{
	struct dev *d = at_row(i);
	char b[64];

	if (!d || d->watch < 0)
		return;
	snprintf(b, sizeof(b), "Not watching %s any more", watches[(int)d->watch].name);
	watch_remove(d->watch);
	if (watch_path())
		watch_save(watch_path());
	wos_message(b);
}

static void opt_dev_packets(int i)
{
	char a[18];

	if (at_row(i))
		open_packets(0, 0, ble_addr_str(at_row(i)->addr, a));
}

/* the ■ menu: the focused device's options, a line, the list's own */
static wos_action list_menu[20];

static void build_list_menu(const struct dev *d)
{
	static char sorted[16];
	int n = 0;

	snprintf(sorted, sizeof(sorted), "%s", sort_names[sort_by]);
	if (d) {
		list_menu[n++] = (wos_action){ 1, "Details", 0, opt_details };
		if (d->tags & TAG_CONN)
			list_menu[n++] = (wos_action){ 1, "Connect", 0, opt_connect };
		list_menu[n++] = (wos_action){ 1, "Hunt", 0, opt_hunt };
		if (d->watch >= 0) {
			list_menu[n++] = (wos_action){ 1, "Rename the watch…", 0, opt_watch };
			list_menu[n++] = (wos_action){ 1, "Stop watching", 0, opt_unwatch };
		} else {
			list_menu[n++] = (wos_action){ 1, "Watch this device…", 0, opt_watch };
		}
		list_menu[n++] = (wos_action){ 1, "Packets of this device", 0, opt_dev_packets };
		list_menu[n++] = (wos_action){ 1, "Save adverts", 0, opt_save };
	}
	list_menu[n++] = (wos_action){ 1, "All packets", 0, opt_packets, 0, d ? WOS_SEP : 0 };
	list_menu[n++] = (wos_action){ 1, "Filter…", 0, opt_filter };
	list_menu[n++] = (wos_action){ 1, "Sort by…", 0, opt_sort, 0, 0, sorted };
	list_menu[n++] = (wos_action){ 1, rec.on ? "Stop recording…" : "Start recording…", 0, opt_record };
	list_menu[n++] = (wos_action){ 1, "Recordings", 0, open_recordings };
	list_menu[n++] = (wos_action){ 1, "Identify unnamed devices…", 0, identify };
	list_menu[n++] = (wos_action){ 1, "Kept on the badge", 0, open_kept };
	list_menu[n++] = (wos_action){ 1, "Clear list…", 0, opt_clear, 0, WOS_DANGER };
	list_menu[n] = (wos_action){ 0 };
}

/* ---- Identify: every connectable device without a name, connected to in turn ------------- */

#define IDENT_MAX	32
#define IDENT_SEEN_MS	10000	/* heard this long before ✕ or since (the scan is off while connected) */
#define IDENT_EACH_MS	15000	/* at most this long on one device */

static void learn(void);

static struct {
	int on, n, at;
	int step;		/* 0 next, 1 connecting and reading, 2 disconnecting */
	int named, silent, gone;	/* named by what they said; did not answer; not heard any more */
	uint32_t since, started;
	uint8_t addr[IDENT_MAX][6], type[IDENT_MAX];
} ident;

static int shown(const struct dev *d);

static int ident_wanted(const struct dev *d)
{
	return (d->tags & TAG_CONN) && !d->name[0] && (d->known < 0 || ble_known[(int)d->known].guess) &&
	       (int32_t)(d->last_ms - (ident.on ? ident.started : now)) > -IDENT_SEEN_MS;
}

static void ident_end(const char *why)
{
	char b[96];

	static char body[160];
	int k;

	ident.on = 0;
	list_s.busy = 0;
	list_s.busy_sub = 0;
	k = snprintf(b, sizeof(b), "%s%d of %d named", why, ident.named, ident.n);
	if (ident.silent)
		k += snprintf(b + k, sizeof(b) - (size_t)k, " · %d did not answer", ident.silent);
	if (ident.gone)
		snprintf(b + k, sizeof(b) - (size_t)k, " · %d gone", ident.gone);
	log_line(b);
	k = snprintf(body, sizeof(body), "%d of %d named", ident.named, ident.n);
	if (ident.silent)
		k += snprintf(body + k, sizeof(body) - (size_t)k, ", %d did not answer", ident.silent);
	if (ident.gone)
		k += snprintf(body + k, sizeof(body) - (size_t)k, ", %d had gone", ident.gone);
	snprintf(body + k, sizeof(body) - (size_t)k, ". %sScanning again.",
		 ident.named ? "Their names show in the list as NEW NAME for a minute. " : "");
	wos_ask(why[0] ? "Identify stopped" : "Identify done", body, "Close", 0, -1, 0);
	list_changed();
}

static void ident_abort(void)
{
	if (ident.step)
		ble_disconnect();
	ident_end("Stopped · ");
}

static void ident_go(int c)
{
	if (c != 1 || !ident.n)
		return;
	ident.on = 1;
	ident.started = now;
	list_s.abort = ident_abort;
	log_line("identifying the connectable devices without a name, one at a time");
}

/* ✕ on the list: the devices it shows that can be connected to and have no name, after a question */
static void identify(int arg)
{
	static char title[48], body[256];
	int order[BLE_MAX_DEV], k = 0;

	(void)arg;
	if (ble.state != BLE_SCANNING && ble.state != BLE_IDLE)
		return;
	for (int i = 0; i < ble_n_devs; i++)
		if (ident_wanted(&ble_devs[i]) && shown(&ble_devs[i]))
			order[k++] = i;
	for (int i = 1; i < k; i++)		/* the strongest first */
		for (int j = i; j > 0 && ble_devs[order[j - 1]].rssi < ble_devs[order[j]].rssi; j--) {
			int t = order[j];

			order[j] = order[j - 1];
			order[j - 1] = t;
		}
	if (!k) {
		wos_message("Every connectable device shown has a name");
		return;
	}
	memset(&ident, 0, sizeof(ident));
	for (int i = 0; i < k && i < IDENT_MAX; i++) {
		memcpy(ident.addr[i], ble_devs[order[i]].addr, 6);
		ident.type[i] = ble_devs[order[i]].raw_type;
	}
	ident.n = k < IDENT_MAX ? k : IDENT_MAX;
	snprintf(title, sizeof(title), "Identify %d device%s?", ident.n, ident.n == 1 ? "" : "s");
	snprintf(body, sizeof(body), "BLEak connects to each connectable device without a name that the list shows, "
		 "reads what it calls itself and disconnects: up to 15 s each. Scanning stops meanwhile, and the devices "
		 "can see the badge.%s", rec.on ? " The recording goes on." : "");
	wos_ask(title, body, "Cancel|Identify", 0, -1, ident_go);
}

/* the busy pop-up: the device being read and its step; the bar moves within a device too */
static void ident_show(void)
{
	static char sub[96];
	char nm[48], a[18];
	struct dev *d;
	int der, step = ble.state == BLE_CONNECTED ? gatt.step : 0;

	if (ident.at >= ident.n)
		return;
	d = ble_find(ident.addr[ident.at], ident.type[ident.at], 0, now);
	snprintf(sub, sizeof(sub), "%s · %s · %s", d ? ble_show_name(d, nm, sizeof(nm), &der) : "?",
		 ble_addr_str(ident.addr[ident.at], a), ident.step == 2 ? "disconnecting" :
		 ble.state == BLE_CONNECTING ? "connecting" : step < STEP_NAMES ? "finding services" : "reading names");
	list_s.busy_sub = sub;
	list_s.progress = (ident.at * 4 + (ident.step == 2 ? 4 : step)) * 1000 / (ident.n * 4);
}

/* on the tick: the next device, or the one being read */
static void ident_follow(void)
{
	static char busy[48];
	struct dev *d = 0;

	if (!ident.on)
		return;
	if (ident.step)
		ident_show();
	if (ident.step == 1) {
		if (ble.state == BLE_CONNECTED && gatt.step == STEP_DONE) {
			int k;

			learn();
			k = ble_known_of(gatt.addr, gatt.raw_type);
			ident.named += k >= 0 && !ble_known[k].guess;
			ble_disconnect();
			ident.step = 2;
			return;
		}
		if (ble.state == BLE_CONNECTING || ble.state == BLE_CONNECTED) {
			if (now - ident.since > IDENT_EACH_MS) {
				ble_disconnect();
				ident.silent++;
				ident.step = 2;
			}
			return;
		}
		ident.silent++;		/* no connection */
		ident.step = 0;
		ident.at++;
	}
	if (ident.step == 2) {
		if (ble.state == BLE_CONNECTED || ble.state == BLE_CONNECTING)
			return;
		ident.step = 0;
		ident.at++;
	}
	if (!ble_ready())
		return;
	while (ident.at < ident.n && (!(d = ble_find(ident.addr[ident.at], ident.type[ident.at], 0, now)) ||
				      !ident_wanted(d))) {
		if (!d || !(d->tags & TAG_CONN) || (int32_t)(d->last_ms - ident.started) <= -IDENT_SEEN_MS)
			ident.gone++;
		ident.at++;
	}
	if (ident.at >= ident.n) {
		ident_end("");
		return;
	}
	if (ble_connect(d, now) < 0)
		return;
	ident.step = 1;
	ident.since = now;
	snprintf(busy, sizeof(busy), "Identifying %d of %d", ident.at + 1, ident.n);
	list_s.busy = busy;
	ident_show();
}

static const wos_action list_keys[] = {
	{ WOS_KEY_ENTER, "open", "Device details" },
	{ WOS_KEY_MAIN, "pause", "Pause the scan, or scan again", toggle_pause },
	{ WOS_KEY_SECOND, "identify", "Connect to each connectable device without a name and read what it says it is",
	  identify },
	{ 0 }
};
static const wos_action list_keys_paused[] = {
	{ WOS_KEY_ENTER, "open", "Device details" },
	{ WOS_KEY_MAIN, "scan", "Pause the scan, or scan again", toggle_pause },
	{ WOS_KEY_SECOND, "identify", "Connect to each connectable device without a name and read what it says it is",
	  identify },
	{ 0 }
};
static const wos_action list_keys_none[] = { { 0 } };
static const wos_action list_keys_busy[] = {
	{ WOS_KEY_ENTER, "try again", "Try to start Bluetooth again" },
	{ 0 }
};

static void list_update(wos_screen *s)
{
	static char eb[64], right[32];
	struct dev *d;
	int busy = ble.state == BLE_BUSY || ble.state == BLE_FAILED;

	if (!viewed_at || now - viewed_at >= LIST_MS || (!n_view && ble_n_devs))
		rebuild();		/* the first devices at once, not "no match" for a second */
	s->n = state_row() ? 1 : n_view;
	if (s->focus >= s->n)
		s->focus = s->n ? s->n - 1 : 0;
	if ((d = at_row(s->focus)) && !state_row()) {
		memcpy(focus_addr, d->addr, 6);
		focus_has = 1;
	}
	d = state_row() ? 0 : at_row(s->focus);
	build_list_menu(d);
	s->menu = list_menu;
	s->actions = busy ? list_keys_busy : paused ? list_keys_paused : list_keys;
	s->choose = list_choose;
	if (busy || ble.state <= BLE_SETUP) {	/* a key that does nothing here is not shown */
		s->menu = 0;
		if (!busy) {
			s->actions = list_keys_none;
			s->choose = 0;
		}
	}
	if (filt_len || n_view != ble_n_devs)
		snprintf(eb, sizeof(eb), "%s SCAN · %s · %d OF %d", ble_cfg.active ? "ACTIVE" : "PASSIVE",
			 ble_cfg.coded && ble.extended ? "1M + CODED" : "1M", n_view, ble_n_devs);
	else
		snprintf(eb, sizeof(eb), "%s SCAN · %s · %d DEVICE%s", ble_cfg.active ? "ACTIVE" : "PASSIVE",
			 ble_cfg.coded && ble.extended ? "1M + CODED" : "1M", ble_n_devs, ble_n_devs == 1 ? "" : "S");
	if (ident.on)
		snprintf(eb, sizeof(eb), "IDENTIFYING · SCAN OFF");
	else if (paused && !busy && ble.state > BLE_SETUP)
		snprintf(eb, sizeof(eb), "PAUSED · %d DEVICE%s KEPT", ble_n_devs, ble_n_devs == 1 ? "" : "S");
	s->title = 0;
	s->eyebrow = busy ? "NOT SCANNING" : ble.state <= BLE_SETUP ? "STARTING" : eb;
	if (rec.on)
		snprintf(right, sizeof(right), "REC %02u:%02u", (unsigned)((now - rec.start_ms) / 60000),
			 (unsigned)((now - rec.start_ms) / 1000 % 60));
	else if (busy)
		snprintf(right, sizeof(right), "Stopped");
	else if (paused)
		snprintf(right, sizeof(right), "Paused");
	else if (n_view && !state_row())
		snprintf(right, sizeof(right), "%d / %d", s->focus + 1, n_view);
	else
		right[0] = 0;
	s->title_right = right;	/* for the tests: list_paint shows it as chips */
	s->esc = filt_len ? "clear" : 0;
}

/* ---- drawing as the design: a panel, chips, the scan list ------------------------------ */

#define PANEL_X		48
#define PANEL_Y		148
#define PANEL_W		(W - 2 * PANEL_X)
#define PANEL_H		(H - WB_HINT_BAR_H - 20 - PANEL_Y)
#define ROW_H		64
#define ROW_PITCH	66
#define LINE_FAINT	0x2A2A38	/* the design's rgba(255,255,255,0.10) on the panel */

/* a over b, a255 of a */
static uint32_t mix(uint32_t a, uint32_t b, int a255)
{
	uint32_t r = 0;

	for (int sh = 0; sh <= 16; sh += 8) {
		int ca = (int)(a >> sh & 255), cb = (int)(b >> sh & 255);

		r |= (uint32_t)((ca * a255 + cb * (255 - a255)) / 255) << sh;
	}
	return r;
}

/* the design's frosted panel */
static void panel(int x, int y, int w, int h)
{
	box(x, y, w, h, WB_SQUARE, WB_COLOR_VOID, 227, mix(0xFFFFFF, WB_COLOR_VOID, 66), 1, 0);
}

/* a tag such as TRACKER: mono, outlined in its colour; returns its width */
static int tag_chip(int x, int y, const char *word, uint32_t c)
{
	int w = text_w(&f_mono13, word, 16) + 12;

	box(x, y, w, 18, 2, WB_COLOR_VOID, 0, mix(c, WB_COLOR_VOID, 153), 1, 0);
	text(&f_mono13, x + 6, text_top(&f_mono13, y + 9), word, c, 16);
	return w;
}

/*
 * Text with the keys ▲ ■ ✕ in it, which the fonts do not have: each one as
 * a small key cap with its symbol in its colour, as on the key bar.
 */
static int text_k(const struct wb_font *f, int x, int y, const char *s, uint32_t c)
{
	char part[160];
	int k = 0, ch = f->ascent + f->descent;

	for (;;) {
		int key = !strncmp(s, "\xe2\x96\xb2", 3) ? 1 : !strncmp(s, "\xe2\x96\xa0", 3) ? 2 :
			  !strncmp(s, "\xe2\x9c\x95", 3) ? 3 : 0;

		if (key || !*s || k == (int)sizeof(part) - 1) {
			part[k] = 0;
			x = text(f, x, y, part, c, 0);
			k = 0;
		}
		if (!*s)
			return x;
		if (!key) {
			part[k++] = *s++;
			continue;
		}
		{
			int cx = x + 2, cy = y + ch / 2, r = ch / 3;
			uint32_t kc = key == 1 ? WB_COLOR_KEY_TRIANGLE : key == 2 ? WB_COLOR_KEY_SQUARE : WB_COLOR_KEY_CROSS;

			box(cx, y - 1, ch + 2, ch + 2, 3, WB_COLOR_SURFACE2, 255, WB_COLOR_LINE, 1, 0);
			cx += (ch + 2) / 2;
			if (key == 1)		/* a triangle, row by row */
				for (int i = 0; i < 2 * r; i++)
					fill(cx - i / 2, cy - r + i, i + 1, 1, kc);
			else if (key == 2)
				box(cx - r, cy - r, 2 * r, 2 * r, 1, 0, 0, kc, 2, 0);
			else
				for (int i = -r; i <= r; i++) {
					fill(cx + i, cy + i, 2, 2, kc);
					fill(cx + i, cy - i, 2, 2, kc);
				}
			x += ch + 2 + 6;
			s += 3;
		}
	}
}

/* a state at the header's right, such as SCANNING: drawn from its right edge; returns its left */
static int state_chip(int right, const char *word, uint32_t c, int dot)
{
	int w = text_w(&f_mono13, word, 16) + 24 + (dot ? 16 : 0), x = right - w, y = 104;

	box(x, y, w, 30, 2, c, 31, mix(c, WB_COLOR_VOID, 178), 1, 0);
	if (dot)
		box(x + 12, y + 11, 8, 8, 4, c, 255, 0, 0, 0);
	text(&f_mono13, x + 12 + (dot ? 16 : 0), text_top(&f_mono13, y + 15), word, c, 16);
	return x;
}

static uint32_t tag_colour(int t)
{
	return t & TAG_TRACKER ? WB_COLOR_YELLOW : WB_COLOR_TEXT_MID;
}

/* signal bars as the design's: four, 5 to 16 px high */
static void bars(int x, int bottom, int rssi, int on)
{
	static const int bh[] = { 5, 8, 12, 16 };
	int n = ble_bars(rssi);

	for (int i = 0; i < 4; i++)	/* on the focus's tint the empty bars must still show */
		fill(x + i * 6, bottom - bh[i], 4, bh[i], i < n ? WB_COLOR_CYAN : on ? mix(WB_COLOR_CYAN, WB_COLOR_VOID, 70) :
		     0x2E2E3A);
}

/* what kind of device, for its icon: from its tags, its appearance or its name */
enum { K_DEVICE, K_TRACKER, K_BEACON, K_SENSOR, K_PHONE, K_COMPUTER, K_WATCH, K_SPEAKER, K_SCREEN };

static int dev_kind_icon(const struct dev *d)
{
	int cat = d->has_appearance ? d->appearance >> 6 : -1;

	if (d->tags & TAG_TRACKER)
		return K_TRACKER;
	if (d->tags & TAG_BEACON)
		return K_BEACON;
	if (d->tags & TAG_SENSOR || cat == 0x0C || cat == 0x0D)	/* thermometer, heart rate */
		return K_SENSOR;
	if (cat == 1)
		return K_PHONE;
	if (cat == 2)
		return K_COMPUTER;
	if (cat == 3 || cat == 0x31)	/* watch, wearable audio */
		return K_WATCH;
	if (cat == 0x21 || cat == 0x25)	/* audio sink, headset */
		return K_SPEAKER;
	if (cat == 5 || cat == 0x0F || !strncmp(d->name, "[TV]", 4))
		return K_SCREEN;
	if (d->tags & TAG_PHONE)
		return K_PHONE;
	return K_DEVICE;
}

/* what kind of device, in a word: its appearance's category, else what its icon says */
static const char *kind_word(const struct dev *d)
{
	static const char *const icon_words[] = { "Device", "Tracker", "Beacon", "Sensor", "Phone or computer",
						  "Computer", "Watch", "Speaker or headphones", "Screen" };
	int cat = d->has_appearance ? d->appearance >> 6 : -1;

	switch (cat) {
	case 0x01: return "Phone";
	case 0x02: return "Computer";
	case 0x03: return "Watch";
	case 0x04: return "Clock";
	case 0x05: return "Display";
	case 0x06: return "Remote control";
	case 0x07: return "Eyeglasses";
	case 0x08: return "Tag";
	case 0x09: return "Keyring";
	case 0x0A: return "Media player";
	case 0x0C: return "Thermometer";
	case 0x0D: return "Heart rate sensor";
	case 0x0F: return "Keyboard, mouse or controller";
	case 0x21: return "Speaker";
	case 0x22: return "Microphone";
	case 0x25: return "Headphones";
	}
	return icon_words[dev_kind_icon(d)];
}

/* the design's 22 px stroke icons, from boxes */
static void kind_icon(int k, int x, int y, uint32_t c)
{
	switch (k) {
	case K_TRACKER:		/* a tag */
		box(x + 3, y + 3, 16, 16, 4, 0, 0, c, 2, 0);
		fill(x + 7, y + 7, 3, 3, c);
		break;
	case K_BEACON:		/* a point and its waves */
		box(x + 9, y + 9, 4, 4, 2, c, 255, 0, 0, 0);
		box(x + 4, y + 4, 14, 14, 7, 0, 0, c, 2, 0);
		break;
	case K_SENSOR:		/* a thermometer */
		box(x + 9, y + 1, 5, 13, 2, 0, 0, c, 2, 0);
		box(x + 7, y + 12, 9, 9, 4, 0, 0, c, 2, 0);
		break;
	case K_PHONE:
		box(x + 6, y + 1, 10, 20, 2, 0, 0, c, 2, 0);
		fill(x + 10, y + 16, 2, 2, c);
		break;
	case K_COMPUTER:
	case K_SCREEN:
		box(x + 1, y + 4, 20, 13, 2, 0, 0, c, 2, 0);
		fill(x + 7, y + 19, 8, 2, c);
		break;
	case K_WATCH:
		box(x + 6, y + 5, 10, 12, 2, 0, 0, c, 2, 0);
		fill(x + 8, y + 1, 6, 3, c);
		fill(x + 8, y + 18, 6, 3, c);
		break;
	case K_SPEAKER:
		box(x + 5, y + 1, 12, 20, 2, 0, 0, c, 2, 0);
		box(x + 8, y + 10, 6, 6, 3, 0, 0, c, 2, 0);
		break;
	default:		/* a device with lines of text */
		box(x + 4, y + 1, 14, 20, 2, 0, 0, c, 2, 0);
		fill(x + 8, y + 6, 6, 2, c);
		fill(x + 8, y + 10, 6, 2, c);
		fill(x + 8, y + 14, 3, 2, c);
	}
}

static int list_rows_fit(void)
{
	return (PANEL_H - 46 - 30 - 8) / ROW_PITCH;
}

/* one device's row: icon, name and tag, address · type · vendor, signal and bars, seen */
static void list_paint_row(int x, int y, int w, struct dev *d, int on)
{
	char name[48], sub[96], a[18], v[40], b[24];
	const char *tag = tags_word(d->tags);
	int der, rx = x + w - 16, seen_r = rx, rssi_r = rx - 40 - 14, tx = x + 12 + 22 + 14;
	int text_r = rssi_r - 84 - 14, cy = y + ROW_H / 2, nw;

	if (on)
		box(x, y, w, ROW_H, WB_SQUARE, WB_COLOR_CYAN, 56, WB_COLOR_CYAN, 2, &GLOW_FOCUS);
	kind_icon(dev_kind_icon(d), x + 12, cy - 11, on ? WB_COLOR_CYAN : d->has_next ? WB_COLOR_TEXT_LOW : WB_COLOR_TEXT_MID);
	ble_show_name(d, name, sizeof(name), &der);
	{
		/* the kind as a chip, then what the user set or BLEak found: watched, paired, followed, just named */
		const char *chips[4];
		uint32_t cc[4];
		int nc = 0, cw = 0, e;
		long long wall = rec_wall_us(now);

		if (tag)
			chips[nc] = tag, cc[nc++] = tag_colour(d->tags);
		if (d->watch >= 0)
			chips[nc] = "WATCHED", cc[nc++] = WB_COLOR_PINK;
		if (d->bond >= 0)
			chips[nc] = "PAIRED", cc[nc++] = WB_COLOR_CYAN;
		if (d->has_prev)
			chips[nc] = "FOLLOWED", cc[nc++] = WB_COLOR_YELLOW;
		else if (d->known >= 0 && !ble_known[(int)d->known].guess && wall - ble_known[(int)d->known].at_us < 60000000LL)
			chips[nc] = "NEW NAME", cc[nc++] = WB_COLOR_OK;
		for (int k = 0; k < nc; k++)
			cw += text_w(&f_mono13, chips[k], 16) + 12 + 6;
		nw = text_r - tx - (nc ? cw + 2 : 0);
		e = text(&f_ui20, tx, y + 9, wb_fit(&f_ui20, name, nw, sub, sizeof(sub)),
			 d->has_next ? WB_COLOR_TEXT_LOW : der ? WB_COLOR_TEXT_MID : WB_COLOR_TEXT_HI, 0) + 8;
		for (int k = 0; k < nc; k++)
			e += tag_chip(e, y + 12, chips[k], cc[k]) + 6;
	}
	vendor_of(d, v, sizeof(v));
	if (d->has_next)	/* an address that changed: where it went */
		snprintf(sub, sizeof(sub), "%s → now %s", ble_addr_str(d->addr, a), ble_addr_str(d->next, b));
	else
		snprintf(sub, sizeof(sub), "%s · %s%s%s", ble_addr_str(d->addr, a), ble_kind_name(d->kind), v[0] ? " · " : "",
			 v);
	text(&f_mono13, tx, y + 38, wb_fit(&f_mono13, sub, text_r - tx, name, sizeof(name)), WB_COLOR_PLACEHOLDER, 0);
	bars(rssi_r - 22, cy + 8, d->rssi, on);
	snprintf(b, sizeof(b), "%d", d->rssi);
	text(&f_mono14, rssi_r - 22 - 8 - text_w(&f_mono14, b, 0), text_top(&f_mono14, cy), b, WB_COLOR_TEXT_MID, 0);
	ble_seen(now - d->last_ms, b);
	text(&f_mono13, seen_r - text_w(&f_mono13, b, 0), text_top(&f_mono13, cy), b, WB_COLOR_TEXT_MID, 0);
}

/* the state in the panel when there is no device to show: Starting, Busy, Listening, no match */
static void list_paint_state(int x, int y, int w)
{
	for (int i = 0; i < 1; i++) {
		wos_row r = { 0 };
		int ry = y + i * 80;

		list_row(i, &r);
		if (r.icon)
			icon(r.icon, x + 10, ry + 10, WB_COLOR_TEXT_MID, 255);
		text(&f_ui22, x + 48, ry + 8, r.label, i ? WB_COLOR_TEXT_MID : WB_COLOR_TEXT_HI, 0);
		if (r.sub && (strstr(r.sub, "\xe2\x96") || strstr(r.sub, "\xe2\x9c")))
			text_k(&f_ui16, x + 48, ry + 40, r.sub, WB_COLOR_PLACEHOLDER);
		else if (r.sub)
			text_wrap(&f_ui16, x + 48, ry + 40, w - 64, 22, r.sub, WB_COLOR_PLACEHOLDER, 2, 1);
	}
}

static void list_paint(int x0, int y0, int w0, int h0)
{
	int x = PANEL_X, y = PANEL_Y, w = PANEL_W, fit = list_rows_fit(), ry = y + 46 + 30 + 4, right = W - PANEL_X;
	char b[64];

	(void)x0, (void)y0, (void)w0, (void)h0;
	/* the state at the header's right */
	if (rec.on) {
		snprintf(b, sizeof(b), "REC %02u:%02u", (unsigned)((now - rec.start_ms) / 60000),
			 (unsigned)((now - rec.start_ms) / 1000 % 60));
		right = state_chip(right, b, WB_COLOR_PINK, 1) - 8;
	}
	if (ble.state == BLE_SCANNING && !paused)
		state_chip(right, "SCANNING", WB_COLOR_PINK, 1);
	else if (ble.state == BLE_BUSY || ble.state == BLE_FAILED)
		state_chip(right, "STOPPED", WB_COLOR_TEXT_MID, 0);
	else if (ble.state <= BLE_SETUP)
		state_chip(right, "STARTING", WB_COLOR_TEXT_MID, 0);
	else if (paused)
		state_chip(right, "PAUSED", WB_COLOR_TEXT_MID, 0);

	panel(x, y, w, PANEL_H);
	/* the filter line: what is typed, or how to */
	{
		int cy = y + 23, tx = x + 16 + 20 + 10;
		const char *what;

		box(x + 18, cy - 8, 13, 13, 6, 0, 0, WB_COLOR_CYAN, 2, 0);	/* a magnifier */
		fill(x + 30, cy + 4, 2, 6, WB_COLOR_CYAN);
		fill(x + 31, cy + 6, 4, 2, WB_COLOR_CYAN);
		if (filt_len) {
			int e = text(&f_ui18, tx, text_top(&f_ui18, cy), filt, WB_COLOR_TEXT_HI, 0);

			fill(e + 2, cy - 11, 2, 22, WB_COLOR_CYAN);
		} else {
			text(&f_ui18, tx, text_top(&f_ui18, cy), "Type to filter", WB_COLOR_PLACEHOLDER, 0);
		}
		{
			char forms[32];
			int nf = form_filters(forms, sizeof(forms));

			if (nf)
				snprintf(b, sizeof(b), "%s · %d of %d · by %s", forms, n_view, ble_n_devs, sort_names[sort_by]);
			else if (filt_len || n_view != ble_n_devs)
				snprintf(b, sizeof(b), "%d of %d · by %s", n_view, ble_n_devs, sort_names[sort_by]);
			else
				snprintf(b, sizeof(b), "All devices · by %s", sort_names[sort_by]);
			for (char *p = strstr(b, "by ") + 3; *p; p++)
				*p = (char)lower((unsigned char)*p);
			what = b;
			text(&f_mono13, x + w - 16 - text_w(&f_mono13, what, 0), text_top(&f_mono13, cy), what,
			     nf || filt_len ? WB_COLOR_CYAN : WB_COLOR_PLACEHOLDER, 0);
		}
		fill(x + 1, y + 46, w - 2, 1, LINE_FAINT);
	}
	/* the columns */
	{
		int cy = y + 46 + 15, rx = x + w - 6 - 16;

		text(&f_mono13, x + 6 + 12 + 22 + 14, text_top(&f_mono13, cy), "DEVICE · ADDRESS · TYPE · VENDOR",
		     WB_COLOR_PLACEHOLDER, 24);
		text(&f_mono13, rx - 40 - 14 - text_w(&f_mono13, "RSSI", 24), text_top(&f_mono13, cy), "RSSI",
		     WB_COLOR_PLACEHOLDER, 24);
		text(&f_mono13, rx - text_w(&f_mono13, "SEEN", 24), text_top(&f_mono13, cy), "SEEN", WB_COLOR_PLACEHOLDER, 24);
		fill(x + 1, y + 46 + 30, w - 2, 1, LINE_FAINT);
	}
	if (state_row()) {
		list_paint_state(x + 16, ry + 8, w - 32);
		return;
	}
	if (list_s.focus < list_top)
		list_top = list_s.focus;
	if (list_s.focus >= list_top + fit)
		list_top = list_s.focus - fit + 1;
	if (list_top > n_view - fit)
		list_top = n_view - fit;
	if (list_top < 0)
		list_top = 0;
	for (int i = list_top; i < n_view && i < list_top + fit; i++)
		list_paint_row(x + 6, ry + (i - list_top) * ROW_PITCH, w - 12, at_row(i), i == list_s.focus);
	if (n_view > fit)
		scrollbar(x + w + 9, y + 76, PANEL_H - 76, n_view * ROW_PITCH, fit * ROW_PITCH, list_top * ROW_PITCH);
}

/* ---- a device --------------------------------------------------------------------------- */

static uint8_t dev_addr[6], dev_type;
static int dev_tab;		/* 0 Overview, 1 Data, 2 Raw */
static int dev_top;		/* the first row in view */
static const char *const tab_names[] = { "Overview", "Data", "Raw" };

static struct dev *cur_dev(void)
{
	return ble_find(dev_addr, dev_type, 0, now);
}

/* the device screen on this device, from its first tab */
static void show_device(struct dev *d)
{
	memcpy(dev_addr, d->addr, 6);
	dev_type = d->raw_type;
	dev_tab = 0;
	ble_watching_payloads = d;
	ble_n_payloads = 0;
	if (d->adv_len) {		/* what it sends now is the first payload kept */
		ble_payloads[0].ms = d->adv_ms;
		ble_payloads[0].rsp = 0;
		ble_payloads[0].len = d->adv_len;
		memcpy(ble_payloads[0].data, d->adv, d->adv_len);
		ble_n_payloads = 1;
	}
	if (d->rsp_len) {
		struct payload *p = &ble_payloads[ble_n_payloads++];

		p->ms = d->rsp_ms;
		p->rsp = 1;
		p->len = d->rsp_len;
		memcpy(p->data, d->rsp, d->rsp_len);
	}
	dev_s.focus = 0;
	dev_top = 0;
}

static void open_device(int i)
{
	struct dev *d = at_row(i);

	if (!d)
		return;
	show_device(d);
	wos_push(&dev_s);
}


/* rows: label, value, sub, and how they look (ST_*); built into a table each frame */
#define DROWS 64
enum {
	ST_PAIR,	/* a label on the left, the value in mono and a line under it */
	ST_NOTE,	/* a note: what BLEak makes of the adverts */
	ST_HEAD,	/* a small heading over a group, such as NOTES */
	ST_GRAPH,	/* the signal over the last 60 s */
	ST_FIELD,	/* an AD field: where from (ADV, RSP), its type, its name and value */
	ST_HEXHEAD,	/* over a hex dump: what it is, on the right how long and when */
	ST_HEX,		/* a line of a hex dump: offset, bytes, the bytes as text */
	ST_SVC,		/* a GATT service */
	ST_CHAR,	/* a GATT characteristic */
	ST_REC,		/* a recording on the card */
	ST_RECDEV,	/* a device in a recording */
};

static struct drow {
	char label[40], value[64], sub[96];
	int kind, style;
	int x;		/* ST_FIELD: the AD type; ST_CHAR: its index; ST_NOTE: the colour */
} drows[DROWS];
static int n_drows;

static struct drow *drow(int kind, const char *label)
{
	struct drow *r;

	if (n_drows == DROWS)
		return &drows[DROWS - 1];
	r = &drows[n_drows++];
	snprintf(r->label, sizeof(r->label), "%s", label);
	r->value[0] = r->sub[0] = 0;
	r->kind = kind;
	r->style = ST_PAIR;
	r->x = 0;
	return r;
}

static struct drow *srow(int kind, int style, const char *label)
{
	struct drow *r = drow(kind, label);

	r->style = style;
	return r;
}

static const char *ev_name(int t)
{
	static const char *const n[] = { "ADV_IND", "ADV_DIRECT_IND", "ADV_SCAN_IND", "ADV_NONCONN_IND", "SCAN_RSP",
					 "ADV_EXT_IND" };

	return t >= 0 && t <= ADV_EXT ? n[t] : "?";
}

static const char *kind_text(int kind)
{
	switch (kind) {
	case AT_PUBLIC: return "Public: the same every time, can be followed";
	case AT_STATIC: return "Static random: kept until a restart";
	case AT_RPA: return "Private: changes, often within 15 min";
	case AT_NRPA: return "Private: changes, cannot be followed";
	}
	return "Random, of no kind the spec names";
}

static void note(uint32_t c, const char *label, const char *sub)
{
	struct drow *r = srow(WOS_ROW_INFO, ST_NOTE, label);

	snprintf(r->sub, sizeof(r->sub), "%s", sub);
	r->x = (int)c;
}

/* the first thing formats.c reads in its adverts, in a row near the top: its values, the rest below */
static void format_summary(struct dev *d)
{
	for (int rsp = 0; rsp < 2; rsp++) {
		const uint8_t *data = rsp ? d->rsp : d->adv, *v;
		int len = rsp ? d->rsp_len : d->adv_len, at = 0, type, n, k = 0;
		struct fm m;
		struct drow *r;

		while (ble_ad_next(data, len, &at, &type, &v, &n)) {
			if (!fm_ad(d->addr, d->name, type, v, n, &m) || !m.n)
				continue;
			r = drow(WOS_ROW_INFO, m.kind);
			for (int i = 0; i < m.n && k < (int)sizeof(r->value) - 8; i++)
				k += snprintf(r->value + k, sizeof(r->value) - (size_t)k, "%s%s", i ? " · " : "", m.f[i].value);
			snprintf(r->sub, sizeof(r->sub), "%d value%s, each below", m.n, m.n == 1 ? "" : "s");
			return;
		}
	}
}

/* what formats.c reads in its adverts, a heading per kind */
static void format_rows(struct dev *d)
{
	const char *shown[4] = { 0 };
	int n_shown = 0;

	for (int rsp = 0; rsp < 2; rsp++) {
		const uint8_t *data = rsp ? d->rsp : d->adv, *v;
		int len = rsp ? d->rsp_len : d->adv_len, at = 0, type, n, seen;
		struct fm m;
		struct drow *r;
		char h[32];

		while (ble_ad_next(data, len, &at, &type, &v, &n)) {
			if (!fm_ad(d->addr, d->name, type, v, n, &m) || !m.n)
				continue;
			seen = 0;
			for (int i = 0; i < n_shown; i++)
				seen |= shown[i] == m.kind;
			if (!seen) {
				snprintf(h, sizeof(h), "%s", m.kind);
				for (char *p = h; *p; p++)
					*p = (char)(*p >= 'a' && *p <= 'z' ? *p - 32 : *p);
				srow(WOS_ROW_INFO, ST_HEAD, h);
				if (n_shown < 4)
					shown[n_shown++] = m.kind;
			}
			for (int i = 0; i < m.n; i++) {
				r = drow(WOS_ROW_INFO, m.f[i].label);
				snprintf(r->value, sizeof(r->value), "%s", m.f[i].value);
				snprintf(r->sub, sizeof(r->sub), "%s", rsp ? "from its scan response" : "from its advert");
			}
		}
	}
}

/* periodic advertising: its rhythm, and while BLEak follows it its state, what it carries and its BIGInfo */
static int pa_this(const struct dev *d)
{
	return ble_pa.state != PA_OFF && !memcmp(ble_pa.addr, d->addr, 6) && ble_pa.sid == d->sid;
}

static void pa_rows(struct dev *d)
{
	struct drow *r;
	char b[96];
	const uint8_t *v;
	int at = 0, type, n, iv = pa_this(d) ? ble_pa.interval : d->pa_interval;

	if (!d->pa_interval)
		return;
	srow(WOS_ROW_INFO, ST_HEAD, "PERIODIC ADVERTISING");
	r = drow(WOS_ROW_INFO, "Rhythm");
	snprintf(r->value, sizeof(r->value), "every %d.%02d ms", iv * 125 / 100, iv * 125 % 100);
	snprintf(r->sub, sizeof(r->sub), "advertising set %d%s", d->sid,
		 pa_this(d) ? "" : " · ■ › Follow periodic advertising shows what it carries");
	if (!pa_this(d))
		return;
	r = drow(WOS_ROW_INFO, "Following");
	switch (ble_pa.state) {
	case PA_SYNCING:
		snprintf(r->value, sizeof(r->value), "looking for it…");
		snprintf(r->sub, sizeof(r->sub), "the controller waits for an advert that says where the train is");
		return;
	case PA_FAILED:
		snprintf(r->value, sizeof(r->value), "could not follow it");
		snprintf(r->sub, sizeof(r->sub), "%s (0x%02X)", ble_hci_error(ble_pa.status), ble_pa.status);
		return;
	case PA_LOST:
		snprintf(r->value, sizeof(r->value), "lost");
		snprintf(r->sub, sizeof(r->sub), "nothing heard for six of its intervals · %u reports before",
			 (unsigned)ble_pa.reports);
		break;
	default:
		snprintf(r->value, sizeof(r->value), "%u reports · %d dBm", (unsigned)ble_pa.reports, ble_pa.rssi);
		snprintf(r->sub, sizeof(r->sub), "%u change%s in its data%s", (unsigned)ble_pa.changes,
			 ble_pa.changes == 1 ? "" : "s", ble_pa.cut ? " · the last was cut off" : "");
	}
	r = drow(WOS_ROW_INFO, "Data");
	snprintf(r->value, sizeof(r->value), "%d bytes", ble_pa.len);
	snprintf(r->sub, sizeof(r->sub), "%s", ble_pa.len ? "its AD fields below" : "empty: the train carries no data");
	while (ble_ad_next(ble_pa.data, ble_pa.len, &at, &type, &v, &n)) {
		struct fm m;

		if (fm_ad(d->addr, d->name, type, v, n, &m) && m.n) {
			for (int i = 0; i < m.n; i++) {
				r = drow(WOS_ROW_INFO, m.f[i].label);
				snprintf(r->value, sizeof(r->value), "%s", m.f[i].value);
				snprintf(r->sub, sizeof(r->sub), "%s · periodic", m.kind);
			}
		} else {
			r = drow(WOS_ROW_INFO, ble_ad_name(type));
			ble_ad_decode(type, v, n, b, sizeof(b));
			snprintf(r->value, sizeof(r->value), "%s", b);
			snprintf(r->sub, sizeof(r->sub), "AD 0x%02X · periodic", type);
		}
	}
	if (ble_pa.has_big) {
		const uint8_t *g = ble_pa.big;	/* BIS count, NSE, ISO interval, BN, PTO, IRC, max PDU, SDU interval,
						 * max SDU, PHY, framing, encryption */
		int iso = g[2] | g[3] << 8;

		r = drow(WOS_ROW_INFO, "Broadcast group");
		snprintf(r->value, sizeof(r->value), "%d BIS%s · %d.%02d ms · %s", g[0], g[0] == 1 ? "" : "es",
			 iso * 125 / 100, iso * 125 % 100, g[16] ? "encrypted" : "open");
		snprintf(r->sub, sizeof(r->sub), "BIGInfo: up to %d bytes a frame · %s · %d subevents · PHY %s",
			 g[12] | g[13] << 8, g[15] ? "framed" : "unframed", g[1], g[14] == 2 ? "2M" : g[14] == 3 ?
			 "Coded" : "1M");
	}
}

/* EnOcean: the key, the sensor's last values, the telegrams heard */
static void enocean_rows(struct dev *d)
{
	struct drow *r;
	char t[24], b[96];
	int k = eno_key_of(d->addr), shown = 0, sensor = 0;
	const char *what = eno_device(d->addr);

	if (!(d->notes & NOTE_ENOCEAN))
		return;
	srow(WOS_ROW_INFO, ST_HEAD, "ENOCEAN");
	r = drow(WOS_ROW_INFO, "Device");
	snprintf(r->value, sizeof(r->value), "%s", what ? what : d->tags & TAG_SENSOR ? "sensor" : "pushbutton");
	snprintf(r->sub, sizeof(r->sub), "%stelegrams signed (AES-128 CCM)", what ? "by its address · " : "");
	r = drow(WOS_ROW_INFO, "Key");
	if (k >= 0) {
		time_t at = (time_t)(eno_keys[k].at_us / 1000000);
		struct tm tm;

		localtime_r(&at, &tm);
		strftime(t, sizeof(t), "%d %b %H:%M", &tm);
		snprintf(r->value, sizeof(r->value), "%s %s", eno_keys[k].learned ? "learned" : "typed", t);
		snprintf(r->sub, sizeof(r->sub), "%s · new telegrams are checked",
			 eno_keys[k].learned ? "from its commissioning telegram" : "from its label");
	} else {
		snprintf(r->value, sizeof(r->value), "none");
		snprintf(r->sub, sizeof(r->sub), "%s", d->tags & TAG_SENSOR ?
			 "■ › EnOcean key…, or press its LRN button" :
			 "■ › EnOcean key…, or press one button long, short, long");
	}
	for (int i = eno_n_log - 1; i >= 0 && i >= eno_n_log - ENO_LOG && !sensor; i--) {
		const struct eno_seen *s = &eno_log[i % ENO_LOG];
		struct eno e;

		if (memcmp(s->addr, d->addr, 6) || s->kind != ENO_SENSOR)
			continue;
		sensor = 1;
		eno_seen_parse(s, &e);
		for (int j = 0; j < e.n; j++) {
			const char *nm = eno_field_name(e.f[j].type);

			if (nm)
				r = drow(WOS_ROW_INFO, nm);
			else {
				snprintf(b, sizeof(b), "Type 0x%02X", e.f[j].type);
				r = drow(WOS_ROW_INFO, b);
			}
			eno_field_value(e.f[j].type, e.data + e.f[j].off, e.f[j].len, r->value, sizeof(r->value));
			snprintf(r->sub, sizeof(r->sub), "at %s · #%u", rec_time(s->ms, t, 0), (unsigned)s->seq);
		}
	}
	for (int i = eno_n_log - 1; i >= 0 && i >= eno_n_log - ENO_LOG; i--) {
		const struct eno_seen *s = &eno_log[i % ENO_LOG];
		int q;

		if (memcmp(s->addr, d->addr, 6))
			continue;
		if (!shown++)
			srow(WOS_ROW_INFO, ST_HEAD, "TELEGRAMS, THE NEWEST FIRST");
		if (shown > 12)
			break;
		eno_seen_describe(s, b, sizeof(b));
		r = drow(WOS_ROW_INFO, rec_time(s->ms, t, 1));
		snprintf(r->value, sizeof(r->value), "%s", b);
		q = snprintf(r->sub, sizeof(r->sub), "%s", s->kind == ENO_SWITCH_LEARN || s->kind == ENO_SENSOR_LEARN ?
			     "its key, sent in the clear: kept" : s->auth == ENO_VALID ? "signature valid" :
			     s->auth == ENO_BAD ? "signature does not check out: another key, or changed" :
			     s->auth == ENO_REPLAY ? "valid, but an older counter: sent again later (replayed?)" :
			     "no key: not checked");
		if (s->encrypted)
			q += snprintf(r->sub + q, sizeof(r->sub) - q, " · decrypted");
		if (s->repeats)
			snprintf(r->sub + q, sizeof(r->sub) - q, " · heard %d×", s->repeats + 1);
	}
}

static void overview_rows(struct dev *d)
{
	struct drow *r;
	char a[18], t[16], b[64];
	uint32_t iv = ble_interval(d);
	int der, n_since = 0;

	r = drow(WOS_ROW_INFO, "Address");
	snprintf(r->value, sizeof(r->value), "%s", ble_addr_str(d->addr, a));
	snprintf(r->sub, sizeof(r->sub), "%s", kind_text(d->kind));
	r = drow(WOS_ROW_INFO, "Vendor");
	if (d->has_company) {
		char co[40];

		snprintf(r->value, sizeof(r->value), "%s", ids_short_company(d->company, co, sizeof(co)) ? co :
			 "unknown company");
		snprintf(r->sub, sizeof(r->sub), "0x%04X · from manufacturer data", d->company);
	} else {
		snprintf(r->value, sizeof(r->value), "none");
		snprintf(r->sub, sizeof(r->sub), "no manufacturer data");
	}
	if (d->known >= 0) {
		const struct known *k = &ble_known[(int)d->known];
		time_t at = (time_t)(k->at_us / 1000000);
		struct tm tm;

		localtime_r(&at, &tm);
		strftime(t, sizeof(t), "%d %b %H:%M", &tm);
		r = drow(WOS_ROW_INFO, "Over GATT");
		snprintf(r->value, sizeof(r->value), "%s", k->model[0] ? k->model : k->name);
		snprintf(r->sub, sizeof(r->sub), "%s%s%s%sread %s%s", k->model[0] ? k->name : "",
			 k->model[0] && k->name[0] ? " · " : "", k->maker, k->maker[0] || (k->model[0] && k->name[0]) ?
			 " · " : "", t, k->guess ? " at its earlier address" : ", kept for this address");
	}
	if (d->bond >= 0) {
		const struct bond *bd = &ble_bonds[(int)d->bond];
		time_t at = (time_t)(bd->at_us / 1000000);
		struct tm tm;

		localtime_r(&at, &tm);
		strftime(t, sizeof(t), "%d %b %H:%M", &tm);
		r = drow(WOS_ROW_INFO, "Paired");
		snprintf(r->value, sizeof(r->value), "%s%s", bd->sc ? "LE Secure Connections" : "legacy",
			 bd->authenticated ? " · MITM" : "");
		snprintf(r->sub, sizeof(r->sub), "since %s%s", t,
			 bd->has_irk ? " · its private addresses resolve (IRK)" : "");
	}
	if (d->has_prev) {
		r = drow(WOS_ROW_INFO, "Earlier address");
		snprintf(r->value, sizeof(r->value), "%s", ble_addr_str(d->prev, a));
		snprintf(r->sub, sizeof(r->sub), "until %s · a guess: the same adverts, rhythm and signal",
			 rec_time(d->prev_last_ms, t, 0));
	}
	if (d->has_next) {
		int there = ble_find(d->next, 1, 0, now) != 0;

		r = drow(there ? WOS_ROW_OPEN : WOS_ROW_INFO, "Now at");
		snprintf(r->value, sizeof(r->value), "%s", ble_addr_str(d->next, a));
		snprintf(r->sub, sizeof(r->sub), "its address changed (a guess)%s",
			 there ? " · Enter opens it" : ", and that one is gone too");
	}
	r = drow(WOS_ROW_INFO, "Kind");
	ble_show_name(d, b, sizeof(b), &der);
	snprintf(r->value, sizeof(r->value), "%s", kind_word(d));
	{
		char ap[32] = "";

		if (d->has_appearance)
			snprintf(ap, sizeof(ap), " · Appearance 0x%04X", d->appearance);
		snprintf(r->sub, sizeof(r->sub), "%s%s%s", d->known >= 0 && ble_known[(int)d->known].guess ?
			 "named over GATT at its earlier address" : der ? b : d->name[0] ? "named by itself" :
			 "named over GATT", d->tags & TAG_CONN ? " · connectable" : " · not connectable", ap);
	}
	format_summary(d);
	r = drow(WOS_ROW_INFO, "Advert");
	snprintf(r->value, sizeof(r->value), "%s%s · %s", ev_name(d->adv_type), d->rsp_len ? " + SCAN_RSP" : "",
		 d->phy == 3 ? "Coded" : "1M");
	if (iv)
		snprintf(r->sub, sizeof(r->sub), "%u adverts · about every %u.%u s", (unsigned)d->n_adv, (unsigned)(iv / 1000),
			 (unsigned)(iv % 1000 / 100));
	else
		snprintf(r->sub, sizeof(r->sub), "%u adverts", (unsigned)d->n_adv);
	if (d->has_tx) {
		r = drow(WOS_ROW_INFO, "TX power");
		snprintf(r->value, sizeof(r->value), "%d dBm", d->tx);
		snprintf(r->sub, sizeof(r->sub), "path loss about %d dB", d->tx - d->rssi);
	}
	for (int i = 0; i < ble_n_devs; i++)
		n_since += ble_devs[i].first_ms > d->first_ms;
	r = drow(WOS_ROW_INFO, "Seen");
	snprintf(r->value, sizeof(r->value), "%s → %s", rec_time(d->first_ms, t, 0),
		 now - d->last_ms < 2000 ? "now" : rec_time(d->last_ms, a, 0));
	snprintf(r->sub, sizeof(r->sub), "seen for %u min · %d new device%s appeared since",
		 (unsigned)((now - d->first_ms) / 60000), n_since, n_since == 1 ? "" : "s");
	r = srow(WOS_ROW_INFO, ST_GRAPH, "Signal · last 60 s");
	{
		int lo = 0, hi = -128, cnt = 0, k = 0;
		uint32_t sec = now / 1000;

		for (int s = 0; s < BLE_HIST; s++) {
			uint32_t at = sec - (uint32_t)(BLE_HIST - 1 - s);
			int v = at > d->hist_sec || d->hist_sec - at >= BLE_HIST ? -128 : d->hist[at % BLE_HIST];

			if (v > -128) {
				hi = v > hi ? v : hi;
				lo = cnt++ ? (v < lo ? v : lo) : v;
			}
		}
		snprintf(r->value, sizeof(r->value), "%d dBm · peak %d", d->rssi, d->rssi_max);
		if (cnt)
			k = snprintf(r->sub, sizeof(r->sub), "heard in %d of 60 s · %d to %d dBm · the line is -70", cnt, lo,
				     hi);
		else
			k = snprintf(r->sub, sizeof(r->sub), "not heard in the last 60 s");
		(void)k;
	}
	if (d->watch >= 0 && d->watch < n_watches) {
		r = drow(WOS_ROW_INFO, "Watched as");
		snprintf(r->value, sizeof(r->value), "%s", watches[(int)d->watch].name);
	}
	format_rows(d);
	pa_rows(d);
	enocean_rows(d);
	/* notes: facts from the adverts */
	srow(WOS_ROW_INFO, ST_HEAD, "NOTES");
	if (d->tags & TAG_CONN)
		note(WB_COLOR_YELLOW, "Connectable", "▲ connects and lists its GATT services.");
	if (d->kind == AT_PUBLIC || d->kind == AT_STATIC)
		note(WB_COLOR_YELLOW, "Fixed address", "The address does not change: it can be followed.");
	if (d->notes & NOTE_FASTPAIR)
		note(WB_COLOR_PLACEHOLDER, "Google Fast Pair", "Advertises 0xFE2C.");
	if (d->notes & NOTE_SWIFTPAIR)
		note(WB_COLOR_PLACEHOLDER, "Microsoft Swift Pair", "Manufacturer data 0x0006 with beacon 0x03.");
	if (d->notes & NOTE_AURACAST)
		note(WB_COLOR_PLACEHOLDER, "Auracast broadcast", "Broadcast Audio Announcement 0x1852.");
	if (d->notes & NOTE_MATTER)
		note(WB_COLOR_PLACEHOLDER, "Matter", "Commissionable: service data 0xFFF6.");
	if (d->notes & NOTE_IBEACON)
		note(WB_COLOR_PLACEHOLDER, "iBeacon", "Data shows its UUID, major and minor.");
	if (d->notes & NOTE_FINDMY)
		note(WB_COLOR_YELLOW, "Apple Find My", "Offline finding (type 0x12): a tracker or a lost device.");
	if (d->notes & NOTE_EDDYSTONE)
		note(WB_COLOR_PLACEHOLDER, "Eddystone", "Google's beacon format (0xFEAA).");
	if (n_drows && drows[n_drows - 1].style == ST_HEAD)
		n_drows--;		/* no notes: no heading */
}

static void data_rows(struct dev *d)
{
	for (int rsp = 0; rsp < 2; rsp++) {
		const uint8_t *data = rsp ? d->rsp : d->adv, *v;
		int len = rsp ? d->rsp_len : d->adv_len, at = 0, type, n;

		while (ble_ad_next(data, len, &at, &type, &v, &n)) {
			struct drow *r = srow(WOS_ROW_PLAIN, ST_FIELD, ble_ad_name(type));

			snprintf(r->value, sizeof(r->value), "%s 0x%02X", rsp ? "RSP" : "ADV", type);
			ble_ad_addr = d->addr;
			ble_ad_devname = d->name;
			ble_ad_decode(type, v, n, r->sub, sizeof(r->sub));
			ble_ad_addr = 0;
			ble_ad_devname = 0;
			r->x = (rsp << 16) | (at - n - 2) << 8 | type;	/* where it starts, for its bytes */
		}
	}
	if (!n_drows)
		drow(WOS_ROW_INFO, "No AD fields");
}

static void hex_rows(const char *what, const uint8_t *p, int len, uint32_t ms)
{
	struct drow *r = srow(WOS_ROW_INFO, ST_HEXHEAD, what);
	char t[16];

	snprintf(r->value, sizeof(r->value), "%d bytes · %s", len, rec_time(ms, t, 1));
	for (int off = 0; off < len; off += 12) {
		int k = 0, m = len - off < 12 ? len - off : 12;

		r = srow(WOS_ROW_INFO, ST_HEX, "");
		snprintf(r->label, sizeof(r->label), "%04x", off);
		for (int i = 0; i < m; i++)
			k += snprintf(r->value + k, sizeof(r->value) - k, i ? " %02X" : "%02X", p[off + i]);
		for (int i = 0; i < m; i++)
			r->sub[i] = p[off + i] >= 0x20 && p[off + i] < 0x7f ? (char)p[off + i] : '.';
		r->sub[m] = 0;
	}
}

static void raw_rows(struct dev *d)
{
	char t[16];
	struct drow *r;

	if (d->adv_len)
		hex_rows(ev_name(d->adv_type), d->adv, d->adv_len, d->adv_ms);
	if (d->rsp_len)
		hex_rows("SCAN_RSP", d->rsp, d->rsp_len, d->rsp_ms);
	r = drow(WOS_ROW_INFO, "HCI event");
	snprintf(r->value, sizeof(r->value), d->ext ? "LE Extended Advertising Report" : "LE Advertising Report");
	snprintf(r->sub, sizeof(r->sub), "PHY %s · RSSI %d dBm advert, %d dBm response", d->phy == 3 ? "Coded" : "1M",
		 d->rssi_adv, d->rssi_rsp);
	r = drow(WOS_ROW_INFO, "Changes");
	if (d->changes)
		snprintf(r->value, sizeof(r->value), "%u, the last at %s", (unsigned)d->changes, rec_time(d->changed_ms, t, 0));
	else
		snprintf(r->value, sizeof(r->value), "unchanged for %u min", (unsigned)((now - d->first_ms) / 60000));
	snprintf(r->sub, sizeof(r->sub), "the last %d different payloads, while this screen is open", BLE_PAYLOADS);
	if (ble_watching_payloads == d && ble_n_payloads)
		srow(WOS_ROW_INFO, ST_HEAD, "PAYLOADS SEEN, THE NEWEST FIRST");
	if (ble_watching_payloads == d)
		for (int i = ble_n_payloads - 1, k = 0; i >= 0 && k < BLE_PAYLOADS; i--, k++) {
			const struct payload *p = &ble_payloads[i % BLE_PAYLOADS];
			int m = p->len < 12 ? p->len : 12, q = 0;

			r = srow(WOS_ROW_INFO, ST_HEX, "");
			snprintf(r->label, sizeof(r->label), "%s %s", rec_time(p->ms, t, 1), p->rsp ? "RSP" : "ADV");
			for (int j = 0; j < m; j++)
				q += snprintf(r->sub + q, sizeof(r->sub) - q, j ? " %02X" : "%02X", p->data[j]);
			snprintf(r->value, sizeof(r->value), "%d bytes", p->len);
		}
}

static void dev_update(wos_screen *s);

/* Enter on Overview's "Now at": the device at its new address */
static void dev_choose(int i)
{
	struct dev *d = cur_dev(), *to;

	dev_update(&dev_s);		/* the rows as shown: another screen may have used the table since */
	if (!d || dev_tab || i < 0 || i >= n_drows || strcmp(drows[i].label, "Now at") || !d->has_next)
		return;
	to = ble_find(d->next, 1, 0, now);
	if (to)
		show_device(to);
}

static void dev_row(int i, wos_row *r)
{
	if (i < 0 || i >= n_drows)
		return;
	r->label = drows[i].label;
	r->value = drows[i].value;
	r->sub = drows[i].sub;
	r->kind = drows[i].kind;
}

static int dev_adjust(int i, int step)
{
	(void)i;
	dev_tab = (dev_tab + step + 3) % 3;
	dev_s.focus = 0;
	dev_top = 0;
	return 1;
}

static void dev_connect(int arg);
static void dev_hunt(int arg);
static void dev_watch(int arg) { (void)arg; if (cur_dev()) watch_dialog(cur_dev()); }
static void dev_save(int arg) { (void)arg; if (cur_dev()) save_adverts(cur_dev()); }

static void dev_json(int arg)
{
	char b[WOS_LOG_LEN * 3];
	struct dev *d = cur_dev();

	(void)arg;
	if (!d)
		return;
	rec_device_json(d, b, sizeof(b));
	fprintf(stderr, "%s\n", b);	/* whole in the app's log file */
	for (int i = 0; b[i]; i += WOS_LOG_LEN - 1) {	/* and in pieces on the log screen */
		char part[WOS_LOG_LEN];

		snprintf(part, sizeof(part), "%s", b + i);
		wos_log(part);
	}
	wos_message("Written to the log (○)");
}

static void dev_packets(int i)
{
	char a[18];

	(void)i;
	open_packets(0, 0, ble_addr_str(dev_addr, a));
}

static void dev_unwatch(int i)
{
	struct dev *d = cur_dev();
	char b[64];

	(void)i;
	if (!d || d->watch < 0)
		return;
	snprintf(b, sizeof(b), "Not watching %s any more", watches[(int)d->watch].name);
	watch_remove(d->watch);
	if (watch_path())
		watch_save(watch_path());
	wos_message(b);
}

static wos_action dev_menu[10];

static uint8_t eno_addr[6];

static const char *eno_key_done(const char *text)
{
	uint8_t key[16], a[6];
	char ab[18], line[96];
	int has;

	if (!eno_parse_key(text, key, a, &has))
		return "32 hex digits, or the whole code from the label (30S…+Z…)";
	if (has && memcmp(a, eno_addr, 6))
		return "That code is another device's: its address differs";
	eno_key_set(eno_addr, key, 0, rec_wall_us(now));
	eno_save();
	snprintf(line, sizeof(line), "EnOcean key of %s typed in", ble_addr_str(eno_addr, ab));
	log_line(line);
	wos_message("EnOcean key kept");
	return 0;
}

static void dev_eno_key(int arg)
{
	struct dev *d = cur_dev();

	(void)arg;
	if (!d)
		return;
	memcpy(eno_addr, d->addr, 6);
	wos_ask_text_as("EnOcean key", "From the device's label: 32 hex digits, or the whole code beside its QR code "
			"(30S…+Z…). BLEak checks its telegrams with it from now on.", "", "keep", eno_key_done);
}

static void dev_pa(int arg)
{
	struct dev *d = cur_dev();

	(void)arg;
	if (!d)
		return;
	if (pa_this(d)) {
		ble_pa_stop();
		wos_message("No longer following its periodic advertising");
	} else if (!ble_pa_follow(d)) {
		wos_message("Only while scanning: ▲ on the list starts it");
	}
}

static void build_dev_menu(const struct dev *d)
{
	int n = 0;

	if (d && d->watch >= 0) {
		dev_menu[n++] = (wos_action){ 1, "Rename the watch…", 0, dev_watch };
		dev_menu[n++] = (wos_action){ 1, "Stop watching", 0, dev_unwatch };
	} else {
		dev_menu[n++] = (wos_action){ 1, "Watch this device…", 0, dev_watch };
	}
	if (d && d->notes & NOTE_ENOCEAN)
		dev_menu[n++] = (wos_action){ 1, "EnOcean key…", 0, dev_eno_key };
	if (d && d->pa_interval)
		dev_menu[n++] = (wos_action){ 1, pa_this(d) ? "Stop following periodic advertising" :
					      "Follow periodic advertising", 0, dev_pa };
	dev_menu[n++] = (wos_action){ 1, "Packets of this device", 0, dev_packets };
	dev_menu[n++] = (wos_action){ 1, "Save adverts", 0, dev_save };
	dev_menu[n++] = (wos_action){ 1, "Write as JSON to the log", 0, dev_json };
	dev_menu[n] = (wos_action){ 0 };
}
static const wos_action dev_keys_conn[] = {
	{ WOS_KEY_MAIN, "connect", "Connect and list its GATT services", dev_connect },
	{ WOS_KEY_SECOND, "hunt", "Hunt this device", dev_hunt },
	{ WOS_KEY_LEFTRIGHT, "tab", "Overview, Data (the AD fields) and Raw (the bytes)" },
	{ 0 }
};
static const wos_action dev_keys[] = {
	{ WOS_KEY_SECOND, "hunt", "Hunt this device", dev_hunt },
	{ WOS_KEY_LEFTRIGHT, "tab", "Overview, Data (the AD fields) and Raw (the bytes)" },
	{ 0 }
};

static void dev_update(wos_screen *s)
{
	static char title[48], right[40];
	struct dev *d = cur_dev();
	int der;

	if (ble.state == BLE_CONNECTED && wos_top() == &dev_s && !s->busy) {
		char b[80];

		ble_disconnect();	/* back from GATT: Esc there ends the connection */
		snprintf(b, sizeof(b), "Disconnected from %s · scanning again", d ? ble_show_name(d, title, sizeof(title), &der) :
			 "the device");
		wos_message(b);
	}
	n_drows = 0;
	build_dev_menu(d);
	if (!d) {
		struct drow *r = drow(WOS_ROW_INFO, "No longer in the list");

		snprintf(r->sub, sizeof(r->sub), "Not heard for a while (Settings › Forget devices after). Esc goes back.");
		s->n = n_drows;
		return;
	}
	ble_watching_payloads = d;
	s->title = ble_show_name(d, title, sizeof(title), &der);
	snprintf(right, sizeof(right), "%s · %d/3", tab_names[dev_tab], dev_tab + 1);
	s->title_right = right;
	if (dev_tab == 0)
		overview_rows(d);
	else if (dev_tab == 1)
		data_rows(d);
	else
		raw_rows(d);
	s->n = n_drows;
	s->actions = d->tags & TAG_CONN ? dev_keys_conn : dev_keys;
	s->choose = 0;			/* Enter only where a row opens something: "Now at" */
	for (int i = 0; i < n_drows; i++)
		if (drows[i].kind == WOS_ROW_OPEN)
			s->choose = dev_choose;
}

/* ---- drawing the detail screens --------------------------------------------------------- */

static int drow_h(const struct drow *r)
{
	switch (r->style) {
	case ST_PAIR: return r->sub[0] ? 56 : 38;
	case ST_NOTE: return 30;
	case ST_HEAD: return 34;
	case ST_GRAPH: return 104;
	case ST_FIELD: return 64;
	case ST_HEXHEAD: return 30;
	case ST_HEX: return 24;
	case ST_SVC: return 44;
	case ST_CHAR: return 56;
	case ST_REC: return 64;
	case ST_RECDEV: return 64;
	}
	return 38;
}

static void graph_60s(int x, int y, int w, int h, const struct dev *d)
{
	uint32_t sec = now / 1000;
	int px = -1, py = 0;

	for (int k = 0; k < w - 34; k += 6)	/* the dashed line at -70, labelled */
		fill(x + k, y + h * 30 / 70, 3, 1, 0x30303C);
	text(&f_mono13, x + w - 30, text_top(&f_mono13, y + h * 30 / 70), "-70", WB_COLOR_TEXT_LOW, 0);
	for (int s = 0; s < BLE_HIST; s++) {
		uint32_t at = sec - (uint32_t)(BLE_HIST - 1 - s);
		int v = at > d->hist_sec || d->hist_sec - at >= BLE_HIST ? -128 : d->hist[at % BLE_HIST];
		int cx = x + s * (w - 1) / (BLE_HIST - 1), cy;

		if (v <= -128) {
			px = -1;
			continue;
		}
		v = v < -100 ? -100 : v > -30 ? -30 : v;
		cy = y + (-30 - v) * (h - 2) / 70;
		if (px >= 0) {			/* a line from the last second: steps of 1 px */
			int n = cx - px > (cy > py ? cy - py : py - cy) ? cx - px : (cy > py ? cy - py : py - cy);

			for (int i = 0; i <= n; i++)
				fill(px + (cx - px) * i / (n ? n : 1), py + (cy - py) * i / (n ? n : 1), 2, 2, WB_COLOR_CYAN);
		} else {
			fill(cx, cy, 2, 2, WB_COLOR_CYAN);
		}
		px = cx;
		py = cy;
	}
}

/* one row of a detail screen, at y, w wide from x */
static void drow_paint(const struct drow *r, int x, int y, int w, int on, const struct dev *d)
{
	char buf[128];
	int h = drow_h(r);

	switch (r->style) {
	case ST_PAIR:
		text(&f_ui16, x + 16, y + 9, r->label, WB_COLOR_PLACEHOLDER, 0);
		text(&f_mono14, x + 16 + 132 + 12, y + 9, wb_fit(&f_mono14, r->value, w - 176, buf, sizeof(buf)),
		     WB_COLOR_TEXT_HI, 0);
		if (r->sub[0] && (strstr(r->sub, "\xe2\x96") || strstr(r->sub, "\xe2\x9c")))
			text_k(&f_ui16, x + 16 + 132 + 12, y + 31, r->sub, WB_COLOR_PLACEHOLDER);
		else if (r->sub[0])
			text(&f_ui16, x + 16 + 132 + 12, y + 31, wb_fit(&f_ui16, r->sub, w - 176, buf, sizeof(buf)),
			     WB_COLOR_PLACEHOLDER, 0);
		fill(x + 1, y + h - 1, w - 2, 1, 0x1C1C28);
		break;
	case ST_HEAD:
		text(&f_mono13, x + 16, y + 14, r->label, WB_COLOR_PLACEHOLDER, 24);
		if (r->value[0])
			text(&f_mono13, x + w - 16 - text_w(&f_mono13, r->value, 24), y + 14, r->value, WB_COLOR_PLACEHOLDER, 24);
		break;
	case ST_NOTE:
		box(x + 18, y + 9, 10, 10, 5, 0, 0, (uint32_t)r->x, 2, 0);
		snprintf(buf, sizeof(buf), "%s. %s", r->label, r->sub);
		text_k(&f_ui16, x + 38, y + 5, buf, WB_COLOR_TEXT_MID);
		break;
	case ST_GRAPH:
		text(&f_ui16, x + 16, y + 10, r->label, WB_COLOR_PLACEHOLDER, 0);
		text(&f_mono14, x + w - 16 - text_w(&f_mono14, r->value, 0), y + 10, r->value, WB_COLOR_TEXT_HI, 0);
		if (d)
			graph_60s(x + 16, y + 34, w - 32, 64, d);
		break;
	case ST_FIELD: {
		int rsp = r->x >> 16 & 1, cy = y + h / 2;
		uint32_t fc = rsp ? WB_COLOR_CYAN : WB_COLOR_TEXT_MID;

		if (on)
			box(x, y, w, h, WB_SQUARE, WB_COLOR_CYAN, 56, WB_COLOR_CYAN, 2, &GLOW_FOCUS);
		tag_chip(x + 14, cy - 9, rsp ? "RSP" : "ADV", fc);
		snprintf(buf, sizeof(buf), "0x%02X", r->x & 255);
		text(&f_mono14, x + 14 + 54, text_top(&f_mono14, cy), buf, on ? WB_COLOR_CYAN : WB_COLOR_TEXT_MID, 0);
		text(&f_ui18, x + 14 + 54 + 66, y + 10, wb_fit(&f_ui18, r->label, w - 150, buf, sizeof(buf)), WB_COLOR_TEXT_HI, 0);
		text(&f_mono14, x + 14 + 54 + 66, y + 36, wb_fit(&f_mono14, r->sub, w - 150, buf, sizeof(buf)), WB_COLOR_TEXT_MID, 0);
		break;
	}
	case ST_HEXHEAD:
		text(&f_mono13, x + 18, y + 10, r->label, WB_COLOR_CYAN, 24);
		text(&f_mono13, x + w - 18 - text_w(&f_mono13, r->value, 24), y + 10, r->value, WB_COLOR_PLACEHOLDER, 24);
		break;
	case ST_HEX:
		text(&f_mono14, x + 18, y + 3, r->label, WB_COLOR_TEXT_LOW, 0);
		if (!r->label[4]) {		/* offset, bytes, the bytes as text */
			text(&f_mono14, x + 18 + 52, y + 3, r->value, WB_COLOR_TEXT_HI, 0);
			text(&f_mono14, x + 18 + 52 + 380, y + 3, r->sub, WB_COLOR_PLACEHOLDER, 0);
		} else if (!r->sub[0]) {	/* a notification: when, its value */
			text(&f_mono14, x + 18 + 170, y + 3, wb_fit(&f_mono14, r->value, w - 18 - 170 - 18, buf, sizeof(buf)),
			     WB_COLOR_TEXT_HI, 0);
		} else {			/* a payload kept: when, its bytes, how long */
			int vw = text_w(&f_mono14, r->value, 0);

			text(&f_mono14, x + 18 + 170, y + 3, wb_fit(&f_mono14, r->sub, w - 18 - 170 - vw - 34, buf, sizeof(buf)),
			     WB_COLOR_TEXT_HI, 0);
			text(&f_mono14, x + w - 18 - vw, y + 3, r->value, WB_COLOR_PLACEHOLDER, 0);
		}
		break;
	case ST_SVC: {
		int e = text(&f_ui18b, x + 14, y + 14, r->label, WB_COLOR_TEXT_HI, 0);

		text(&f_mono13, e + 12, y + 17, r->value, WB_COLOR_PLACEHOLDER, 0);
		break;
	}
	case ST_CHAR: {
		const struct gchar *c = &gatt.ch[r->x];
		static const struct { int bit; const char *w; } pr[] = {
			{ P_READ, "R" }, { P_WRITE, "W" }, { P_WNR, "WnR" }, { P_NOTIFY, "N" }, { P_INDICATE, "I" }
		};
		int vx = x + w - 14 - 170, px = vx - 130, cy = y + h / 2;
		uint32_t vc = c->sec == SEC_AUTH ? WB_COLOR_YELLOW : c->sec == SEC_ERROR ? WB_COLOR_ERROR :
			      !c->has_val && c->sec == SEC_OPEN ? WB_COLOR_OK : WB_COLOR_TEXT_HI;

		if (on)
			box(x, y, w, h, WB_SQUARE, WB_COLOR_CYAN, 56, WB_COLOR_CYAN, 2, &GLOW_FOCUS);
		text(&f_ui18, x + 34, y + 8, wb_fit(&f_ui18, r->label, px - x - 44, buf, sizeof(buf)), WB_COLOR_TEXT_HI, 0);
		text(&f_mono13, x + 34, y + 33, wb_fit(&f_mono13, r->sub, px - x - 44, buf, sizeof(buf)), WB_COLOR_PLACEHOLDER, 0);
		for (int i = 0; i < 5; i++)
			if (c->props & pr[i].bit)
				px += tag_chip(px, cy - 9, pr[i].w, WB_COLOR_TEXT_MID) + 4;
		{
			const char *v = wb_fit(&f_mono14, r->value, 170, buf, sizeof(buf));

			text(&f_mono14, vx + 170 - text_w(&f_mono14, v, 0), text_top(&f_mono14, cy), v, vc, 0);
		}
		break;
	}
	case ST_REC:
	case ST_RECDEV: {
		const char *tag = r->style == ST_RECDEV ? tags_word(r->x & 0xFFFF) : 0;
		int vw = text_w(&f_mono14, r->value, 0), e;

		if (on)
			box(x, y, w, h, WB_SQUARE, WB_COLOR_CYAN, 56, WB_COLOR_CYAN, 2, &GLOW_FOCUS);
		kind_icon(r->style == ST_REC ? K_DEVICE : r->x & TAG_TRACKER ? K_TRACKER : r->x & TAG_BEACON ? K_BEACON :
			  r->x & TAG_SENSOR ? K_SENSOR : K_DEVICE, x + 12, y + h / 2 - 11, on ? WB_COLOR_CYAN : WB_COLOR_TEXT_MID);
		e = text(&f_ui20, x + 48, y + 9, wb_fit(&f_ui20, r->label, w - 48 - vw - 120, buf, sizeof(buf)),
			 r->style == ST_RECDEV && r->x & 0x10000 ? WB_COLOR_TEXT_MID : WB_COLOR_TEXT_HI, 0);	/* a guess */
		if (tag)
			tag_chip(e + 8, y + 12, tag, tag_colour(r->x));
		text(&f_mono13, x + 48, y + 38, wb_fit(&f_mono13, r->sub, w - 48 - 16, buf, sizeof(buf)), WB_COLOR_PLACEHOLDER, 0);
		text(&f_mono14, x + w - 16 - vw, y + 12, r->value, WB_COLOR_TEXT_MID, 0);
		break;
	}
	default:
		break;
	}
}

/*
 * The rows of a detail screen in the panel from y to y + h. With rows that
 * take the focus the focus stays in view; with none, ↑ ↓ scroll: the focus
 * is the first row in view.
 */
static void sheet_paint(wos_screen *s, const struct drow *rows, int n, int x, int y, int w, int h, int *top,
			const struct dev *d)
{
	int focusable = 0, last_top = n - 1, used = 0, total = 0, before = 0;

	for (int i = 0; i < n; i++) {
		focusable |= rows[i].kind != WOS_ROW_INFO;
		total += drow_h(&rows[i]);
	}
	for (int i = n - 1; i >= 0 && used + drow_h(&rows[i]) <= h; i--) {
		used += drow_h(&rows[i]);
		last_top = i;
	}
	if (!focusable) {
		if (s->focus > last_top)
			s->focus = last_top;	/* no further down than the end */
		*top = s->focus;
	} else {
		if (s->focus < *top)
			*top = s->focus;
		for (;;) {
			int sum = 0;

			for (int i = *top; i <= s->focus && i < n; i++)
				sum += drow_h(&rows[i]);
			if (sum <= h || *top >= s->focus)
				break;
			(*top)++;
		}
		if (*top > last_top)
			*top = last_top;
	}
	if (*top < 0)
		*top = 0;
	clip_rows(y, y + h);
	for (int i = 0; i < *top; i++)
		before += drow_h(&rows[i]);
	for (int i = *top, ry = y; i < n && ry + drow_h(&rows[i]) <= y + h; i++) {	/* whole rows only */
		drow_paint(&rows[i], x, ry, w, focusable && i == s->focus, d);
		ry += drow_h(&rows[i]);
	}
	clip_end();
	if (total > h)
		scrollbar(x + w + 9, y, h, total, h, before);
}

/* the tabs at the header's right, the chosen one filled */
static void tab_chips(const char *const *names, int n, int on)
{
	int right = W - PANEL_X;

	for (int i = n - 1; i >= 0; i--) {
		int w = text_w(&f_mono13, names[i], 16) + 24, x = right - w;

		if (i == on)
			box(x, 104, w, 30, 2, WB_COLOR_CYAN, 255, WB_COLOR_CYAN, 1, 0);
		else
			box(x, 104, w, 30, 2, WB_COLOR_VOID, 217, mix(0xFFFFFF, WB_COLOR_VOID, 56), 1, 0);
		text(&f_mono13, x + 12, text_top(&f_mono13, 119), names[i], i == on ? WB_COLOR_VOID : WB_COLOR_TEXT_HI, 16);
		right = x - 8;
	}
}

static int char_top, gatt_top;

/* Data: under its fields, the focused one's bytes */
static void field_bytes(const struct dev *d, const struct drow *r, int x, int y, int w)
{
	const uint8_t *p = r->x >> 16 ? d->rsp : d->adv;
	int plen = r->x >> 16 ? d->rsp_len : d->adv_len, at = r->x >> 8 & 255, n = at < plen ? p[at] + 1 : 0, cx;
	char b[8], head[48];

	if (n <= 0 || at + n > plen)
		return;
	box(x, y, w, 94, WB_SQUARE, WB_COLOR_SURFACE1, 255, WB_COLOR_LINE, 1, 0);
	snprintf(head, sizeof(head), "0x%02X · %d BYTES", r->x & 255, n);
	text(&f_mono13, x + 12, y + 10, head, WB_COLOR_PLACEHOLDER, 24);
	cx = x + 12;
	for (int i = 0; i < n && i < 24; i++) {
		snprintf(b, sizeof(b), "%02X", p[at + i]);
		cx = text(&f_mono14, cx, y + 34, b, i < 2 ? WB_COLOR_PLACEHOLDER :
			  ((r->x & 255) == 0xFF || (r->x & 255) == 0x16) && i < 4 ? WB_COLOR_CYAN : WB_COLOR_TEXT_HI, 0) + 8;
		if (cx > x + w - 40) {
			text(&f_mono14, cx, y + 34, "…", WB_COLOR_PLACEHOLDER, 0);
			break;
		}
	}
	{
		int t = r->x & 255;
		char why[96];

		if (t == 0xFF && n >= 4)
			snprintf(why, sizeof(why), "Length, type, company ID 0x%04X (little-endian), then %d bytes of its own.",
				 p[at + 2] | p[at + 3] << 8, n - 4);
		else if (t == 0x16 && n >= 4)
			snprintf(why, sizeof(why), "Length, type, service UUID 0x%04X (little-endian), then its data.",
				 p[at + 2] | p[at + 3] << 8);
		else if (t == 0x08 || t == 0x09)
			snprintf(why, sizeof(why), "Length, type, then the name in UTF-8.");
		else if (t == 0x01)
			snprintf(why, sizeof(why), "Length, type, then the flags: discoverable, and whether BR/EDR is there.");
		else if (t == 0x02 || t == 0x03 || t == 0x06 || t == 0x07)
			snprintf(why, sizeof(why), "Length, type, then service UUIDs, each little-endian.");
		else
			snprintf(why, sizeof(why), "Length, type, then the field's data.");
		text(&f_ui16, x + 12, y + 62, why, WB_COLOR_PLACEHOLDER, 0);
	}
}

static void dev_paint(int x0, int y0, int w0, int h0)
{
	struct dev *d = cur_dev();
	int x = PANEL_X, y = PANEL_Y, w = PANEL_W, h = PANEL_H;

	(void)x0, (void)y0, (void)w0, (void)h0;
	tab_chips(tab_names, 3, dev_tab);
	panel(x, y, w, h);
	if (dev_tab == 1 && n_drows && drows[0].style == ST_FIELD) {
		int head = 30, detail = 94 + 12;

		text(&f_mono13, x + 18, text_top(&f_mono13, y + 15), "FROM   TYPE   FIELD · DECODED", WB_COLOR_PLACEHOLDER, 24);
		{
			char b[32];

			snprintf(b, sizeof(b), "%d FIELDS · %d BYTES", n_drows, d ? d->adv_len + d->rsp_len : 0);
			text(&f_mono13, x + w - 18 - text_w(&f_mono13, b, 24), text_top(&f_mono13, y + 15), b,
			     WB_COLOR_PLACEHOLDER, 24);
		}
		fill(x + 1, y + head, w - 2, 1, LINE_FAINT);
		sheet_paint(&dev_s, drows, n_drows, x + 6, y + head + 4, w - 12, h - head - 8 - detail, &dev_top, d);
		if (d && dev_s.focus >= 0 && dev_s.focus < n_drows)
			field_bytes(d, &drows[dev_s.focus], x + 20, y + h - detail, w - 40);
		return;
	}
	sheet_paint(&dev_s, drows, n_drows, x, y + 6, w, h - 12, &dev_top, d);
}

static void gatt_rows(void);

/* the link's state at the top right: connected, encrypted, authenticated, or what runs */
static void link_chip(void)
{
	if (pair.state == PAIR_RUNNING || pair.state == PAIR_KEYS)
		state_chip(W - PANEL_X, "PAIRING", WB_COLOR_PINK, 1);
	else if (gatt.busy)
		state_chip(W - PANEL_X, "READING", WB_COLOR_PINK, 1);
	else if (gatt.authenticated)
		state_chip(W - PANEL_X, "AUTHENTICATED", WB_COLOR_OK, 0);
	else if (gatt.encrypted)
		state_chip(W - PANEL_X, "ENCRYPTED", WB_COLOR_CYAN, 0);
	else
		state_chip(W - PANEL_X, "CONNECTED", WB_COLOR_PINK, 1);
}

static void gatt_paint(int x0, int y0, int w0, int h0)
{
	int x = PANEL_X, y = PANEL_Y, w = PANEL_W, h = PANEL_H, head = 30;

	(void)x0, (void)y0, (void)w0, (void)h0;
	link_chip();
	panel(x, y, w, h);
	text(&f_mono13, x + 18, text_top(&f_mono13, y + 15), "SERVICE › CHARACTERISTIC", WB_COLOR_PLACEHOLDER, 24);
	text(&f_mono13, x + w - 20 - 170 - 130, text_top(&f_mono13, y + 15), "PROPERTIES", WB_COLOR_PLACEHOLDER, 24);
	text(&f_mono13, x + w - 20 - text_w(&f_mono13, "VALUE", 24), text_top(&f_mono13, y + 15), "VALUE",
	     WB_COLOR_PLACEHOLDER, 24);
	fill(x + 1, y + head, w - 2, 1, LINE_FAINT);
	gatt_rows();
	sheet_paint(&gatt_s, drows, n_drows, x + 6, y + head + 4, w - 12, h - head - 8, &gatt_top, 0);
}

static void char_paint(int x0, int y0, int w0, int h0)
{
	int x = PANEL_X, y = PANEL_Y, w = PANEL_W, h = PANEL_H;

	(void)x0, (void)y0, (void)w0, (void)h0;
	if (ble.state == BLE_CONNECTED)
		link_chip();
	panel(x, y, w, h);
	sheet_paint(&char_s, drows, n_drows, x, y + 6, w, h - 12, &char_top, 0);
}

/* ---- connecting ---------------------------------------------------------------------- */

static int conn_wanted;		/* the device screen waits for a connection */
static int conn_aborted;
static int conn_tries;		/* the connection that failed to be established is tried again, twice */
static int conn_again;		/* ... once the controller is ready for it */

/* the busy pop-up while connecting: "Connecting to JBL Flip 6" */
static void conn_title(void)
{
	static char t[64];
	char nm[48];
	struct dev *d = cur_dev();
	int der;

	snprintf(t, sizeof(t), "Connecting to %s", d ? ble_show_name(d, nm, sizeof(nm), &der) : "the device");
	dev_s.busy = t;
}

static void connect_now(void)
{
	struct dev *d = cur_dev();

	if (!d)
		return;
	conn_aborted = 0;
	conn_tries = 0;
	if (ble_connect(d, now) < 0) {
		wos_message("Bluetooth is not ready");
		return;
	}
	conn_wanted = 1;
	conn_title();
	dev_s.busy_sub = "connecting · the scan stops while connected";
	dev_s.progress = 0;
}

static void conn_abort(void)
{
	conn_aborted = 1;
	conn_again = 0;
	ble_disconnect();
}

static void dev_connect(int arg)
{
	(void)arg;
	connect_now();
}

static void connect_dev(int i)
{
	open_device(i);
	connect_now();
}

static void failed_done(int c)
{
	if (c == 0)
		connect_now();
}

static void lost_done(int c)
{
	if (c == 0)
		connect_now();
}

/* the connection's steps, from ble.h, into the busy pop-up and the screens */
static void conn_follow(void)
{
	static const char *const steps[] = { "connecting · the scan stops while connected", "exchanging the MTU",
					     "finding services", "reading names and values" };
	char body[160];

	if (conn_wanted) {
		if (conn_again && cur_dev()) {
			if (ble_connect(cur_dev(), now) < 0)
				return;		/* the scan is being turned on: the next tick */
			conn_again = 0;
		}
		if (ble.state == BLE_CONNECTING || (ble.state == BLE_CONNECTED && gatt.step < STEP_DONE)) {
			conn_title();
			dev_s.busy_sub = steps[gatt.step < STEP_DONE ? gatt.step : 0];
			dev_s.progress = gatt.step * 250 + (gatt.step == STEP_SERVICES ? (gatt.n_svc * 20 > 200 ? 200 : gatt.n_svc * 20) : 0);
			return;
		}
		conn_wanted = 0;
		dev_s.busy = 0;
		dev_s.busy_sub = 0;
		if (ble.state == BLE_CONNECTED && gatt.step == STEP_DONE) {
			gatt_s.focus = 0;
			wos_push(&gatt_s);
			return;
		}
		if (conn_aborted)
			return;
		if (gatt.lost == 0x3E && conn_tries < 2 && cur_dev()) {	/* a missed first connection event: often */
			char line[80];

			conn_tries++;
			snprintf(line, sizeof(line), "Failed to be Established: connecting again (%d of 2)", conn_tries);
			log_line(line);
			conn_wanted = 1;
			conn_again = 1;
			conn_title();
			dev_s.busy_sub = "connecting again · the first try was missed";
			dev_s.progress = 0;
			return;
		}
		if (gatt.failed > 0)
			snprintf(body, sizeof(body), "No answer (HCI 0x%02X, %s). Out of reach, connected to a phone, or not "
				 "connectable any more.", gatt.failed, ble_hci_error(gatt.failed));
		else
			snprintf(body, sizeof(body), "No answer in 5 s. Out of reach, connected to a phone, or not connectable "
				 "any more.");
		if (gatt.lost)
			snprintf(body, sizeof(body), "The connection ended while BLEak read the services: %s (0x%02X).",
				 ble_hci_error(gatt.lost), gatt.lost);
		wos_ask("Could not connect", body, "Try again|Close", 0, -1, failed_done);
		return;
	}
	/* on the GATT screens: the device went away */
	if ((wos_top() == &gatt_s || wos_top() == &char_s) && ble.state != BLE_CONNECTED) {
		while (wos_top() != &dev_s && wos.depth > 1)
			wos_pop();
		snprintf(body, sizeof(body), "The device ended the connection: %s (0x%02X).", ble_hci_error(gatt.lost),
			 gatt.lost);
		wos_ask("Connection lost", body, "Connect again|Close", 0, -1, lost_done);
	}
}

/* ---- GATT ---------------------------------------------------------------------------- */

static int g_rows[GATT_SVCS + GATT_CHARS], n_grows;	/* -1-s a service, else a characteristic */
static int cur_char;

static void value_text(const struct gchar *c, int fmt, char *out, int size)
{
	int k = 0, printable = c->val_len > 0;
	int u = c->uuid_len == 2 ? c->uuid[0] | c->uuid[1] << 8 : -1;

	out[0] = 0;
	if (!c->has_val)
		return;
	for (int i = 0; i < c->val_len; i++)
		if ((c->val[i] < 0x20 || c->val[i] >= 0x7f) && !(i == c->val_len - 1 && !c->val[i]))
			printable = 0;
	if (fmt == 0 && ble_vendor_value(c->uuid, c->uuid_len, c->val, c->val_len, out, size))
		return;
	if (fmt == 0 && u >= 0 && fm_char(u, c->val, c->val_len, out, size))
		return;
	if (fmt == 0 && u == 0x2A19 && c->val_len == 1) {
		snprintf(out, size, "%u %%", c->val[0]);
		return;
	}
	if (fmt == 0 && u == 0x2A01 && c->val_len == 2) {	/* Appearance: its value and what it is */
		struct dev tmp;

		memset(&tmp, 0, sizeof(tmp));
		tmp.has_appearance = 1;
		tmp.appearance = (uint16_t)(c->val[0] | c->val[1] << 8);
		snprintf(out, size, "0x%04X · %s", tmp.appearance, kind_word(&tmp));
		return;
	}
	if (fmt == 1 || (fmt == 0 && printable)) {
		k = snprintf(out, size, "\"");
		for (int i = 0; i < c->val_len && k < size - 8; i++)
			k += snprintf(out + k, size - k, "%c", c->val[i] >= 0x20 && c->val[i] < 0x7f ? c->val[i] : '.');
		snprintf(out + k, size - k, "\"%s", c->val_cut ? "…" : "");
		return;
	}
	for (int i = 0; i < c->val_len && k < size - 6; i++)
		k += fmt == 2 ? snprintf(out + k, size - k, i ? " %u" : "%u", c->val[i]) :
		     snprintf(out + k, size - k, i ? " %02X" : "%02X", c->val[i]);
	if (!c->val_len)
		snprintf(out, size, "(empty)");
}

static const char *sec_text(const struct gchar *c)
{
	switch (c->sec) {
	case SEC_OPEN: return "open";
	case SEC_AUTH: return "needs pairing";
	case SEC_ERROR: return ble_att_error(c->err);
	}
	return "";
}

static const char *char_name(const struct gchar *c, char *buf)
{
	const char *n = ble_uuid_name(c->uuid, c->uuid_len);

	if (n)
		return n;
	if (c->uuid_len == 16)		/* the end of its UUID tells two apart */
		sprintf(buf, "Vendor characteristic …%02X%02X", c->uuid[1], c->uuid[0]);
	else
		sprintf(buf, "Characteristic 0x%02X%02X", c->uuid[1], c->uuid[0]);
	return buf;
}

static void gatt_row(int i, wos_row *r)
{
	static char label[64], sub[96], value[64], u[40], pr[24], nm[32];

	if (i < 0 || i >= n_grows)
		return;
	if (g_rows[i] < 0) {
		const struct gsvc *s = &gatt.svc[-1 - g_rows[i]];
		const char *n = ble_uuid_name(s->uuid, s->uuid_len);

		snprintf(label, sizeof(label), "%s", n ? n : "Vendor service");
		ble_uuid_str(s->uuid, s->uuid_len, u);
		if (s->uuid_len == 16)	/* its head and its tail */
			snprintf(value, sizeof(value), "%.8s…%s", u, u + 28);
		else
			snprintf(value, sizeof(value), "%s", u);
		r->label = label;
		r->value = value;
		r->kind = WOS_ROW_INFO;
		return;
	} else {
		const struct gchar *c = &gatt.ch[g_rows[i]];

		snprintf(label, sizeof(label), "%s", char_name(c, nm));
		ble_uuid_str(c->uuid, c->uuid_len, u);
		snprintf(sub, sizeof(sub), "%s · handle 0x%04X · %s", c->uuid_len == 2 ? u : u + 24, c->value,
			 ble_props_str(c->props, pr, sizeof(pr)));
		value_text(c, 0, value, sizeof(value));
		if (!value[0] || c->sec == SEC_AUTH || c->sec == SEC_ERROR)
			snprintf(value, sizeof(value), "%s", sec_text(c));
		r->label = label;
		r->sub = sub;
		r->value = value;
		r->kind = WOS_ROW_OPEN;
	}
}

/* the services and characteristics as rows to draw */
static void gatt_rows(void)
{
	n_drows = 0;
	for (int i = 0; i < n_grows; i++) {
		wos_row w = { 0 };
		struct drow *r;

		gatt_row(i, &w);
		r = srow(w.kind, g_rows[i] < 0 ? ST_SVC : ST_CHAR, w.label ? w.label : "");
		snprintf(r->value, sizeof(r->value), "%s", w.value ? w.value : "");
		snprintf(r->sub, sizeof(r->sub), "%s", w.sub ? w.sub : "");
		if (strstr(r->sub, "handle 0x") && strstr(strstr(r->sub, "handle 0x"), " · "))
			*strstr(strstr(r->sub, "handle 0x"), " · ") = 0;	/* the properties show as tags */
		r->x = g_rows[i] < 0 ? 0 : g_rows[i];
	}
}

static void gatt_choose(int i)
{
	if (i >= 0 && i < n_grows && g_rows[i] >= 0) {
		cur_char = g_rows[i];
		char_s.focus = 0;
		wos_push(&char_s);
	}
}

static void read_all(int arg)
{
	(void)arg;
	gatt_read_all();
}

static int focused_char(void)
{
	int i = gatt_s.focus;

	return i >= 0 && i < n_grows ? g_rows[i] : -1;
}

static void write_dialog(int ch, int with_response);
static void g_read(int i) { (void)i; if (focused_char() >= 0) gatt_read(focused_char()); }
static void g_write(int i) { (void)i; if (focused_char() >= 0) write_dialog(focused_char(), 1); }

static void g_notify(int i)
{
	int c = focused_char();

	(void)i;
	if (c >= 0)
		gatt_notify(c, !gatt.ch[c].notify_on);
}

static void g_save(int i)
{
	char path[200], a[18], name[64];

	(void)i;
	ble_addr_str(gatt.addr, a);
	for (char *p = a; *p; p++)
		if (*p == ':')
			*p = '-';
	snprintf(name, sizeof(name), "gatt-%s.json", a);
	if (!wos_path(WOS_DATA, name, path, sizeof(path))) {
		wos_message("No SD card");
		return;
	}
	if (rec_save_gatt(path)) {
		wos_message("Could not save");
		return;
	}
	log_line(path);
	{
		char b[80];

		snprintf(b, sizeof(b), "Saved %s", name);
		wos_message(b);
	}
}

static void g_disconnect(int i)
{
	(void)i;
	wos_pop();
	ble_disconnect();
}

static const char *gatt_name(char *buf, int size)
{
	struct dev *d = ble_find(gatt.addr, gatt.raw_type, 0, now);
	int der;

	if (d)
		return ble_show_name(d, buf, size, &der);
	return ble_addr_str(gatt.addr, buf);
}

static void pair_go(int c)
{
	if (c == 1 && ble_pair() < 0)
		wos_message("Not now: wait for the reads to end");
}

/* pairing makes the device ask its owner and keeps keys: asked first; with a bond it only encrypts */
static void g_pair(int i)
{
	static char title[64];
	char nm[48];

	(void)i;
	if (ble_bond_of(gatt.addr, gatt.raw_type) >= 0 && !gatt.encrypted) {
		pair_go(1);
		return;
	}
	snprintf(title, sizeof(title), "Pair with %s?", gatt_name(nm, sizeof(nm)));
	wos_ask(title, "BLEak asks for bonding with MITM protection. The device may show a prompt to its owner, and its "
		"keys are kept on the badge (■ › Kept on the badge forgets them).", "Cancel|Pair", 0, -1, pair_go);
}

static void forget_done(int c)
{
	int b = ble_bond_of(gatt.addr, gatt.raw_type);

	if (c == 1 && b >= 0) {
		ble_bond_forget(b);
		log_line("pairing forgotten");
		wos_message("Forgotten here; the device may still keep its keys");
	}
}

static void g_forget(int i)
{
	(void)i;
	wos_ask("Forget the pairing?", "BLEak drops the keys. Pairing again may need the device to forget them as well.",
		"Keep|Forget", 0, 1, forget_done);
}

static void g_traffic(int i)
{
	char a[18];

	(void)i;
	open_packets(0, 0, ble_addr_str(gatt.addr, a));
}

/* the menu: what the characteristic in focus can do, a line, the connection's own */
static wos_action gatt_menu[12];

static void build_gatt_menu(void)
{
	int n = 0, c = focused_char(), bonded = ble_bond_of(gatt.addr, gatt.raw_type) >= 0;
	const struct gchar *ch = c >= 0 ? &gatt.ch[c] : 0;

	if (ch && (ch->props & P_READ))
		gatt_menu[n++] = (wos_action){ 1, "Read", 0, g_read };
	if (ch && (ch->props & (P_WRITE | P_WNR)))
		gatt_menu[n++] = (wos_action){ 1, "Write…", 0, g_write };
	if (ch && (ch->props & (P_NOTIFY | P_INDICATE)))
		gatt_menu[n++] = (wos_action){ 1, ch->notify_on ? "Notifications off" : "Notifications on", 0, g_notify };
	gatt_menu[n++] = (wos_action){ 1, bonded ? "Pair again" : "Pair", 0, g_pair, 0, n ? WOS_SEP : 0 };
	gatt_menu[n++] = (wos_action){ 1, "Packets of this device", 0, g_traffic };
	gatt_menu[n++] = (wos_action){ 1, "Save GATT as JSON", 0, g_save };
	gatt_menu[n++] = (wos_action){ 1, "Disconnect", 0, g_disconnect };
	if (bonded)
		gatt_menu[n++] = (wos_action){ 1, "Forget pairing…", 0, g_forget, 0, WOS_DANGER };
	gatt_menu[n] = (wos_action){ 0 };
}
static const wos_action gatt_keys[] = {
	{ WOS_KEY_ENTER, "open", "The characteristic: its value, notifications, writing" },
	{ WOS_KEY_MAIN, "read all", "Read every characteristic that can be read (no writes)", read_all },
	{ WOS_KEY_SECOND, "pair", "Pair, so that what needs pairing reads", g_pair },
	{ 0 }
};
static const wos_action gatt_keys_secure[] = {
	{ WOS_KEY_ENTER, "open", "The characteristic: its value, notifications, writing" },
	{ WOS_KEY_MAIN, "read all", "Read every characteristic that can be read (no writes)", read_all },
	{ 0 }
};

static void gatt_update(wos_screen *s)
{
	static char eb[96], title[48];
	char a[18];

	(void)a;
	n_grows = 0;
	for (int v = 0; v < gatt.n_svc; v++) {
		g_rows[n_grows++] = -1 - v;
		for (int c = 0; c < gatt.n_char; c++)
			if (gatt.ch[c].svc == v)
				g_rows[n_grows++] = c;
	}
	s->n = n_grows;
	if (s->focus < n_grows && g_rows[s->focus] < 0 && n_grows > 1 && s->focus == 0)
		s->focus = 1;
	{
		struct dev *d = cur_dev();
		int der;

		if (d)
			ble_show_name(d, title, sizeof(title), &der);
		else
			ble_addr_str(gatt.addr, title);
	}
	for (char *p = title; *p; p++)
		*p = (char)(*p >= 'a' && *p <= 'z' ? *p - 32 : *p);
	snprintf(eb, sizeof(eb), "%.30s › GATT · %d SERVICES · %d CHARACTERISTICS · MTU %d", title, gatt.n_svc,
		 gatt.n_char, gatt.mtu);
	s->eyebrow = eb;
	s->title_right = pair.state == PAIR_RUNNING || pair.state == PAIR_KEYS ? "Pairing…" : gatt.busy ? "Reading…" :
			 gatt.authenticated ? "Authenticated" : gatt.encrypted ? "Encrypted" : "Connected";
	build_gatt_menu();
	s->menu = gatt_menu;
	s->actions = gatt.encrypted ? gatt_keys_secure : gatt_keys;
}

/* ---- pairing: the pop-ups it needs, and what came of it ------------------------------------- */

static const char *passkey_done(const char *text)
{
	char *end;
	long v = strtol(text, &end, 10);

	if (strlen(text) != 6 || *end)
		return "Type the 6 digits, such as 012345";
	ble_pair_passkey(v);
	return 0;
}

static void show_done(int c)
{
	(void)c;			/* Cancel or Esc */
	if (pair.state == PAIR_PASSKEY_SHOW)
		ble_pair_cancel();
}

static void compare_done(int c)
{
	if (pair.state == PAIR_COMPARE)
		ble_pair_compare(c == 0);
}

static void pair_abort(void)
{
	ble_pair_cancel();
}

static void failed_again(int c)
{
	if (c == 0)
		pair_go(1);
}

static void asked_done(int c)
{
	if (c == 0)
		pair_go(1);
}

/* six digits as two groups of three, to read across a room: "065 927" */
static const char *six(uint32_t n, char *buf)
{
	sprintf(buf, "%03u %03u", (unsigned)(n / 1000), (unsigned)(n % 1000));
	return buf;
}

/* what a failed pairing most likely means, in a sentence */
static const char *pair_cause(int reason)
{
	switch (reason) {
	case 0x01: return "The passkey was not given.";
	case 0x03: return "It wants a kind of pairing BLEak cannot do here.";
	case 0x04: return "Usually a passkey typed wrong.";
	case 0x05: return "It does not pair.";
	case 0x08: return "It gave no reason.";
	case 0x09: return "Too many tries: wait a minute, then try again.";
	case 0x0B: return "The keys did not agree: try again.";
	case 0x0C: return "The numbers were not the same.";
	case PAIR_ERR_TIMEOUT: return "It did not answer within 30 s.";
	case PAIR_ERR_HCI + 0x06: return "It no longer has the keys: ■ › Forget pairing, then pair again.";
	}
	return "";
}

static void pair_follow(void)
{
	static int seen = PAIR_NONE, asked;
	static char title[64], body[200], busy[64], sub[64];
	static uint32_t started;
	char nm[48], n6[12];
	int was = seen;

	gatt_name(nm, sizeof(nm));
	if (pair.state == PAIR_RUNNING || pair.state == PAIR_KEYS) {
		unsigned left = now - started < 30000 ? (unsigned)((30000 - (now - started)) / 1000) : 0;

		snprintf(busy, sizeof(busy), "Pairing with %s", nm);
		snprintf(sub, sizeof(sub), "%s · %u s left", pair.state == PAIR_KEYS ? "receiving its keys" :
			 "waiting for the device", left);
		gatt_s.busy = busy;
		gatt_s.busy_sub = sub;
	} else {
		gatt_s.busy = 0;
		gatt_s.busy_sub = 0;
	}
	gatt_s.progress = -1;
	gatt_s.abort = pair_abort;
	if (gatt.asks_pair && !asked && pair.state == PAIR_NONE && !gatt.encrypted && !wos.pop) {
		asked = 1;
		snprintf(title, sizeof(title), "%s asks to pair", nm);
		wos_ask(title, "It may not answer some reads before. Pairing keeps its keys on the badge.", "Pair|Not now", 1,
			-1, asked_done);
	}
	if (!gatt.up)
		asked = 0;
	if (pair.state == seen) {
		if (seen == PAIR_PASSKEY_IN && wos.pop == WOS_POP_NONE)
			ble_pair_passkey(-1);	/* Esc on the passkey */
		return;
	}
	if (seen == PAIR_NONE || seen == PAIR_DONE || seen == PAIR_FAILED)
		started = now;
	seen = pair.state;
	if ((was == PAIR_PASSKEY_SHOW || was == PAIR_COMPARE || was == PAIR_PASSKEY_IN) && wos.pop != WOS_POP_NONE)
		wos.pop = WOS_POP_NONE;	/* its pop-up is over: the device answered */
	switch (pair.state) {
	case PAIR_PASSKEY_IN:
		snprintf(title, sizeof(title), "Passkey for %s", nm);
		snprintf(body, sizeof(body), "The 6 digits %s shows now.", nm);
		wos_ask_text_as(title, body, "", "pair", passkey_done);
		break;
	case PAIR_PASSKEY_SHOW:
		snprintf(title, sizeof(title), "%s", six(pair.number, n6));
		snprintf(body, sizeof(body), "Type this on %s, then its Enter. BLEak waits for it (30 s).", nm);
		wos_ask(title, body, "Cancel pairing", 0, -1, show_done);
		break;
	case PAIR_COMPARE:
		snprintf(title, sizeof(title), "%s", six(pair.number, n6));
		snprintf(body, sizeof(body), "Does %s show this number too? Only the same number keeps others out.", nm);
		{
			static char choices[64];

			snprintf(choices, sizeof(choices), "Yes, it shows %s|No, it differs", n6);
			wos_ask(title, body, choices, 1, -1, compare_done);
		}
		break;
	case PAIR_DONE:
		snprintf(body, sizeof(body), "Paired: %s, %s%s", ble_pair_method(pair.method),
			 pair.sc ? "LE Secure Connections" : "legacy", pair.bonded ? ", keys kept" : "");
		log_line(body);
		snprintf(body, sizeof(body), "Paired with %s · %s%s", nm, gatt.authenticated ? "authenticated" : "encrypted",
			 pair.bonded ? " · keys kept" : "");
		wos_message(body);
		gatt_read_all();	/* what needed security, read again */
		break;
	case PAIR_FAILED:
		snprintf(body, sizeof(body), "%s%s: %s%s%s", pair.by_us ? "BLEak stopped it" : nm,
			 pair.by_us ? "" : " refused", ble_pair_error(pair.reason), pair_cause(pair.reason)[0] ? ". " : ".",
			 pair_cause(pair.reason));
		wos_ask("Pairing failed", body, "Try again|Close", 1, -1, failed_again);
		break;
	}
}

/* ---- one characteristic ------------------------------------------------------------------ */

static int fmt;			/* 0 hex, 1 text, 2 u8 */
static const char *const fmt_names[] = { "HEX", "TEXT", "U8" };

static void char_rows(void)
{
	const struct gchar *c = &gatt.ch[cur_char];
	struct drow *r;
	char u[40], pr[24], t[16], v[80];
	int shown_n = 0;

	n_drows = 0;
	r = drow(WOS_ROW_INFO, "UUID");
	snprintf(r->value, sizeof(r->value), "%s", ble_uuid_str(c->uuid, c->uuid_len, u));
	r = drow(WOS_ROW_INFO, "Handle");
	if (c->cccd)
		snprintf(r->value, sizeof(r->value), "0x%04X · value 0x%04X · CCCD 0x%04X", c->decl, c->value, c->cccd);
	else
		snprintf(r->value, sizeof(r->value), "0x%04X · value 0x%04X", c->decl, c->value);
	r = drow(WOS_ROW_INFO, "Properties");
	snprintf(r->value, sizeof(r->value), "%s%s%s%s%s", c->props & P_READ ? "Read · " : "",
		 c->props & P_WRITE ? "Write · " : "", c->props & P_WNR ? "Write no response · " : "",
		 c->props & P_NOTIFY ? "Notify · " : "", c->props & P_INDICATE ? "Indicate · " : "");
	if (strlen(r->value) >= 3 && !strcmp(r->value + strlen(r->value) - 3, " · "))
		r->value[strlen(r->value) - 3] = 0;
	snprintf(r->sub, sizeof(r->sub), "%s", ble_props_str(c->props, pr, sizeof(pr)));
	r = drow(WOS_ROW_INFO, "Security");
	if (c->sec) {
		snprintf(r->value, sizeof(r->value), "%s", c->sec == SEC_OPEN ? (c->sec_write ? "write accepted without encryption" :
			 "read without encryption") : c->sec == SEC_AUTH ? "refused: needs pairing" : sec_text(c));
		if (c->sec == SEC_AUTH)
			snprintf(r->sub, sizeof(r->sub), "%s (0x%02X) · %s %s · ✕ on GATT pairs", ble_att_error(c->err), c->err,
				 c->sec_write ? "a write at" : "a read at", rec_time(c->tested_ms, t, 0));
		else
			snprintf(r->sub, sizeof(r->sub), "tested %s · %s", rec_time(c->tested_ms, t, 0),
				 c->sec_write ? "a write" : "a read");
	} else {
		snprintf(r->value, sizeof(r->value), "not tested yet");
	}
	r = drow(WOS_ROW_INFO, "Value");
	value_text(c, fmt, v, sizeof(v));
	snprintf(r->value, sizeof(r->value), "%s", c->has_val ? v : "not read");
	snprintf(r->sub, sizeof(r->sub), "%s · ←→ changes it", fmt_names[fmt]);
	if (c->props & (P_NOTIFY | P_INDICATE)) {
		r = drow(WOS_ROW_INFO, "Notifications");
		snprintf(r->value, sizeof(r->value), "%s", c->notify_on ? "on" : c->cccd ? "off" : "no CCCD found");
		for (int k = gatt.n_notes - 1; k >= 0 && k >= gatt.n_notes - GATT_NOTES && n_drows < DROWS - 1; k--) {
			const struct gnote *e = &gatt.notes[k % GATT_NOTES];
			struct gchar tmp;
			int q = 0;

			if (e->ch != cur_char)
				continue;
			if (!shown_n++) {
				int total = 0;
				struct drow *h;

				for (int q2 = gatt.n_notes - 1; q2 >= 0 && q2 >= gatt.n_notes - GATT_NOTES; q2--)
					total += gatt.notes[q2 % GATT_NOTES].ch == cur_char;
				h = srow(WOS_ROW_INFO, ST_HEAD, "NOTIFY LOG");
				snprintf(h->value, sizeof(h->value), "%d VALUE%s · %s · THE NEWEST FIRST", total,
					 total == 1 ? "" : "S", fmt_names[fmt]);
			}
			r = srow(WOS_ROW_INFO, ST_HEX, rec_time(e->ms, t, 1));
			memset(&tmp, 0, sizeof(tmp));
			tmp.has_val = 1;
			tmp.val_len = e->len;
			memcpy(tmp.val, e->data, e->len);
			value_text(&tmp, fmt == 0 ? 3 : fmt, r->value, sizeof(r->value));
			(void)q;
		}
		(void)shown_n;
	}
}

static void char_row_get(int i, wos_row *r)
{
	char_rows();
	dev_row(i, r);
}

static int char_adjust(int i, int step)
{
	(void)i;
	fmt = (fmt + step + 3) % 3;
	return 1;
}

static void c_main(int arg)
{
	const struct gchar *c = &gatt.ch[cur_char];

	(void)arg;
	if (c->props & (P_WRITE | P_WNR))
		write_dialog(cur_char, !!(c->props & P_WRITE));
	else
		gatt_read(cur_char);
}

static void c_notify(int arg)
{
	(void)arg;
	gatt_notify(cur_char, !gatt.ch[cur_char].notify_on);
}

static void c_read(int arg) { (void)arg; gatt_read(cur_char); }
static void c_write(int arg) { (void)arg; write_dialog(cur_char, 1); }
static void c_write_nr(int arg) { (void)arg; write_dialog(cur_char, 0); }

static void c_clear(int arg)
{
	(void)arg;
	for (int k = 0; k < GATT_NOTES; k++)
		if (gatt.notes[k].ch == cur_char)
			gatt.notes[k].ch = -1;
}

static void c_save(int arg)
{
	char path[200], name[48], t[16], v[80];
	FILE *f;

	(void)arg;
	{
		time_t t0 = time(0);
		struct tm tm;
		char when[24];

		localtime_r(&t0, &tm);
		strftime(when, sizeof(when), "%Y%m%d-%H%M%S", &tm);
		snprintf(name, sizeof(name), "notify-0x%04X-%s.txt", gatt.ch[cur_char].value, when);
	}
	if (!wos_path(WOS_DATA, name, path, sizeof(path)) || !(f = fopen(path, "w"))) {
		wos_message("No SD card");
		return;
	}
	for (int k = gatt.n_notes - GATT_NOTES < 0 ? 0 : gatt.n_notes - GATT_NOTES; k < gatt.n_notes; k++) {
		const struct gnote *e = &gatt.notes[k % GATT_NOTES];
		struct gchar tmp;

		if (e->ch != cur_char)
			continue;
		memset(&tmp, 0, sizeof(tmp));
		tmp.has_val = 1;
		tmp.val_len = e->len;
		memcpy(tmp.val, e->data, e->len);
		value_text(&tmp, 3, v, sizeof(v));
		fprintf(f, "%s %s\n", rec_time(e->ms, t, 1), v);
	}
	fflush(f);
	fsync(fileno(f));
	fclose(f);
	log_line(path);
	{
		char b[80];

		snprintf(b, sizeof(b), "Saved %s", name);
		wos_message(b);
	}
}

/* the characteristic's keys and menu, from what it can do and whether notifications are on */
static wos_action char_menu[8], char_keys[4];

static void build_char_keys(const struct gchar *c)
{
	int n = 0, k = 0, w = !!(c->props & (P_WRITE | P_WNR)), nt = !!(c->props & (P_NOTIFY | P_INDICATE));

	if (c->props & P_READ)
		char_menu[n++] = (wos_action){ 1, "Read", 0, c_read };
	if (c->props & P_WRITE)
		char_menu[n++] = (wos_action){ 1, "Write…", 0, c_write };
	if (c->props & P_WNR)
		char_menu[n++] = (wos_action){ 1, "Write without response…", 0, c_write_nr };
	if (nt) {
		char_menu[n++] = (wos_action){ 1, "Save the log", 0, c_save };
		char_menu[n++] = (wos_action){ 1, "Clear the log", 0, c_clear };
	}
	char_menu[n] = (wos_action){ 0 };
	char_keys[k++] = (wos_action){ WOS_KEY_MAIN, w ? "write" : "read", w ? "Write a value" : "Read the value", c_main };
	if (nt)
		char_keys[k++] = (wos_action){ WOS_KEY_SECOND, c->notify_on ? "notify off" : "notify on",
					       "Notifications on or off", c_notify };
	char_keys[k++] = (wos_action){ WOS_KEY_LEFTRIGHT, "format", "The value as HEX, TEXT or U8" };
	char_keys[k] = (wos_action){ 0 };
}

static void char_update(wos_screen *s)
{
	static char title[48], eb[64];
	const struct gchar *c = &gatt.ch[cur_char];
	char nm[32];
	const char *sn = ble_uuid_name(gatt.svc[c->svc].uuid, gatt.svc[c->svc].uuid_len);
	int w = !!(c->props & (P_WRITE | P_WNR)), n = !!(c->props & (P_NOTIFY | P_INDICATE));

	snprintf(title, sizeof(title), "%s", char_name(c, nm));
	{
		char dn[48];

		snprintf(eb, sizeof(eb), "%.24s › GATT › %s", gatt_name(dn, sizeof(dn)), sn ? sn : "VENDOR SERVICE");
	}
	for (char *p = eb; *p; p++)
		*p = (char)(*p >= 'a' && *p <= 'z' ? *p - 32 : *p);
	s->title = title;
	s->eyebrow = eb;
	s->title_right = gatt.busy ? "Reading…" : fmt_names[fmt];
	build_char_keys(c);
	s->actions = char_keys;
	s->menu = char_menu[0].key ? char_menu : 0;
	(void)w, (void)n;
	char_rows();
	s->n = n_drows;
	/* what came of a read, a write or switching notifications, said once */
	{
		static int last_ch = -1, last_notify;
		static uint32_t last_tested;
		char b[96];

		if (last_ch != cur_char) {
			last_ch = cur_char;
			last_tested = c->tested_ms;
			last_notify = c->notify_on;
		}
		if (c->tested_ms != last_tested && !gatt.busy) {
			last_tested = c->tested_ms;
			if (c->sec == SEC_OPEN)
				snprintf(b, sizeof(b), c->sec_write ? "Written · accepted" : "Read %d byte%s", c->val_len,
					 c->val_len == 1 ? "" : "s");
			else
				snprintf(b, sizeof(b), "%s refused: %s (0x%02X)", c->sec_write ? "Write" : "Read",
					 ble_att_error(c->err), c->err);
			wos_message(b);
		}
		if (c->notify_on != last_notify) {
			last_notify = c->notify_on;
			wos_message(c->notify_on ? "Notifications on" : "Notifications off");
		}
	}
}

/* writing: hex bytes or "text" */
static int write_ch, write_resp;

static const char *write_done(const char *text)
{
	uint8_t v[244];
	int n = ble_parse_value(text, v, gatt.mtu - 3);

	if (n < 0)
		return "Hex bytes such as 01 0A, or text between quotes";
	if (!n)
		return "Nothing to write";
	if (gatt_write(write_ch, v, n, write_resp) < 0)
		return "Busy or not connected: try again";
	return 0;
}

static void write_dialog(int ch, int with_response)
{
	static char title[64];
	char nm[40];

	write_ch = ch;
	write_resp = with_response;
	snprintf(title, sizeof(title), "%s %s", with_response ? "Write to" : "Write without response to",
		 char_name(&gatt.ch[ch], nm));
	wos_ask_text_as(title, "Writing can break the device: only test devices you may. Hex bytes such as 01 0A, or "
			"text between quotes: \"hello\".", "", "write", write_done);
}

/* ---- Hunt ---------------------------------------------------------------------------------- */

static uint8_t hunt_addr[6], hunt_type;
static int hunt_smooth_s = 2;
static int hunt_sound = 1;
static double hunt_v;		/* the smoothed RSSI */
static int hunt_have;
static uint32_t hunt_last_adv, hunt_last_n;
static int hunt_peak = -128;
static uint32_t hunt_peak_ms;
static int8_t hunt_trail[16];	/* the smoothed value every 250 ms: 4 s */
static int hunt_trail_n;
static uint32_t hunt_trail_ms;
static int hunt_rate10;		/* adverts a second, times ten */
static uint32_t hunt_rate_ms, hunt_rate_n;

static void hunt_start(void);

static void open_hunt(int i)
{
	struct dev *d = at_row(i);

	if (!d)
		return;
	memcpy(hunt_addr, d->addr, 6);
	hunt_type = d->raw_type;
	hunt_have = 0;
	hunt_peak = -128;
	hunt_trail_n = 0;
	hunt_last_n = d->n_adv;
	hunt_rate_n = d->n_adv;
	hunt_rate_ms = now;
	hunt_sound = (int)wos_get_int("hunt_sound", 1);
	hunt_start();
	wos_push(&hunt_s);
}

static void dev_hunt(int arg)
{
	struct dev *d = cur_dev();

	(void)arg;
	if (!d)
		return;
	memcpy(hunt_addr, d->addr, 6);
	hunt_type = d->raw_type;
	hunt_have = 0;
	hunt_peak = -128;
	hunt_trail_n = 0;
	hunt_last_n = d->n_adv;
	hunt_rate_n = d->n_adv;
	hunt_rate_ms = now;
	hunt_sound = (int)wos_get_int("hunt_sound", 1);
	hunt_start();
	wos_push(&hunt_s);
}

/* the smoothed value, from every new advert: exponential over hunt_smooth_s */
/* Hunt needs the scan: a paused one goes on again */
static void hunt_start(void)
{
	if (paused) {
		paused = 0;
		ble_scan(1);
		log_line("scan on for Hunt");
		wos_message("Scanning again, for Hunt");
	}
}

/* no advert for longer than three of its intervals (3 s at least): what Hunt shows is old */
static int hunt_stale(const struct dev *d)
{
	uint32_t iv = d ? ble_interval(d) : 0;

	return !d || now - d->last_ms > (3 * iv > 3000 ? 3 * iv : 3000);
}

static void hunt_follow(void)
{
	struct dev *d = ble_find(hunt_addr, hunt_type, 0, now);
	double tau = hunt_smooth_s * 1000.0;

	if (d && d->has_next) {		/* its address changed (a guess): Hunt goes with it */
		struct dev *n = ble_find(d->next, d->raw_type, 0, now);
		char a[18], b[64];

		if (n) {
			memcpy(hunt_addr, n->addr, 6);
			hunt_type = n->raw_type;
			hunt_last_n = n->n_adv;
			snprintf(b, sizeof(b), "Followed to %s (a guess)", ble_addr_str(n->addr, a));
			wos_message(b);
			log_line(b);
			d = n;
		}
	}
	if (!d)
		return;
	if (d->n_adv != hunt_last_n) {
		uint32_t dt = hunt_have ? d->last_ms - hunt_last_adv : 0;
		double a = hunt_have ? dt / (tau + dt) : 1.0;

		hunt_v += a * (d->rssi - hunt_v);
		hunt_have = 1;
		hunt_last_adv = d->last_ms;
		hunt_last_n = d->n_adv;
		if ((int)hunt_v >= hunt_peak) {
			hunt_peak = (int)(hunt_v - 0.5 < hunt_v ? hunt_v : hunt_v);
			hunt_peak_ms = now;
		}
	}
	if (now - hunt_trail_ms >= 250 && hunt_have) {
		memmove(hunt_trail + 1, hunt_trail, sizeof(hunt_trail) - 1);
		hunt_trail[0] = (int8_t)(hunt_v < -127 ? -127 : hunt_v);
		hunt_trail_n += hunt_trail_n < 16;
		hunt_trail_ms = now;
	}
	if (now - hunt_rate_ms >= 2000) {
		hunt_rate10 = (int)((d->n_adv - hunt_rate_n) * 10000 / (now - hunt_rate_ms));
		hunt_rate_n = d->n_adv;
		hunt_rate_ms = now;
	}
}

static const char *hunt_word(int v)
{
	return v >= -45 ? "Very close" : v >= -65 ? "Near" : "Far";
}

static int hunt_trend(void)
{
	int d;

	if (hunt_trail_n < 13)
		return 0;
	d = hunt_trail[0] - hunt_trail[12];	/* 3 s earlier */
	return d > 3 ? 1 : d < -3 ? -1 : 0;
}

static void hunt_paint(int x, int y, int w, int h)
{
	struct dev *d = ble_find(hunt_addr, hunt_type, 0, now);
	char b[64], t[32];
	int cx = 48, cw = w - 96, v = (int)(hunt_v - 0.5), my, gy, gh = 110, stale;
	uint32_t scale;

	(void)x;
	wb_card(cx, y, cw, h - 16, WB_SQUARE, 0, 0);
	if (!hunt_have || !d) {
		text(&f_ui22, cx + 24, y + 40, d ? "Waiting for an advert…" : "Gone from the list", WB_COLOR_TEXT_MID, 0);
		return;
	}
	stale = hunt_stale(d);
	scale = stale ? WB_COLOR_TEXT_LOW : v >= -45 ? WB_COLOR_OK : v >= -65 ? WB_COLOR_CYAN : WB_COLOR_TEXT_MID;
	snprintf(b, sizeof(b), "%d dBm", v);
	text(&f_ui36b, cx + 24, y + 24, b, stale ? WB_COLOR_TEXT_LOW : WB_COLOR_TEXT_HI, 0);
	{
		int tw = text_w(&f_ui36b, b, 0) + 24, tr = hunt_trend();

		if (stale) {
			snprintf(t, sizeof(t), "no advert for %u s", (unsigned)((now - d->last_ms) / 1000));
			text(&f_ui22, cx + 24 + tw, y + 34, t, WB_COLOR_WARN, 0);
		} else if (tr) {
			text(&f_ui22, cx + 24 + tw, y + 34, tr > 0 ? "↑ stronger" : "↓ weaker",
			     tr > 0 ? WB_COLOR_OK : WB_COLOR_ERROR, 0);
		}
	}
	text(&f_ui28b, cx + 24, y + 80, hunt_word(v), scale, 0);
	snprintf(b, sizeof(b), "peak %d · %u s ago", hunt_peak, (unsigned)((now - hunt_peak_ms) / 1000));
	text(&f_mono14, cx + cw - 24 - text_w(&f_mono14, b, 0), y + 92, b, WB_COLOR_TEXT_MID, 0);
	/* the meter from -100 to -30 */
	my = y + 140;
	box(cx + 24, my, cw - 48, 16, 8, 0xFFFFFF, 26, 0, 0, 0);
	{
		int f = (v + 100) * (cw - 48) / 70;

		f = f < 16 ? 16 : f > cw - 48 ? cw - 48 : f;
		box(cx + 24, my, f, 16, 8, scale, 255, 0, 0, 0);
	}
	{
		static const int marks[] = { -100, -65, -45, -30 };
		static const char *const words[] = { "-100", "-65 near", "-45 very close", "-30" };

		for (int i = 0; i < 4; i++) {
			int mx = cx + 24 + (marks[i] + 100) * (cw - 48) / 70;
			int tw = text_w(&f_mono13, words[i], 0);

			fill(mx, my + 18, 1, 6, WB_COLOR_TEXT_LOW);
			text(&f_mono13, i == 3 ? mx - tw : i ? mx - tw / 2 : mx, my + 26, words[i], WB_COLOR_TEXT_LOW, 0);
		}
	}
	/* the last 60 s: the strongest each second, as bars */
	gy = my + 70;
	snprintf(b, sizeof(b), "Last 60 s · smoothed over %d s · %d.%d adverts/s", hunt_smooth_s, hunt_rate10 / 10,
		 hunt_rate10 % 10);
	text(&f_ui16, cx + 24, gy, b, WB_COLOR_TEXT_MID, 0);
	gy += 26;
	fill(cx + 24, gy + gh, cw - 48, 1, WB_COLOR_LINE);
	{
		uint32_t sec = now / 1000;
		int bw = (cw - 48) / BLE_HIST;

		for (int s = 0; s < BLE_HIST; s++) {
			uint32_t at = sec - (uint32_t)(BLE_HIST - 1 - s);
			int hv = at > d->hist_sec || d->hist_sec - at >= BLE_HIST ? -128 : d->hist[at % BLE_HIST], bh;

			if (hv <= -128)
				continue;
			bh = (hv + 100) * gh / 70;
			bh = bh < 2 ? 2 : bh > gh ? gh : bh;
			fill(cx + 24 + s * bw, gy + gh - bh, bw - 2, bh, WB_COLOR_CYAN);
		}
	}
	text_wrap(&f_ui16, cx + 24, gy + gh + 16, cw - 48, 22,
		  "Turn slowly and walk where the number rises. Your body blocks the signal: hold the badge in front of you. "
		  "No distance in metres: walls and bodies make it unreliable.", WB_COLOR_TEXT_LOW, 3, 1);
	(void)t;
}

static void hunt_sound_key(int arg)
{
	(void)arg;
	hunt_sound = !hunt_sound;
}

static void smooth_done(int c)
{
	static const int s[] = { 1, 2, 5 };

	if (c >= 0)
		hunt_smooth_s = s[c];
}

static void watch_hunted(int c);

static int hunt_canvas_key(int code, int ch)
{
	(void)ch;
	if (code == WOS_KEY_OPTIONS) {
		wos_ask("Hunt", 0, "Smoothing 1 s|Smoothing 2 s|Smoothing 5 s|Watch this device…",
			hunt_smooth_s == 1 ? 0 : hunt_smooth_s == 2 ? 1 : 2, -1, watch_hunted);
		return 1;
	}
	return 0;
}

static void watch_hunted(int c)
{
	struct dev *d = ble_find(hunt_addr, hunt_type, 0, now);

	if (c >= 0 && c < 3)
		smooth_done(c);
	else if (c == 3 && d)
		watch_dialog(d);
}

static const wos_action hunt_keys_on[] = {
	{ WOS_KEY_OPTIONS, "options", "Smoothing 1, 2 or 5 s; watch this device" },
	{ WOS_KEY_MAIN, "mute", "The tick: faster as the signal gets stronger; quiet when no advert comes", hunt_sound_key },
	{ 0 }
};
static const wos_action hunt_keys_off[] = {
	{ WOS_KEY_OPTIONS, "options", "Smoothing 1, 2 or 5 s; watch this device" },
	{ WOS_KEY_MAIN, "unmute", "The tick: faster as the signal gets stronger; quiet when no advert comes", hunt_sound_key },
	{ 0 }
};

static void hunt_update(wos_screen *s)
{
	static char eb[64], title[48], right[40];
	struct dev *d = ble_find(hunt_addr, hunt_type, 0, now);
	char a[18];
	int der;

	snprintf(eb, sizeof(eb), "HUNT · %s · %s", ble_addr_str(hunt_addr, a),
		 d ? ble_kind_name(d->kind) : "");
	for (char *p = eb; *p; p++)
		*p = (char)(*p >= 'a' && *p <= 'z' ? *p - 32 : *p);
	s->eyebrow = eb;
	s->title = d ? ble_show_name(d, title, sizeof(title), &der) : "Gone";
	if (hunt_have && hunt_stale(d))
		snprintf(right, sizeof(right), "no advert for %u s · %s", d ? (unsigned)((now - d->last_ms) / 1000) : 0,
			 hunt_sound ? "sound on" : "muted");
	else if (hunt_have)
		snprintf(right, sizeof(right), "%d dBm · %s · %s", (int)(hunt_v - 0.5), hunt_word((int)(hunt_v - 0.5)),
			 hunt_sound ? "sound on" : "muted");
	else
		snprintf(right, sizeof(right), "%s", hunt_sound ? "sound on" : "muted");
	s->title_right = right;
	s->actions = hunt_sound ? hunt_keys_on : hunt_keys_off;
}

/* ---- watching ------------------------------------------------------------------------------ */

static uint8_t watch_addr[6], watch_type;

static const char *watch_done(const char *text)
{
	struct dev *d = ble_find(watch_addr, watch_type, 0, now);
	char a[18], line[96];

	if (!text[0])
		return "A name, so you know it when it comes back";
	if (!d)
		return "The device is gone from the list";
	if (watch_add(d, text) < 0)
		return "The watch list is full (32)";
	d->watch = (int8_t)watch_of(d->addr, d->raw_type);
	if (watch_path())
		watch_save(watch_path());
	snprintf(line, sizeof(line), "watching %s as %s", ble_addr_str(d->addr, a), text);
	log_line(line);
	snprintf(line, sizeof(line), "Watching %s", text);
	wos_message(line);
	return 0;
}

static void watch_dialog(struct dev *d)
{
	static char explain[200], title[64];
	char nm[48], a[18];
	int der, w = watch_of(d->addr, d->raw_type);

	memcpy(watch_addr, d->addr, 6);
	watch_type = d->raw_type;
	ble_show_name(d, nm, sizeof(nm), &der);
	snprintf(explain, sizeof(explain), "%sA name for %s: BLEak warns you when this address comes back.",
		 d->kind == AT_RPA || d->kind == AT_NRPA ? "A private address: lost when the device picks a new one. " :
		 d->kind == AT_STATIC ? "Static random: lost if the device picks a new one. " : "", ble_addr_str(d->addr, a));
	snprintf(title, sizeof(title), "%s %s", w >= 0 ? "Rename the watch on" : "Watch", nm);
	wos_ask_text_as(title, explain, w >= 0 ? watches[w].name : der ? "" : nm, w >= 0 ? "rename" : "watch", watch_done);
}

static int alert_w = -1;

static void alert_done(int c)
{
	int w = alert_w;
	uint8_t a[6];

	alert_w = -1;
	if (w < 0 || w >= n_watches)
		return;
	if (c == 0) {			/* hunt it */
		struct dev *d = ble_find(watches[w].addr, watches[w].raw_type, 0, now);

		if (d) {
			memcpy(hunt_addr, d->addr, 6);
			hunt_type = d->raw_type;
			hunt_have = 0;
			hunt_peak = -128;
			hunt_trail_n = 0;
			hunt_last_n = d->n_adv;
			hunt_rate_n = d->n_adv;
			hunt_rate_ms = now;
			hunt_start();
			wos_push(&hunt_s);
		}
	} else if (c == 2) {		/* stop watching */
		char b[64];

		memcpy(a, watches[w].addr, 6);
		snprintf(b, sizeof(b), "Not watching %s any more", watches[w].name);
		watch_remove(w);
		if (watch_path())
			watch_save(watch_path());
		wos_message(b);
	} else {			/* Quiet for 5 min, or Esc: the same */
		watches[w].quiet_until = now + 5 * 60000;
	}
}

static int pending_alert = -1;

static void alert(int w, struct dev *d)
{
	(void)d;
	pending_alert = w;
}

static void alert_show(void)
{
	static char title[64], body[200];
	struct watch *wt;
	struct dev *d;
	char a[18], t1[16], t2[16], nm[48];
	int der, gone;

	if (pending_alert < 0 || wos.pop || wos_top()->busy || wos_top() == &hunt_s || alert_w >= 0)
		return;
	alert_w = pending_alert;
	pending_alert = -1;
	wt = &watches[alert_w];
	d = ble_find(wt->addr, wt->raw_type, 0, now);
	snprintf(title, sizeof(title), "%s is here", wt->name);
	gone = wt->before_last_us ? (int)((rec_wall_us(now) - wt->before_last_us) / 60000000) : -1;
	if (wt->before_last_us)
		snprintf(t2, sizeof(t2), "%s", "");
	{
		time_t s = (time_t)(wt->before_last_us / 1000000);
		struct tm tm;

		localtime_r(&s, &tm);
		snprintf(t2, sizeof(t2), "%02d:%02d", tm.tm_hour, tm.tm_min);
	}
	snprintf(body, sizeof(body), "%s · %s · %d dBm at %s. ", d ? ble_show_name(d, nm, sizeof(nm), &der) : "",
		 ble_addr_str(wt->addr, a), d ? d->rssi : 0, rec_time(now, t1, 0));
	{
		int k = (int)strlen(body);

		if (gone >= 0)
			snprintf(body + k, sizeof(body) - k, "Away for %d min, last seen at %s. ", gone, t2);
		else
			snprintf(body + k, sizeof(body) - k, "The first time since you started watching. ");
		k = (int)strlen(body);
		snprintf(body + k, sizeof(body) - k, "Esc keeps it quiet for 5 min too.");
	}
	wos_ask(title, body, "Hunt it|Quiet for 5 min|Stop watching", 0, -1, alert_done);
	log_line(title);
	if (wos_get_int("alert_sound", 1))
		snd_chime();
}

/* ---- saving adverts -------------------------------------------------------------------------- */

static void save_adverts(struct dev *d)
{
	char path[200], a[18], name[64];
	int n;

	ble_addr_str(d->addr, a);
	for (char *p = a; *p; p++)
		if (*p == ':')
			*p = '-';
	snprintf(name, sizeof(name), "adverts-%s.jsonl", a);
	if (!wos_path(WOS_DATA, name, path, sizeof(path))) {
		wos_message("No SD card");
		return;
	}
	n = rec_save_device(path, d);
	if (n < 0) {
		wos_message("Could not save");
		return;
	}
	log_line(path);
	{
		char b[96];

		snprintf(b, sizeof(b), "Saved %d advert%s to %s", n, n == 1 ? "" : "s", name);
		wos_message(b);
	}
}

/* ---- recording ------------------------------------------------------------------------------- */

static void rec_stopped(void)
{
	char line[200];

	snprintf(line, sizeof(line), "recording %s stopped: %ld packets, %ld adverts%s%s", rec.name, rec.packets, rec.adverts,
		 rec.error ? " · " : "", rec.error ? rec.error : "");
	log_line(line);
	wos_message(rec.error ? "Recording stopped: card error" : "Recording saved");
}

static void rec_go(int arg)
{
	char dir[160], name[64];
	int formats = (wos_get_int("rec_pcap", 1) ? REC_PCAP : 0) | (wos_get_int("rec_json", 1) ? REC_JSON : 0) |
		      (wos_get_int("rec_csv", 1) ? REC_CSV : 0);

	(void)arg;
	if (!wos_path(WOS_DATA, "", dir, sizeof(dir))) {
		wos_message("No SD card");
		return;
	}
	snprintf(name, sizeof(name), "%s", wos_get("rec_name", ""));
	for (char *p = name; *p; p++)
		if (*p == '/' || *p == ' ')
			*p = '-';
	if (!name[0])
		rec_default_name(name, sizeof(name));
	if (!formats) {
		wos_message("Choose a format");
		return;
	}
	if (rec_start(dir, name, formats, now) < 0) {
		wos_message("Could not start: card error");
		return;
	}
	{
		char line[220];

		snprintf(line, sizeof(line), "recording to %s/%s", dir, name);
		log_line(line);
	}
	wos_pop();			/* the form goes; the recording shows, ▲ stops it */
	recording_s.focus = 0;
	wos_push(&recording_s);
}

/* ---- the recording that runs, and the recordings on the card ---------------------------- */

static char last_rec[64];	/* the recording just stopped, to look at */

static void human_bytes(long long b, char *out, int size)
{
	if (b < 1000)
		snprintf(out, size, "%lld B", b);
	else if (b < 1000000)
		snprintf(out, size, "%.1f kB", b / 1e3);
	else
		snprintf(out, size, "%.1f MB", b / 1e6);
}

static const char *formats_text(int f, char *out, int size)
{
	snprintf(out, size, "%s%s%s%s%s", f & REC_PCAP ? "pcapng" : "", f & REC_PCAP && f & (REC_CSV | REC_JSON) ? ", " : "",
		 f & REC_CSV ? "CSV" : "", f & REC_CSV && f & REC_JSON ? ", " : "", f & REC_JSON ? "JSON lines" : "");
	return out;
}

static void recording_stop(int arg)
{
	(void)arg;
	if (!rec.on)
		return;
	snprintf(last_rec, sizeof(last_rec), "%s", rec.name);
	rec_stop(now);
	rec_stopped();
}

static void open_recording_named(const char *name);
static void recording_open(int arg)
{
	(void)arg;
	if (!rec.on && last_rec[0])
		open_recording_named(last_rec);
}

static const wos_action recording_keys_on[] = {
	{ WOS_KEY_MAIN, "stop", "Stop the recording and write it out", recording_stop },
	{ 0 }
};
static const wos_action recording_keys_done[] = {
	{ WOS_KEY_ENTER, "open", "The devices it saw" },
	{ 0 }
};

static void recording_update(wos_screen *s)
{
	static char right[24];
	char b[64];
	struct drow *r;

	n_drows = 0;
	if (rec.on) {
		snprintf(right, sizeof(right), "REC %02u:%02u", (unsigned)((now - rec.start_ms) / 60000),
			 (unsigned)((now - rec.start_ms) / 1000 % 60));
		s->title = "Recording";
		s->actions = recording_keys_on;
		s->choose = 0;
	} else {
		snprintf(right, sizeof(right), "Saved");
		s->title = "Recording saved";
		s->actions = last_rec[0] ? recording_keys_done : 0;
		s->choose = last_rec[0] ? recording_open : 0;
	}
	s->title_right = right;
	r = drow(WOS_ROW_INFO, "Name");
	snprintf(r->value, sizeof(r->value), "%s", rec.on ? rec.name : last_rec);
	snprintf(r->sub, sizeof(r->sub), "badge/appdata/bleak on the card");
	r = drow(WOS_ROW_INFO, "Files");
	snprintf(r->value, sizeof(r->value), "%s", formats_text(rec.formats, b, sizeof(b)));
	snprintf(r->sub, sizeof(r->sub), "%s", rec.formats & REC_CSV ? "the CSV is written at the stop" : "");
	r = drow(WOS_ROW_INFO, "So far");
	human_bytes(rec.bytes, b, sizeof(b));
	snprintf(r->value, sizeof(r->value), "%ld packets · %ld adverts · %d devices", rec.packets, rec.adverts, ble_n_devs);
	snprintf(r->sub, sizeof(r->sub), "%s written", b);
	r = drow(WOS_ROW_INFO, rec.on ? "Esc goes back to the list" : "Enter shows the devices it saw");
	snprintf(r->sub, sizeof(r->sub), "%s", rec.on ? "the recording goes on: REC in the corner, ■ › Stop recording… "
		 "comes back here" : "their packets too; Wireshark opens the pcapng");
	s->n = n_drows;
}

static void recording_paint(int x0, int y0, int w0, int h0)
{
	char b[24];

	(void)x0, (void)y0, (void)w0, (void)h0;
	if (rec.on) {
		snprintf(b, sizeof(b), "REC %02u:%02u", (unsigned)((now - rec.start_ms) / 60000),
			 (unsigned)((now - rec.start_ms) / 1000 % 60));
		state_chip(W - PANEL_X, b, WB_COLOR_PINK, 1);
	} else {
		state_chip(W - PANEL_X, "SAVED", WB_COLOR_OK, 0);
	}
	panel(PANEL_X, PANEL_Y, PANEL_W, PANEL_H);
	{
		static int top;

		sheet_paint(&recording_s, drows, n_drows, PANEL_X, PANEL_Y + 6, PANEL_W, PANEL_H - 12, &top, 0);
	}
}

/* ---- what BLEak keeps about other devices: watches, pairings, names read over GATT ----------- */

enum { KEPT_NONE, KEPT_WATCH, KEPT_BOND, KEPT_NAMES, KEPT_ENO };
static int kept_kind[DROWS], kept_idx[DROWS];

static void kept_rows(void)
{
	struct drow *r;
	char a[18], t[24];

	n_drows = 0;
	r = srow(WOS_ROW_INFO, ST_HEAD, "WATCHED");
	snprintf(r->value, sizeof(r->value), "%d", n_watches);
	if (!n_watches)
		note(WB_COLOR_PLACEHOLDER, "None", "■ Watch this device… on a device warns when it comes back.");
	for (int i = 0; i < n_watches && n_drows < DROWS - 8; i++) {
		const struct watch *w = &watches[i];

		kept_kind[n_drows] = KEPT_WATCH;
		kept_idx[n_drows] = i;
		r = srow(WOS_ROW_OPEN, ST_REC, w->name);
		snprintf(r->sub, sizeof(r->sub), "%s · %s", ble_addr_str(w->addr, a),
			 w->last_ms ? "seen in this run" : w->seen_us ? "not seen in this run" : "never seen yet");
		snprintf(r->value, sizeof(r->value), "%s", w->last_ms ? ble_seen(now - w->last_ms, t) : "");
	}
	r = srow(WOS_ROW_INFO, ST_HEAD, "PAIRED");
	snprintf(r->value, sizeof(r->value), "%d", ble_n_bonds);
	if (!ble_n_bonds)
		note(WB_COLOR_PLACEHOLDER, "None", "✕ on the GATT screen pairs and keeps a device's keys.");
	for (int i = 0; i < ble_n_bonds && n_drows < DROWS - 3; i++) {
		const struct bond *b = &ble_bonds[i];
		int k = ble_known_of(b->addr, b->raw_type);
		time_t at = (time_t)(b->at_us / 1000000);
		struct tm tm;

		kept_kind[n_drows] = KEPT_BOND;
		kept_idx[n_drows] = i;
		r = srow(WOS_ROW_OPEN, ST_REC, k >= 0 ? (ble_known[k].name[0] ? ble_known[k].name : ble_known[k].model) :
			 ble_addr_str(b->addr, a));
		localtime_r(&at, &tm);
		strftime(t, sizeof(t), "%d %b %H:%M", &tm);
		snprintf(r->sub, sizeof(r->sub), "%s · %s%s · since %s", ble_addr_str(b->addr, a),
			 b->sc ? "LE Secure Connections" : "legacy", b->authenticated ? " · MITM" : "", t);
	}
	r = srow(WOS_ROW_INFO, ST_HEAD, "ENOCEAN KEYS");
	snprintf(r->value, sizeof(r->value), "%d", eno_n_keys);
	if (!eno_n_keys)
		note(WB_COLOR_PLACEHOLDER, "None", "Learned from commissioning telegrams, or ■ › EnOcean key… on a device.");
	for (int i = 0; i < eno_n_keys && n_drows < DROWS - 3; i++) {
		const struct eno_key *e = &eno_keys[i];
		struct dev *d = ble_find(e->addr, 1, 0, now);
		time_t at = (time_t)(e->at_us / 1000000);
		struct tm tm;

		kept_kind[n_drows] = KEPT_ENO;
		kept_idx[n_drows] = i;
		r = srow(WOS_ROW_OPEN, ST_REC, ble_addr_str(e->addr, a));
		localtime_r(&at, &tm);
		strftime(t, sizeof(t), "%d %b %H:%M", &tm);
		snprintf(r->sub, sizeof(r->sub), "%s · %s %s%s", eno_device(e->addr) ? eno_device(e->addr) : "EnOcean",
			 e->learned ? "learned" : "typed", t, d ? " · in the list" : "");
	}
	r = srow(WOS_ROW_INFO, ST_HEAD, "NAMES READ OVER GATT");
	snprintf(r->value, sizeof(r->value), "%d", ble_n_known);
	kept_kind[n_drows] = ble_n_known ? KEPT_NAMES : KEPT_NONE;
	r = srow(ble_n_known ? WOS_ROW_OPEN : WOS_ROW_INFO, ST_REC, ble_n_known ? "Forget them all…" : "None");
	snprintf(r->sub, sizeof(r->sub), "Kept per address; Identify and connecting add to them");
	for (int i = n_drows; i < DROWS; i++)
		kept_kind[i] = KEPT_NONE;
}

/* the focus on the first row that opens something: the headings and "None" take no Enter */
static void kept_focus(void)
{
	kept_rows();
	kept_s.focus = 0;
	for (int i = 0; i < n_drows; i++)
		if (drows[i].kind != WOS_ROW_INFO) {
			kept_s.focus = i;
			return;
		}
}

static void kept_row(int i, wos_row *r)
{
	kept_rows();
	dev_row(i, r);
}

static int kept_at;

static void kept_forget_done(int c)
{
	char b[80];

	if (c != 1)
		return;
	switch (kept_kind[kept_at]) {
	case KEPT_WATCH:
		snprintf(b, sizeof(b), "Not watching %s any more", watches[kept_idx[kept_at]].name);
		watch_remove(kept_idx[kept_at]);
		if (watch_path())
			watch_save(watch_path());
		break;
	case KEPT_BOND:
		snprintf(b, sizeof(b), "Pairing forgotten here");
		ble_bond_forget(kept_idx[kept_at]);
		break;
	case KEPT_ENO:
		snprintf(b, sizeof(b), "EnOcean key forgotten");
		eno_key_forget(kept_idx[kept_at]);
		eno_save();
		break;
	case KEPT_NAMES:
		snprintf(b, sizeof(b), "%d names forgotten", ble_n_known);
		ble_n_known = 0;
		for (int i = 0; i < ble_n_devs; i++)
			ble_devs[i].known = -1;
		if (known_path())
			known_save(known_path());
		break;
	default:
		return;
	}
	log_line(b);
	wos_message(b);
	kept_focus();
}

static void kept_choose(int i)
{
	static char title[64], body[200];

	kept_rows();
	kept_at = i;
	switch (kept_kind[i]) {
	case KEPT_WATCH:
		snprintf(title, sizeof(title), "Stop watching %s?", watches[kept_idx[i]].name);
		wos_ask(title, "BLEak no longer warns when it comes back.", "Keep watching|Stop watching", 0, 1,
			kept_forget_done);
		break;
	case KEPT_BOND:
		snprintf(title, sizeof(title), "Forget the pairing?");
		snprintf(body, sizeof(body), "BLEak drops the keys of %s. Pairing again may need the device to forget "
			 "them as well.", drows[i].label);
		wos_ask(title, body, "Keep|Forget", 0, 1, kept_forget_done);
		break;
	case KEPT_ENO:
		snprintf(body, sizeof(body), "BLEak no longer checks the telegrams of %s. Its commissioning telegram, "
			 "or its label, gives the key again.", drows[i].label);
		wos_ask("Forget the EnOcean key?", body, "Keep|Forget", 0, 1, kept_forget_done);
		break;
	case KEPT_NAMES:
		snprintf(body, sizeof(body), "BLEak forgets the %d names and models it read from devices over GATT; "
			 "the list names them from their adverts again.", ble_n_known);
		wos_ask("Forget all names?", body, "Keep|Forget all", 0, 1, kept_forget_done);
		break;
	}
}

static void kept_update(wos_screen *s)
{
	kept_rows();
	s->n = n_drows;
	s->choose = kept_choose;
}

static void kept_paint(int x0, int y0, int w0, int h0)
{
	static int top;

	(void)x0, (void)y0, (void)w0, (void)h0;
	kept_rows();
	panel(PANEL_X, PANEL_Y, PANEL_W, PANEL_H);
	sheet_paint(&kept_s, drows, n_drows, PANEL_X + 6, PANEL_Y + 6, PANEL_W - 12, PANEL_H - 12, &top, 0);
}

static const wos_action kept_keys[] = { { WOS_KEY_ENTER, "forget", "Stop watching it, forget its pairing, its EnOcean "
					  "key, or the names" },
					{ 0 } };

static void open_kept(int i)
{
	(void)i;
	kept_focus();
	wos_push(&kept_s);
}

/* the recordings on the card */
static struct rec_entry recs[REC_LIST_MAX];
static int n_recs;
static char data_dir[160];

/* ---- packets: the live ring or a recording's pcapng, filtered; one packet's fields and bytes ----- */

#define PV_ROW		50
#define PV_PITCH	52
#define PV_SCAN		400	/* packets looked at on a tick */
#define HEX_LINES	8

static void pv_changed(void);

static const wos_setting pk_fields[] = {
	{ "pf_dev", "Device", "An address or part of one, or a name; empty shows all", WOS_TEXT, "",
	  .changed = pv_changed },
	{ "pf_adv", "Adverts", 0, WOS_SWITCH, "1", .changed = pv_changed },
	{ "pf_cmd", "HCI commands", 0, WOS_SWITCH, "1", .changed = pv_changed },
	{ "pf_evt", "HCI events", "Besides the adverts", WOS_SWITCH, "1", .changed = pv_changed },
	{ "pf_acl", "ACL and L2CAP", "What is neither ATT nor SMP", WOS_SWITCH, "1", .changed = pv_changed },
	{ "pf_att", "ATT", 0, WOS_SWITCH, "1", .changed = pv_changed },
	{ "pf_smp", "SMP", 0, WOS_SWITCH, "1", .changed = pv_changed },
	{ "pf_from", "From", "HH:MM or HH:MM:SS; empty: from the start", WOS_TEXT, "", .changed = pv_changed },
	{ "pf_to", "To", "HH:MM or HH:MM:SS; empty: to the end", WOS_TEXT, "", .changed = pv_changed },
	{ 0 }
};

static struct {
	int file;		/* a recording, else the live ring */
	char name[64];
	uint32_t *ids;		/* what passes the filter: numbers in the ring, or the file's */
	int n, cap;
	uint32_t next;		/* the next one to look at */
	int indexed;		/* file: read to its end */
	int paused;		/* live: no new packets in the view */
	int top;
	char text[32];		/* typed: in the summary, the fields or the bytes */
	int text_len;
	char find[32];		/* ■ Find…: ✕ goes to the next packet with it */
	/* the filter, from the settings */
	int kinds;		/* bit per DL_ */
	char dev[40];
	int from, to;		/* seconds of the day, -1 none */
	int dev_handle;		/* the device's connection while it lasts, -1 none */
} pv;
static struct pkt pv_pkt;
static struct dec pv_dec;
static int pd_top;
static uint32_t pd_id;		/* the packet shown */
static struct pkt pd_pkt;	/* its copy, decoded */
static struct dec pd_dec;
static int pd_open(int i);
static void packet_notes(const struct pkt *p, const struct dec *d, int field, struct help_note *notes);

static uint32_t layer_colour(int layer, int bad)
{
	static const uint32_t c[DL_N] = { WB_COLOR_CYAN, WB_COLOR_KEY_CLOUD, WB_COLOR_TEXT_MID, WB_COLOR_TEXT_MID,
					  WB_COLOR_KEY_TRIANGLE, WB_COLOR_OK, WB_COLOR_KEY_DIAMOND };

	return bad ? WB_COLOR_ERROR : layer >= 0 && layer < DL_N ? c[layer] : WB_COLOR_TEXT_MID;
}

static int pv_get(uint32_t id, struct pkt *p)
{
	return pv.file ? pkt_file_get((int)id, p) : pkt_live_get(id, p);
}

static const char *pv_time(long long us, char *buf)
{
	time_t s = (time_t)(us / 1000000);
	struct tm tm;

	localtime_r(&s, &tm);
	sprintf(buf, "%02d:%02d:%02d.%03d", tm.tm_hour, tm.tm_min, tm.tm_sec, (int)(us / 1000 % 1000));
	return buf;
}

/* "12:05" or "12:05:30" as seconds of the day; -1 empty or not a time */
static int day_seconds(const char *s)
{
	int h, m, sec = 0, n = sscanf(s, "%d:%d:%d", &h, &m, &sec);

	return n >= 2 && h >= 0 && h < 24 && m >= 0 && m < 60 && sec >= 0 && sec < 60 ? h * 3600 + m * 60 + sec : -1;
}

static int is_hex_text(const char *s)
{
	int digits = 0;

	for (; *s; s++) {
		if (*s == ' ' || *s == ':')
			continue;
		if (!((*s >= '0' && *s <= '9') || (*s >= 'a' && *s <= 'f') || (*s >= 'A' && *s <= 'F')))
			return 0;
		digits++;
	}
	return digits >= 2;
}

/* the text in the packet: its summary, a field, or (hex typed) its bytes */
static int pv_has(const struct pkt *p, const struct dec *d, const char *t)
{
	if (has_text(d->summary, t))
		return 1;
	for (int i = 0; i < d->n; i++)
		if (has_text(d->f[i].value, t) || has_text(d->f[i].label, t))
			return 1;
	if (is_hex_text(t)) {
		char want[32], bytes[2 * PKT_MAX + 1];
		int k = 0;

		for (const char *s = t; *s && k < (int)sizeof(want) - 1; s++)
			if (*s != ' ' && *s != ':')
				want[k++] = *s;
		want[k] = 0;
		for (int i = 0; i < p->len; i++)
			sprintf(bytes + 2 * i, "%02x", p->h4[i]);
		bytes[2 * p->len] = 0;
		return has_text(bytes, want);
	}
	return 0;
}

static int pv_device(const struct dec *d)
{
	char a[18];
	struct dev *v;
	int der;
	char nm[48];

	if (!pv.dev[0])
		return 1;
	if (d->handle >= 0 && d->handle == pv.dev_handle)
		return 1;
	if (!d->has_addr)
		return 0;
	if (has_text(ble_addr_str(d->addr, a), pv.dev))
		return 1;
	v = pv.file ? 0 : ble_find(d->addr, d->addr_type, 0, now);
	return v && has_text(ble_show_name(v, nm, sizeof(nm), &der), pv.dev);
}

static int pv_match(const struct pkt *p, const struct dec *d)
{
	if (!(pv.kinds & 1 << d->layer))
		return 0;
	if (pv.from >= 0 || pv.to >= 0) {
		time_t s = (time_t)(p->us / 1000000);
		struct tm tm;
		int sec;

		localtime_r(&s, &tm);
		sec = tm.tm_hour * 3600 + tm.tm_min * 60 + tm.tm_sec;
		if ((pv.from >= 0 && sec < pv.from) || (pv.to >= 0 && sec > pv.to))
			return 0;
	}
	if (!pv_device(d))
		return 0;
	return !pv.text_len || pv_has(p, d, pv.text);
}

/* the filter again from the settings, and the packets again from the first */
static void pv_rebuild(void)
{
	static const char *const keys[DL_N] = { "pf_adv", "pf_cmd", "pf_evt", "pf_acl", "pf_acl", "pf_att", "pf_smp" };

	pv.kinds = 0;
	for (int i = 0; i < DL_N; i++)
		if (wos_get_int(keys[i], 1))
			pv.kinds |= 1 << i;
	snprintf(pv.dev, sizeof(pv.dev), "%s", wos_get("pf_dev", ""));
	pv.from = day_seconds(wos_get("pf_from", ""));
	pv.to = day_seconds(wos_get("pf_to", ""));
	if (pv.to >= 0 && !strchr(wos_get("pf_to", "") + 3, ':'))
		pv.to += 59;		/* HH:MM is to the end of that minute */
	pv.n = 0;
	pv.next = pv.file ? 0 : pkt_live_first();
	pv.dev_handle = -1;
	pk_s.focus = 0;
	pv.top = 0;
}

static void pv_changed(void)
{
	pv_rebuild();
}

static void pv_add(uint32_t id)
{
	if (pv.n == pv.cap) {
		int c = pv.cap ? pv.cap * 2 : 1024;
		uint32_t *n = realloc(pv.ids, (size_t)c * sizeof(*n));

		if (!n)
			return;
		pv.ids = n;
		pv.cap = c;
	}
	pv.ids[pv.n++] = id;
}

/* on the tick: the file indexed on, new packets looked at, the ones the ring dropped gone */
static void pv_scan(void)
{
	int budget = PV_SCAN, was = pv.n, at_end = pk_s.focus >= pv.n - 1;
	uint32_t end;

	if (wos_top() != &pk_s && wos_top() != &pd_s && wos_top() != &pf_s)
		return;
	if (pv.file && !pv.indexed)
		pv.indexed = pkt_file_index(2000);
	if (!pv.file) {
		int k = 0;

		while (k < pv.n && pv.ids[k] - pkt_live_first() > pkt_live_end() - pkt_live_first())
			k++;
		if (k) {
			memmove(pv.ids, pv.ids + k, (size_t)(pv.n - k) * sizeof(*pv.ids));
			pv.n -= k;
			was -= k;
			pk_s.focus = pk_s.focus > k ? pk_s.focus - k : 0;
			pv.top = pv.top > k ? pv.top - k : 0;	/* the rows in view stay where they are */
		}
		if (pv.next - pkt_live_first() > pkt_live_end() - pkt_live_first())
			pv.next = pkt_live_first();
		/* paused: the ring keeps all it has. With the focus off the newest the newer packets push the older
		 * out, up to the one in focus; once that is the oldest the view stands still */
		if (pv.paused) {
			pkt_live_keep(1, pkt_live_first());
		} else if (pv.n && pk_s.focus < pv.n - 1) {
			pkt_live_keep(1, pv.ids[pk_s.focus]);
			if (pkt_live_missed())
				pv.paused = 1;
		} else {
			pkt_live_keep(0, 0);
		}
		if (pv.paused)
			return;
	}
	end = pv.file ? (uint32_t)pkt_file_count() : pkt_live_end();
	while (budget-- > 0 && pv.next != end) {
		uint32_t id = pv.next++;

		if (pv_get(id, &pv_pkt) < 0)
			continue;
		dec_packet(pv_pkt.h4, pv_pkt.len, &pv_dec);
		if (pv_dec.conn_done && pv.dev[0] && pv_dec.has_addr) {	/* the device's connection from now on */
			char a[18];

			if (has_text(ble_addr_str(pv_dec.addr, a), pv.dev))
				pv.dev_handle = pv_dec.handle;
		}
		if (pv_match(&pv_pkt, &pv_dec))
			pv_add(id);
		if (pv_pkt.h4[0] == 4 && pv_pkt.len > 1 && pv_pkt.h4[1] == 0x05 && pv_dec.handle == pv.dev_handle)
			pv.dev_handle = -1;	/* its disconnection was the last of it */
	}
	if (!pv.file && at_end && pv.n > was)	/* live, the focus on the newest: it stays there */
		pk_s.focus = pv.n - 1;
}

static int pv_filtered(void)
{
	return pv.text_len || pv.dev[0] || pv.kinds != (1 << DL_N) - 1 || pv.from >= 0 || pv.to >= 0;
}

/* the packet filter in words for the bar: "12:05 to 12:10", "ATT only", "3 kinds off" */
static const char *pv_filter_words(char *b, int size)
{
	int off = 0, only = -1, n = 0;

	b[0] = 0;
	for (int i = 0; i < DL_N; i++) {
		if (i == DL_L2CAP)
			continue;	/* goes with ACL */
		if (pv.kinds & 1 << i) {
			n++;
			only = i;
		} else {
			off++;
		}
	}
	if (off && n == 1)
		snprintf(b, (size_t)size, "%s only", dec_layer_name(only));
	else if (off)
		snprintf(b, (size_t)size, "%d kind%s off", off, off == 1 ? "" : "s");
	if (pv.from >= 0 || pv.to >= 0) {
		int k = (int)strlen(b);

		snprintf(b + k, (size_t)(size - k), "%s%02d:%02d to %02d:%02d", k ? " · " : "", pv.from >= 0 ? pv.from / 3600 : 0,
			 pv.from >= 0 ? pv.from / 60 % 60 : 0, pv.to >= 0 ? pv.to / 3600 : 23, pv.to >= 0 ? pv.to / 60 % 60 : 59);
	}
	return b;
}

static int pv_total(void)
{
	return pv.file ? pkt_file_count() : (int)(pkt_live_end() - pkt_live_first());
}

static int pv_busy(void)
{
	return pv.file && (!pv.indexed || pv.next != (uint32_t)pkt_file_count());
}

/* the name of a handle of the connection that is up, from its GATT table */
static const char *handle_name(int conn, int h)
{
	static char buf[40];

	if (pv.file || !gatt.up || conn != gatt.handle)
		return 0;
	for (int i = 0; i < gatt.n_char; i++) {
		const struct gchar *c = &gatt.ch[i];

		if (h == c->value || h == c->decl || (c->cccd && h == c->cccd)) {
			const char *n = char_name(c, buf);

			if (n != buf)
				snprintf(buf, sizeof(buf), "%s", n);
			if (h == c->decl)
				snprintf(buf + strlen(buf), sizeof(buf) - strlen(buf), " declaration");
			if (h == c->cccd)
				snprintf(buf + strlen(buf), sizeof(buf) - strlen(buf), " CCCD");
			return buf;
		}
	}
	return 0;
}

static void open_packets(int file, const char *name, const char *dev)
{
	char path[256];

	pkt_file_close();
	memset(pv.text, 0, sizeof(pv.text));
	pv.text_len = 0;
	pv.paused = 0;
	pkt_live_keep(0, 0);
	pv.file = file;
	pv.indexed = 0;
	snprintf(pv.name, sizeof(pv.name), "%s", name ? name : "");
	if (file) {
		snprintf(path, sizeof(path), "%s/%s.pcapng", data_dir, name);
		if (pkt_file_open(path) < 0) {
			wos_message("Cannot read its pcapng");
			return;
		}
	}
	for (const wos_setting *f = pk_fields; f->key; f++)	/* each opening starts with every kind, all the time */
		wos_set(f->key, f->def);
	wos_set("pf_dev", dev ? dev : "");
	pv_rebuild();
	if (!file && pv.dev[0] && gatt.up && !memcmp(gatt.addr, dev_addr, 6))
		pv.dev_handle = gatt.handle;	/* the connection that is up, though its start left the ring */
	pv_scan();
	if (!file)
		pk_s.focus = pv.n ? pv.n - 1 : 0;
	wos_push(&pk_s);
}

static void opt_packets(int i)
{
	(void)i;
	open_packets(0, 0, 0);
}

/* the list of packets */

static void pk_row(int i, wos_row *r)
{
	static char label[128], sub[96], value[16];
	char t[16];

	if (!pv.n || i >= pv.n || pv_get(pv.ids[i], &pv_pkt) < 0) {
		static char lab[96];

		if (pv_busy()) {
			r->label = "Reading…";
			r->sub = "";
		} else if (pv_filtered()) {
			snprintf(lab, sizeof(lab), "No packets%s%s match%s%s%s", pv.dev[0] ? " of " : "", pv.dev,
				 pv.text_len ? " \"" : "", pv.text, pv.text_len ? "\"" : "");
			r->label = lab;
			r->sub = pv.text_len ? "Esc clears the text; ■ › Show all clears the filter too." :
				 "■ › Show all clears the filter.";
		} else {
			r->label = "No packets yet";
			r->sub = "Every HCI packet BLEak sends and gets shows here";
		}
		r->kind = WOS_ROW_INFO;
		return;
	}
	dec_packet(pv_pkt.h4, pv_pkt.len, &pv_dec);
	snprintf(label, sizeof(label), "%s", pv_dec.summary);
	snprintf(sub, sizeof(sub), "%s · %s · %s", pv_time(pv_pkt.us, t), pv_pkt.in ? "in" : "out", pv_dec.tag);
	snprintf(value, sizeof(value), "%d B", pv_pkt.len);
	r->label = label;
	r->sub = sub;
	r->value = value;
	r->kind = WOS_ROW_OPEN;
}

static void pk_choose(int i)
{
	if (pd_open(i) < 0)
		return;
	if (!pv.file)
		pv.paused = 1;		/* the list as it was when you come back */
	pd_top = 0;
	pd_s.focus = 0;
	wos_push(&pd_s);
}

static int pk_key(int code, int ch)
{
	if (code == WOS_KEY_ESC && pv.text_len) {
		pv.text_len = 0;
		pv.text[0] = 0;
		pv_rebuild();
		return 1;
	}
	if (code == WOS_KEY_BACKSPACE && pv.text_len) {
		pv.text[--pv.text_len] = 0;
		pv_rebuild();
		return 1;
	}
	if ((ch > ' ' || (ch == ' ' && pv.text_len)) && ch < 0x7f && pv.text_len < (int)sizeof(pv.text) - 1 &&
	    code != WOS_KEY_ENTER) {
		pv.text[pv.text_len++] = (char)ch;
		pv.text[pv.text_len] = 0;
		pv_rebuild();
		return 1;
	}
	return 0;
}

static void pk_follow(int arg)
{
	(void)arg;
	pv.paused = !pv.paused;
	if (!pv.paused) {
		pkt_live_keep(0, 0);
		pk_s.focus = pv.n ? pv.n - 1 : 0;
	}
}

/* a device's packets from now on (live) or in the recording: the filter on its address */
static void follow_device(const uint8_t *addr)
{
	char a[18];

	wos_set("pf_dev", ble_addr_str(addr, a));
	pv_rebuild();
	pv.paused = 0;
	pkt_live_keep(0, 0);
}

static void pk_device(int i)
{
	if (i < 0 || i >= pv.n || pv_get(pv.ids[i], &pv_pkt) < 0)
		return;
	dec_packet(pv_pkt.h4, pv_pkt.len, &pv_dec);
	if (!pv_dec.has_addr) {
		wos_message("This packet names no device");
		return;
	}
	follow_device(pv_dec.addr);
}

/* ■ Save these packets…: the list as it is, a pcapng beside the recordings */
static int save_get(int i, int *in, const uint8_t **h4, int *len, long long *us)
{
	if (pv_get(pv.ids[i], &pv_pkt) < 0)
		return -1;
	*in = pv_pkt.in;
	*h4 = pv_pkt.h4;
	*len = pv_pkt.len;
	*us = pv_pkt.us;
	return 0;
}

static const char *save_done(const char *name)
{
	char path[256], b[96];
	struct stat st;

	if (!name[0] || strchr(name, '/') || name[0] == '.')
		return "A name without / that does not start with a dot";
	if (!wos_path(WOS_DATA, "", data_dir, sizeof(data_dir)))
		return "There is no SD card";
	mkdir(data_dir, 0755);
	snprintf(path, sizeof(path), "%s/%s.pcapng", data_dir, name);
	if (!stat(path, &st))
		return "There is a recording with that name";
	if (rec_save_packets(path, pv.n, save_get) < 0)
		return "Could not write it to the card";
	snprintf(b, sizeof(b), "Saved %d packet%s as %s.pcapng", pv.n, pv.n == 1 ? "" : "s", name);
	wos_message(b);
	log_line(b);
	return 0;
}

static void pk_save(int i)
{
	static char name[64], body[160];
	time_t t = time(0);
	struct tm tm;

	(void)i;
	if (!pv.n) {
		wos_message("No packets in the list");
		return;
	}
	localtime_r(&t, &tm);
	strftime(name, sizeof(name), "packets-%Y%m%d-%H%M%S", &tm);
	snprintf(body, sizeof(body), "The %d packet%s in the list, as they are filtered, as a pcapng on the SD card "
		 "beside the recordings. Wireshark opens it.", pv.n, pv.n == 1 ? "" : "s");
	wos_ask_text_as("Save these packets", body, name, "save", save_done);
}

/* the next packet after the focus with the text found (■ Find…) */
static void pk_find_next(int arg)
{
	(void)arg;
	for (int i = pk_s.focus + 1; i < pv.n; i++) {
		if (pv_get(pv.ids[i], &pv_pkt) < 0)
			continue;
		dec_packet(pv_pkt.h4, pv_pkt.len, &pv_dec);
		if (pv_has(&pv_pkt, &pv_dec, pv.find)) {
			pk_s.focus = i;
			pv.paused = 1;
			return;
		}
	}
	wos_message("Not found further on");
}

static const char *find_done(const char *text)
{
	snprintf(pv.find, sizeof(pv.find), "%s", text);
	if (pv.find[0])
		pk_find_next(0);
	return 0;
}

static void pk_find(int i)
{
	(void)i;
	wos_ask_text_as("Find", "Text in the summary or a field, or bytes in hex (\"2a19\"). ✕ goes to the next one; the "
			"rest stay in view.", pv.find, "find", find_done);
}

static void pk_filter(int i)
{
	(void)i;
	pf_s.focus = 0;
	wos_push(&pf_s);
}

static void pk_clear_filter(int i)
{
	(void)i;
	for (const wos_setting *s = pk_fields; s->key; s++)
		wos_set(s->key, s->def);
	pv.text_len = 0;
	pv.text[0] = 0;
	pv_rebuild();
}

static void pk_cleared(int c)
{
	if (c != 1)
		return;
	pkt_live_clear();
	pv_rebuild();
	wos_message("The packet view is empty");
}

static void pk_clear(int i)
{
	static char body[120];

	(void)i;
	snprintf(body, sizeof(body), "%d packets go from memory. Only a recording keeps them.", pv_total());
	wos_ask("Clear the packet view?", body, "Keep|Clear", 0, 1, pk_cleared);
}

static const wos_action pk_menu_live[] = {
	{ 1, "Follow this device", 0, pk_device }, { 1, "Filter…", 0, pk_filter }, { 1, "Find…", 0, pk_find },
	{ 1, "Show all", 0, pk_clear_filter }, { 1, "Save these packets…", 0, pk_save, 0, WOS_SEP },
	{ 1, "Clear the packet view…", 0, pk_clear, 0, WOS_DANGER }, { 0 }
};
static const wos_action pk_menu_file[] = {
	{ 1, "Only this device's packets", 0, pk_device }, { 1, "Filter…", 0, pk_filter }, { 1, "Find…", 0, pk_find },
	{ 1, "Show all", 0, pk_clear_filter }, { 1, "Save these packets…", 0, pk_save, 0, WOS_SEP }, { 0 }
};
/* the keys: ▲ pause or follow (live), ✕ next only when ■ Find… has something to look for */
static wos_action pk_keys[4];

static void build_pk_keys(void)
{
	int k = 0;

	pk_keys[k++] = (wos_action){ WOS_KEY_ENTER, "open", "The packet: its fields and bytes" };
	if (!pv.file)
		pk_keys[k++] = (wos_action){ WOS_KEY_MAIN, pv.paused ? "follow" : "pause",
					     "Hold the view, or follow the newest again", pk_follow };
	if (pv.find[0])
		pk_keys[k++] = (wos_action){ WOS_KEY_SECOND, "next", "The next packet with what ■ Find… looks for",
					     pk_find_next };
	pk_keys[k] = (wos_action){ 0 };
}

static void pk_update(wos_screen *s)
{
	static char eb[96], right[40];

	pv_scan();
	s->n = pv.n ? pv.n : 1;
	if (s->focus >= s->n)
		s->focus = s->n - 1;
	s->title = "Packets";
	{
		char who[48] = "";
		uint8_t a[6];
		struct dev *d = pv.dev[0] && ble_parse_addr(pv.dev, a) ? ble_find(a, 1, 0, now) : 0;
		int der;

		if (!d && pv.dev[0] && ble_parse_addr(pv.dev, a))
			d = ble_find(a, 0, 0, now);
		if (d)
			ble_show_name(d, who, sizeof(who), &der);
		else
			snprintf(who, sizeof(who), "%s", pv.dev);
		if (pv.file)
			snprintf(eb, sizeof(eb), "%.30s%s%s › PACKETS", pv.name, who[0] ? " › " : "", who);
		else
			snprintf(eb, sizeof(eb), "%s%sPACKETS · LIVE", who[0] ? who : "BLEAK", " › ");
	}
	for (char *p = eb; *p; p++)
		*p = (char)(*p >= 'a' && *p <= 'z' ? *p - 32 : *p);
	s->eyebrow = eb;
	if (pv_busy())
		snprintf(right, sizeof(right), "Reading · %u", (unsigned)pv.next);
	else if (pv.n)
		snprintf(right, sizeof(right), "%d / %d", s->focus + 1, pv.n);
	else
		right[0] = 0;
	s->title_right = right;
	build_pk_keys();
	s->actions = pk_keys;
	s->menu = pv.file ? pk_menu_file : pk_menu_live;
	s->choose = pv.n ? pk_choose : 0;
	s->esc = pv.text_len ? "clear" : 0;
	{
		static struct help_note notes[3];

		notes[0] = (struct help_note){ 0 };
		if (pv.n && s->focus < pv.n && pv_get(pv.ids[s->focus], &pv_pkt) == 0) {
			dec_packet(pv_pkt.h4, pv_pkt.len, &pv_dec);
			packet_notes(&pv_pkt, &pv_dec, -1, notes);
		}
		s->notes = notes;
	}
}

static void pk_paint_row(int x, int y, int w, int i, int on)
{
	char t[16], line[96], sub[128];
	uint32_t c;
	int e;

	if (pv_get(pv.ids[i], &pv_pkt) < 0)
		return;
	dec_packet(pv_pkt.h4, pv_pkt.len, &pv_dec);
	c = layer_colour(pv_dec.layer, pv_dec.bad);
	if (on)
		box(x, y, w, PV_ROW, WB_SQUARE, WB_COLOR_CYAN, 56, WB_COLOR_CYAN, 2, &GLOW_FOCUS);
	fill(x + 4, y + 8, 3, PV_ROW - 16, c);			/* the layer's colour, as a stripe */
	e = tag_chip(x + 16, y + 6, pv_dec.tag, c);
	e = text(&f_ui18, x + 16 + e + 10, y + 4, wb_fit(&f_ui18, pv_dec.summary, w - e - 40, line, sizeof(line)),
		 pv_dec.bad ? WB_COLOR_ERROR : WB_COLOR_TEXT_HI, 0);
	if (!pv.file && pv_dec.has_addr) {	/* the device's name, when the packet does not carry it */
		struct dev *d = ble_find(pv_dec.addr, pv_dec.addr_type, 0, now);
		char nm[48];
		int der;

		if (d && !strstr(pv_dec.summary, ble_show_name(d, nm, sizeof(nm), &der)) && e < x + w - 60) {
			char extra[64];

			snprintf(extra, sizeof(extra), " · %s", nm);
			text(&f_ui18, e, y + 4, wb_fit(&f_ui18, extra, x + w - 16 - e, line, sizeof(line)), WB_COLOR_TEXT_MID, 0);
		}
	}
	snprintf(sub, sizeof(sub), "%s  %s  #%u  %d B", pv_time(pv_pkt.us, t), pv_pkt.in ? "← in" : "→ out",
		 (unsigned)pv.ids[i], pv_pkt.len);
	text(&f_mono13, x + 16, y + 30, sub, WB_COLOR_PLACEHOLDER, 0);
}

static void pk_paint(int x0, int y0, int w0, int h0)
{
	int x = PANEL_X, y = PANEL_Y, w = PANEL_W, ry = y + 46 + 4, fit = (PANEL_H - 46 - 8) / PV_PITCH;
	char b[96];

	(void)x0, (void)y0, (void)w0, (void)h0;
	if (!pv.file)
		state_chip(W - PANEL_X, pv.paused ? "PAUSED" : "LIVE", pv.paused ? WB_COLOR_TEXT_MID : WB_COLOR_PINK,
			   !pv.paused);
	panel(x, y, w, PANEL_H);
	{
		int cy = y + 23, tx = x + 16 + 20 + 10;

		box(x + 18, cy - 8, 13, 13, 6, 0, 0, WB_COLOR_CYAN, 2, 0);
		fill(x + 30, cy + 4, 2, 6, WB_COLOR_CYAN);
		fill(x + 31, cy + 6, 4, 2, WB_COLOR_CYAN);
		if (pv.text_len) {
			int e = text(&f_ui18, tx, text_top(&f_ui18, cy), pv.text, WB_COLOR_TEXT_HI, 0);

			fill(e + 2, cy - 11, 2, 22, WB_COLOR_CYAN);
		} else {
			text(&f_ui18, tx, text_top(&f_ui18, cy), "Type to filter", WB_COLOR_PLACEHOLDER, 0);
		}
		if (pv_busy()) {
			snprintf(b, sizeof(b), "reading · %u", (unsigned)pv.next);
		} else {
			char fw[48];

			pv_filter_words(fw, sizeof(fw));
			if (pv.find[0])
				snprintf(b, sizeof(b), "find: %.16s · %d of %d", pv.find, pv.n, pv_total());
			else if (fw[0])
				snprintf(b, sizeof(b), "%s · %d of %d", fw, pv.n, pv_total());
			else if (pv_filtered())
				snprintf(b, sizeof(b), "%d of %d", pv.n, pv_total());
			else
				snprintf(b, sizeof(b), "%d packet%s", pv.n, pv.n == 1 ? "" : "s");
			if (!pv.file && pkt_live_missed())	/* held: what came meanwhile is not kept */
				snprintf(b + strlen(b), sizeof(b) - strlen(b), " · %u missed", (unsigned)pkt_live_missed());
		}
		text(&f_mono13, x + w - 16 - text_w(&f_mono13, b, 0), text_top(&f_mono13, cy), b,
		     pv_filtered() || pv.find[0] ? WB_COLOR_CYAN : WB_COLOR_PLACEHOLDER, 0);
		fill(x + 1, y + 46, w - 2, 1, LINE_FAINT);
	}
	if (!pv.n) {
		wos_row r = { 0 };

		pk_row(0, &r);
		text(&f_ui22, x + 24, ry + 16, r.label, WB_COLOR_TEXT_HI, 0);
		text_k(&f_ui16, x + 24, ry + 50, r.sub, WB_COLOR_PLACEHOLDER);
		return;
	}
	if (pk_s.focus < pv.top)
		pv.top = pk_s.focus;
	if (pk_s.focus >= pv.top + fit)
		pv.top = pk_s.focus - fit + 1;
	if (pv.top > pv.n - fit)
		pv.top = pv.n - fit;
	if (pv.top < 0)
		pv.top = 0;
	for (int i = pv.top; i < pv.n && i < pv.top + fit; i++)
		pk_paint_row(x + 6, ry + (i - pv.top) * PV_PITCH, w - 12, i, i == pk_s.focus);
	if (pv.n > fit)
		scrollbar(x + w + 9, y + 46, PANEL_H - 46, pv.n * PV_PITCH, fit * PV_PITCH, pv.top * PV_PITCH);
}

/* one packet: its fields, layer by layer, and its bytes with the field in focus marked */

/* where the packet shown is in the list: the first place at or after it; *found when it is there */
static int pd_place(int *found)
{
	int lo = 0, hi = pv.n;

	while (lo < hi) {		/* the numbers go up */
		int mid = (lo + hi) / 2;

		if (pv.ids[mid] < pd_id)
			lo = mid + 1;
		else
			hi = mid;
	}
	*found = lo < pv.n && pv.ids[lo] == pd_id;
	return lo;
}

/* the packet at i in the list, copied: it stays on the screen when the ring drops it */
static int pd_open(int i)
{
	if (i < 0 || i >= pv.n || pv_get(pv.ids[i], &pd_pkt) < 0)
		return -1;
	pd_id = pv.ids[i];
	dec_packet(pd_pkt.h4, pd_pkt.len, &pd_dec);
	if (!pv.file && pd_dec.has_addr) {	/* the summary with the device's name */
		struct dev *d = ble_find(pd_dec.addr, pd_dec.addr_type, 0, now);
		char nm[48];
		int der;

		if (d && !strstr(pd_dec.summary, ble_show_name(d, nm, sizeof(nm), &der)))
			snprintf(pd_dec.summary + strlen(pd_dec.summary), sizeof(pd_dec.summary) - strlen(pd_dec.summary),
				 " · %s", nm);
	}
	return 0;
}

static void pd_row(int i, wos_row *r)
{
	static char label[48], value[100], hexl[64];

	if (i < pd_dec.n) {
		const struct dfield *f = &pd_dec.f[i];

		snprintf(label, sizeof(label), "%*s%s", 2 * f->depth, "", f->label);
		snprintf(value, sizeof(value), "%s", f->value);
		r->label = label;
		r->value = value;
		r->kind = WOS_ROW_PLAIN;
		return;
	}
	i -= pd_dec.n;
	{
		int k = 0;

		for (int b = 16 * i; b < 16 * i + 16 && b < pd_pkt.len; b++)
			k += snprintf(hexl + k, sizeof(hexl) - (size_t)k, b % 16 ? " %02X" : "%02X", pd_pkt.h4[b]);
		snprintf(label, sizeof(label), "%04x", 16 * i);
		r->label = label;
		r->value = hexl;
		r->kind = WOS_ROW_INFO;
	}
}

/* ← →: the packet before or after it in the list; from one the ring dropped, → goes to the oldest left */
static void pd_step(int d)
{
	int found, at;

	pv_scan();
	at = pd_place(&found);
	at = d < 0 ? at - 1 : found ? at + 1 : at;
	while (at >= 0 && at < pv.n && pd_open(at) < 0)	/* the ring dropped it since */
		at += d < 0 ? -1 : 1;
	if (at < 0 || at >= pv.n)
		return;
	pk_s.focus = at;
	pd_s.focus = 0;
	pd_top = 0;
}

static int pd_adjust(int i, int step)
{
	(void)i;
	pd_step(step);
	return 1;
}

static const wos_action pd_keys[] = {
	{ WOS_KEY_LEFTRIGHT, "packet", "The one before or after it in the list" },
	{ 0 }
};

/* ■ on a packet: only its device's packets, find its focused field's bytes, write it to the log */
static void pd_device(int i)
{
	(void)i;
	if (!pd_dec.has_addr) {
		wos_message("This packet names no device");
		return;
	}
	wos_pop();
	follow_device(pd_dec.addr);
}

static void pd_find(int i)
{
	int k = 0, found;

	(void)i;
	if (pd_s.focus >= pd_dec.n)
		return;
	for (int b = pd_dec.f[pd_s.focus].off; b < pd_dec.f[pd_s.focus].off + pd_dec.f[pd_s.focus].len && k < 30; b++)
		k += snprintf(pv.find + k, sizeof(pv.find) - (size_t)k, "%02x", pd_pkt.h4[b]);
	pk_s.focus = pd_place(&found);
	if (pk_s.focus >= pv.n)
		pk_s.focus = pv.n ? pv.n - 1 : 0;
	wos_pop();
	pk_find_next(0);
}

static void pd_log(int i)
{
	char line[WOS_LOG_LEN];

	(void)i;
	snprintf(line, sizeof(line), "#%u %s", (unsigned)pd_id, pd_dec.summary);
	wos_log(line);
	for (int k = 0; k < pd_dec.n; k++) {
		snprintf(line, sizeof(line), "%*s%s: %s", 2 * pd_dec.f[k].depth, "", pd_dec.f[k].label, pd_dec.f[k].value);
		wos_log(line);
	}
	wos_message("Written to the log (○)");
}

static const wos_action pd_menu_live[] = {
	{ 1, "Follow this device", 0, pd_device }, { 1, "Find these bytes", 0, pd_find },
	{ 1, "Write it to the log", 0, pd_log }, { 0 }
};
static const wos_action pd_menu_file[] = {
	{ 1, "Only this device's packets", 0, pd_device }, { 1, "Find these bytes", 0, pd_find },
	{ 1, "Write it to the log", 0, pd_log }, { 0 }
};

/* the help's notes on a packet: what it is and does, and the field in focus */
static void packet_notes(const struct pkt *p, const struct dec *d, int field, struct help_note *notes)
{
	static char why[900], fwhy[700], head[48];
	int k = 0;

	ex_packet(p->h4, p->len, p->in, d, why, sizeof(why));
	notes[k++] = (struct help_note){ field < 0 ? "THE PACKET IN FOCUS" : "THIS PACKET", why };
	if (field >= 0 && field < d->n) {
		snprintf(head, sizeof(head), "THE FIELD IN FOCUS · %s", d->f[field].label);
		for (char *c = head; *c; c++)
			*c = (char)(*c >= 'a' && *c <= 'z' ? *c - 32 : *c);
		ex_field(p->h4, p->len, d, field, fwhy, sizeof(fwhy));
		notes[k++] = (struct help_note){ head, fwhy };
	}
	notes[k] = (struct help_note){ 0 };
}

static void pd_update(wos_screen *s)
{
	static char eb[64], right[32], title[48];
	static struct help_note notes[3];
	char t[16];
	int found, at;

	pv_scan();			/* the list goes on: new packets in, the ones the ring dropped out */
	at = pd_place(&found);
	s->n = pd_dec.n + (pd_pkt.len + 15) / 16;
	if (s->focus >= pd_dec.n)
		s->focus = pd_dec.n ? pd_dec.n - 1 : 0;
	snprintf(eb, sizeof(eb), "PACKETS › %s · %s", pv_time(pd_pkt.us, t), pd_pkt.in ? "IN" : "OUT");
	snprintf(title, sizeof(title), "%s #%u", pd_dec.tag, (unsigned)pd_id);
	if (found)
		snprintf(right, sizeof(right), "%d / %d", at + 1, pv.n);
	else if (!pv.file && pd_id - pkt_live_first() > pkt_live_end() - pkt_live_first())
		snprintf(right, sizeof(right), "gone from the ring");
	else
		snprintf(right, sizeof(right), "not in the list");
	s->eyebrow = eb;
	s->title = title;
	s->title_right = right;
	s->menu = pv.file ? pd_menu_file : pd_menu_live;
	packet_notes(&pd_pkt, &pd_dec, s->focus, notes);
	s->notes = notes;
}

static void pd_paint(int x0, int y0, int w0, int h0)
{
	int x = PANEL_X, y = PANEL_Y, w = PANEL_W, hex_h = 22 + HEX_LINES * 20 + 12, fy = y + 8;
	int fh = PANEL_H - hex_h - 8, pitch = 34, fit = fh / pitch, lines = 0, from = 0, to = 0;
	char line[160], b[100];

	(void)x0, (void)y0, (void)w0, (void)h0;
	panel(x, y, w, PANEL_H);
	/* the summary over the fields */
	text(&f_ui16, x + 16, fy, wb_fit(&f_ui16, pd_dec.summary, w - 32, line, sizeof(line)),
	     layer_colour(pd_dec.layer, pd_dec.bad), 0);
	fy += 26;
	fit = (fh - 26) / pitch;
	if (pd_s.focus < pd_top)
		pd_top = pd_s.focus;
	if (pd_s.focus >= pd_top + fit)
		pd_top = pd_s.focus - fit + 1;
	for (int i = pd_top; i < pd_dec.n && i < pd_top + fit; i++) {
		const struct dfield *f = &pd_dec.f[i];
		int ry = fy + (i - pd_top) * pitch, tx = x + 16 + 18 * f->depth, lw;
		int head = f->depth == 1 && (!strcmp(f->label, "ATT") || !strcmp(f->label, "SMP") ||
					     !strcmp(f->label, "LE signalling"));
		uint32_t lc = head ? layer_colour(pd_dec.layer, 0) : WB_COLOR_TEXT_MID;

		if (i == pd_s.focus)
			box(x + 6, ry - 2, w - 12, pitch - 2, WB_SQUARE, WB_COLOR_CYAN, 56, WB_COLOR_CYAN, 2, &GLOW_FOCUS);
		lw = text(&f_ui16, tx, ry + 5, f->label, lc, 0) - tx;
		text(&f_mono13, tx + (lw > 180 ? lw + 12 : 192 - 18 * f->depth), ry + 8,
		     wb_fit(&f_mono13, f->value, w - (tx - x) - 220, b, sizeof(b)), WB_COLOR_TEXT_HI, 0);
	}
	if (pd_dec.n > fit)
		scrollbar(x + w + 9, y + 34, fh - 26, pd_dec.n * pitch, fit * pitch, pd_top * pitch);
	/* the bytes, the field in focus marked */
	{
		int hy = y + PANEL_H - hex_h, rows = (pd_pkt.len + 15) / 16, first;
		const struct dfield *f = pd_s.focus < pd_dec.n ? &pd_dec.f[pd_s.focus] : 0;
		int cw = text_w(&f_mono13, "00 ", 0), hx = x + 16 + text_w(&f_mono13, "0000  ", 0);

		fill(x + 1, hy, w - 2, 1, LINE_FAINT);
		if (f) {
			from = f->off;
			to = f->off + f->len;
		}
		first = f && from / 16 >= HEX_LINES ? from / 16 - HEX_LINES / 2 : 0;
		if (first > rows - HEX_LINES)
			first = rows - HEX_LINES > 0 ? rows - HEX_LINES : 0;
		snprintf(line, sizeof(line), "BYTES · %d", pd_pkt.len);
		text(&f_mono13, x + 16, hy + 6, line, WB_COLOR_PLACEHOLDER, 24);
		if (f) {
			snprintf(line, sizeof(line), "%s: %d byte%s at %d", f->label, f->len, f->len == 1 ? "" : "s", f->off);
			text(&f_mono13, x + w - 16 - text_w(&f_mono13, line, 0), hy + 6, line, WB_COLOR_CYAN, 0);
		}
		for (int r = first; r < rows && lines < HEX_LINES; r++, lines++) {
			int ly = hy + 26 + lines * 20, k = 0;

			snprintf(line, sizeof(line), "%04x", 16 * r);
			text(&f_mono13, x + 16, ly, line, WB_COLOR_PLACEHOLDER, 0);
			for (int c = 0; c < 16 && 16 * r + c < pd_pkt.len; c++) {
				int at = 16 * r + c, on = at >= from && at < to;

				if (on)
					box(hx + c * cw - 2, ly - 1, cw - 1, 18, 2, WB_COLOR_CYAN, 70, 0, 0, 0);
				snprintf(line, sizeof(line), "%02X", pd_pkt.h4[at]);
				text(&f_mono13, hx + c * cw, ly, line, on ? WB_COLOR_TEXT_HI : WB_COLOR_TEXT_MID, 0);
				b[k++] = pd_pkt.h4[at] >= 0x20 && pd_pkt.h4[at] < 0x7F ? (char)pd_pkt.h4[at] : '.';
			}
			b[k] = 0;
			text(&f_mono13, hx + 16 * cw + 12, ly, b, WB_COLOR_PLACEHOLDER, 0);
		}
	}
}

/* the filter form */

static const wos_action pf_keys[] = {
	{ WOS_KEY_ENTER, "switch", "Switch a filter, or type in a field" },
	{ WOS_KEY_MAIN, "reset", "Every packet again", pk_clear_filter },
	{ 0 }
};

static void pf_update(wos_screen *s)
{
	static char right[32];

	pv_scan();
	snprintf(right, sizeof(right), "%d shown", pv.n);
	s->title_right = right;
}

static void recs_load(void)
{
	n_recs = wos_path(WOS_DATA, "", data_dir, sizeof(data_dir)) ? rec_find(data_dir, recs, REC_LIST_MAX) : 0;
}

static void open_recordings(int i)
{
	(void)i;
	recs_load();
	recs_s.focus = 0;
	wos_push(&recs_s);
}

static void recs_row(int i, wos_row *r)
{
	static char sub[96], value[24];
	char f[40], t[24];
	struct tm tm;
	time_t m;

	if (!n_recs) {
		r->label = "No recordings yet";
		r->sub = "■ Start recording… on the list makes one";
		r->kind = WOS_ROW_INFO;
		return;
	}
	if (i < 0 || i >= n_recs)
		return;
	m = (time_t)recs[i].mtime;
	localtime_r(&m, &tm);
	strftime(t, sizeof(t), "%d %b %H:%M", &tm);
	snprintf(sub, sizeof(sub), "%s · %s", t, formats_text(recs[i].formats, f, sizeof(f)));
	human_bytes(recs[i].bytes, value, sizeof(value));
	r->label = recs[i].name;
	r->sub = sub;
	r->value = value;
	r->kind = WOS_ROW_OPEN;
}

static void recs_choose(int i)
{
	if (i >= 0 && i < n_recs)
		open_recording_named(recs[i].name);
}

static void recs_deleted(int c)
{
	int i = recs_s.focus;

	if (c != 1 || i < 0 || i >= n_recs)
		return;
	if (rec.on && !strcmp(rec.name, recs[i].name)) {
		wos_message("It is recording: stop it first");
		return;
	}
	{
		char b[96];

		snprintf(b, sizeof(b), "Deleted %s", recs[i].name);
		rec_delete(data_dir, recs[i].name);
		log_line(recs[i].name);
		recs_load();
		if (recs_s.focus >= n_recs)
			recs_s.focus = n_recs ? n_recs - 1 : 0;
		wos_message(b);
	}
}

static void recs_delete(int i)
{
	static char body[120];

	if (i < 0 || i >= n_recs)
		return;
	snprintf(body, sizeof(body), "%s: its pcapng, CSV and JSON lines go from the card.", recs[i].name);
	wos_ask("Delete the recording?", body, "Keep|Delete", 0, 1, recs_deleted);
}

static void recs_packets(int i)
{
	if (i >= 0 && i < n_recs && (recs[i].formats & REC_PCAP))
		open_packets(1, recs[i].name, 0);
	else
		wos_message("No pcapng in this recording");
}

static const wos_action recs_menu[] = {
	{ 1, "Packets", 0, recs_packets }, { 1, "Delete…", 0, recs_delete, 0, WOS_SEP | WOS_DANGER }, { 0 }
};
static const wos_action recs_keys[] = { { WOS_KEY_ENTER, "open", "The devices it saw" }, { 0 } };

static void recs_update(wos_screen *s)
{
	static char right[24];

	s->n = n_recs ? n_recs : 1;
	snprintf(right, sizeof(right), "%d on the card", n_recs);
	s->title_right = right;
	s->actions = n_recs ? recs_keys : 0;
	s->menu = n_recs ? recs_menu : 0;
	s->choose = n_recs ? recs_choose : 0;
}

static void recs_paint(int x0, int y0, int w0, int h0)
{
	static int top;

	(void)x0, (void)y0, (void)w0, (void)h0;
	{
		char b[32];

		snprintf(b, sizeof(b), "%d ON THE CARD", n_recs);
		state_chip(W - PANEL_X, b, WB_COLOR_TEXT_MID, 0);
	}
	n_drows = 0;
	for (int i = 0; i < recs_s.n; i++) {
		wos_row w = { 0 };
		struct drow *r;

		recs_row(i, &w);
		r = srow(w.kind, w.kind == WOS_ROW_INFO ? ST_PAIR : ST_REC, w.label);
		snprintf(r->value, sizeof(r->value), "%s", w.value ? w.value : "");
		snprintf(r->sub, sizeof(r->sub), "%s", w.sub ? w.sub : "");
	}
	panel(PANEL_X, PANEL_Y, PANEL_W, PANEL_H);
	sheet_paint(&recs_s, drows, n_drows, PANEL_X + 6, PANEL_Y + 6, PANEL_W - 12, PANEL_H - 12, &top, 0);
}

/* one recording: its devices from its CSV */
static int recv_dev_row[DROWS];		/* the device of a row, -1 none */
static struct rec_dev *rdevs;
static int n_rdevs;
static char recv_name[64];
static int recv_formats;

static void open_recording_named(const char *name)
{
	char path[256];

	snprintf(recv_name, sizeof(recv_name), "%s", name);
	if (!rdevs)
		rdevs = malloc(BLE_MAX_DEV * sizeof(*rdevs));
	if (!wos_path(WOS_DATA, "", data_dir, sizeof(data_dir)) || !rdevs) {
		wos_message("No SD card");
		return;
	}
	recv_formats = 0;
	for (int i = 0; i < n_recs; i++)
		if (!strcmp(recs[i].name, name))
			recv_formats = recs[i].formats;
	if (!recv_formats) {
		recs_load();
		for (int i = 0; i < n_recs; i++)
			if (!strcmp(recs[i].name, name))
				recv_formats = recs[i].formats;
	}
	snprintf(path, sizeof(path), "%s/%s.csv", data_dir, name);
	n_rdevs = rec_load_csv(path, rdevs, BLE_MAX_DEV);
	recv_s.focus = 0;
	wos_push(&recv_s);
}

static void recv_rows(void)
{
	char f[40];
	struct drow *r;

	n_drows = 0;
	for (int i = 0; i < DROWS; i++)
		recv_dev_row[i] = -1;
	r = drow(WOS_ROW_INFO, "Files");
	snprintf(r->value, sizeof(r->value), "%s", formats_text(recv_formats, f, sizeof(f)));
	snprintf(r->sub, sizeof(r->sub), "%s", recv_formats & REC_PCAP ? "▲ shows its packets; Wireshark opens the pcapng" :
		 "badge/appdata/bleak on the card");
	if (n_rdevs < 0) {
		r = drow(WOS_ROW_INFO, "Devices");
		snprintf(r->value, sizeof(r->value), "no CSV in this recording");
		snprintf(r->sub, sizeof(r->sub), "The JSON lines and the pcapng have every advert");
		return;
	}
	r = srow(WOS_ROW_INFO, ST_HEAD, "DEVICES, THE STRONGEST FIRST");
	snprintf(r->value, sizeof(r->value), "%d", n_rdevs);
	for (int i = 0; i < n_rdevs && n_drows < DROWS; i++) {
		const struct rec_dev *d = &rdevs[i];

		r = srow(WOS_ROW_OPEN, ST_RECDEV, d->name[0] ? d->name : d->guess[0] ? d->guess : "No name");
		snprintf(r->sub, sizeof(r->sub), "%s · %s%s%s", d->addr, d->type, d->vendor[0] ? " · " : "", d->vendor);
		snprintf(r->value, sizeof(r->value), "max %d · %d adverts", d->rssi_max, d->adverts);
		r->x = strstr(d->tags, "TRACKER") ? TAG_TRACKER : strstr(d->tags, "BEACON") ? TAG_BEACON :
		       strstr(d->tags, "SENSOR") ? TAG_SENSOR : strstr(d->tags, "CONN") ? TAG_CONN : 0;
		if (!d->name[0])
			r->x |= 0x10000;	/* BLEak's guess, or none: grey */
		recv_dev_row[n_drows - 1] = i;
	}
}

static void recv_row(int i, wos_row *r)
{
	recv_rows();
	dev_row(i, r);
}

static void recv_packets(int arg)
{
	(void)arg;
	open_packets(1, recv_name, 0);
}

static void recv_choose(int i)
{
	recv_rows();
	if (i >= 0 && i < n_drows && recv_dev_row[i] >= 0 && (recv_formats & REC_PCAP))
		open_packets(1, recv_name, rdevs[recv_dev_row[i]].addr);
}

static const wos_action recv_keys[] = {
	{ WOS_KEY_ENTER, "packets", "That device's packets in the recording" },
	{ WOS_KEY_MAIN, "all packets", "Every packet of its pcapng, decoded", recv_packets },
	{ 0 }
};

static void recv_update(wos_screen *s)
{
	static char right[24];

	s->actions = recv_formats & REC_PCAP ? recv_keys : 0;
	s->choose = recv_formats & REC_PCAP ? recv_choose : 0;
	recv_rows();
	s->n = n_drows;
	s->title = recv_name;
	snprintf(right, sizeof(right), "%d devices", n_rdevs > 0 ? n_rdevs : 0);
	s->title_right = right;
}

static void recv_paint(int x0, int y0, int w0, int h0)
{
	static int top;

	(void)x0, (void)y0, (void)w0, (void)h0;
	recv_rows();
	panel(PANEL_X, PANEL_Y, PANEL_W, PANEL_H);
	sheet_paint(&recv_s, drows, n_drows, PANEL_X + 6, PANEL_Y + 6, PANEL_W - 12, PANEL_H - 12, &top, 0);
}

static const wos_action rec_keys[] = {
	{ WOS_KEY_ENTER, "switch", "Switch a format, or change the name" },
	{ WOS_KEY_MAIN, "start", "Start recording", rec_go },
	{ 0 }
};

static void rec_update(wos_screen *s)
{
	static char right[64];
	char dir[160];

	struct statvfs v;

	if (wos_path(WOS_DATA, "", dir, sizeof(dir)) && !statvfs(dir, &v))
		snprintf(right, sizeof(right), "to the SD card · %.1f GB free",
			 (double)v.f_bavail * v.f_frsize / 1e9);
	else if (wos_path(WOS_DATA, "", dir, sizeof(dir)))
		snprintf(right, sizeof(right), "to the SD card");
	else
		snprintf(right, sizeof(right), "no SD card");
	s->title_right = right;
}

static void filter_reset(int arg)
{
	(void)arg;
	for (const wos_setting *f = filter_fields; f->key; f++)
		wos_set(f->key, f->def);
	list_changed();
}

static const wos_action filter_keys[] = {
	{ WOS_KEY_ENTER, "switch", "Switch a filter" },
	{ WOS_KEY_MAIN, "reset", "Show every device again", filter_reset },
	{ 0 }
};

static void filter_update(wos_screen *s)
{
	static char right[32];

	if (!viewed_at || now - viewed_at >= LIST_MS)
		rebuild();
	snprintf(right, sizeof(right), "%d of %d shown", n_view, ble_n_devs);
	s->title_right = right;
}

/* the strings of Device Information and GAP the connection read: UUID u's value as text, "" none */
static void gatt_text(int u, char *out, int size)
{
	int n = 0, cut = 0;

	for (int i = 0; i < gatt.n_char && !n; i++) {
		const struct gchar *c = &gatt.ch[i];

		if (c->uuid_len != 2 || (c->uuid[0] | c->uuid[1] << 8) != u || !c->has_val)
			continue;
		for (int k = 0; k < c->val_len && c->val[k]; k++) {
			if (c->val[k] < 0x20 || c->val[k] == 0x7F)
				continue;
			if (n == size - 1) {
				cut = 1;
				break;
			}
			out[n++] = (char)c->val[k];
		}
	}
	while (cut && n && (out[n - 1] & 0xC0) == 0x80)	/* no half a character at a cut */
		n--;
	if (cut && n && (out[n - 1] & 0x80))
		n--;
	while (n && out[n - 1] == ' ')
		n--;
	out[n] = 0;
}

/* what the connected device said about itself, kept for its address: the list names it by it */
static void learn(void)
{
	char name[32], model[32], maker[32], a[18];
	int k;

	if (ble.state != BLE_CONNECTED || gatt.step < STEP_DONE)
		return;
	gatt_text(0x2A00, name, sizeof(name));
	gatt_text(0x2A24, model, sizeof(model));
	gatt_text(0x2A29, maker, sizeof(maker));
	k = ble_known_of(gatt.addr, gatt.raw_type);
	if (k >= 0 && ble_known[k].guess && (name[0] || model[0])) {	/* a guess, now checked */
		const struct known *g = &ble_known[k];
		int by_name = name[0] && g->name[0], by_model = model[0] && g->model[0];
		int held = (!by_name || !strcmp(name, g->name)) && (!by_model || !strcmp(model, g->model));
		char line[120];

		snprintf(line, sizeof(line), "the guess %s: %s says %s, guessed %s", !by_name && !by_model ?
			 "cannot be checked" : held ? "held" : "was wrong", ble_addr_str(gatt.addr, a),
			 model[0] ? model : name, g->model[0] ? g->model : g->name);
		log_line(line);
	}
	if (ble_know(gatt.addr, gatt.raw_type, name, model, maker, rec_wall_us(now)) && known_path())
		known_save(known_path());
}

/* ---- the app --------------------------------------------------------------------------------- */

static int was_state = -1;

/* whether the packet view is open, under whatever is on top of it */
static int packets_open(void)
{
	for (int i = 0; i < wos.depth; i++)
		if (wos.stack[i] == &pk_s)
			return 1;
	return 0;
}

static void app_tick(void)
{
	static uint32_t forgot_at, flushed_at;
	uint32_t forget = (uint32_t)wos_get_int("forget", 5) * 60000;

	now = (uint32_t)wos_ms();
	if (!packets_open()) {		/* the packet view left: the ring drops the oldest again */
		pv.paused = 0;
		pkt_live_keep(0, 0);
	}
	ble_poll(now);
	if (ble.state != was_state) {
		was_state = ble.state;
		list_changed();
	}
	if (forget && now - forgot_at >= 5000) {
		int before = ble_n_devs;

		ble_forget_old(now, forget);
		if (ble_n_devs != before)
			list_changed();
		forgot_at = now;
	}
	if (ble_forgot) {
		char line[64];

		snprintf(line, sizeof(line), "device list full (%d): forgot %d oldest", BLE_MAX_DEV, ble_forgot);
		log_line(line);
		ble_forgot = 0;
	}
	if (rec.on && now - flushed_at >= 5000) {
		rec_flush();
		flushed_at = now;
	}
	if (!rec.on && rec.error) {
		rec_stopped();
		rec.error = 0;
	}
	if (wos_top() == &hunt_s)
		hunt_follow();
	snd_hunt(wos_top() == &hunt_s && hunt_sound && hunt_have &&
		 !hunt_stale(ble_find(hunt_addr, hunt_type, 0, now)), (int)(hunt_v - 0.5));
	snd_idle();
	ble_follow(now);
	learn();
	ident_follow();
	pair_follow();
	conn_follow();
	alert_show();
}

static void quit(void)
{
	snd_stop();
	if (rec.on)
		rec_stop(now);
	if (watch_path())
		watch_save(watch_path());
	eno_save();
	ble_close();
}

static uint32_t paused_at;

static void suspend(void)
{
	char t[16], line[64];

	conn_wanted = 0;
	dev_s.busy = 0;
	if (ident.on)
		ident_end("Stopped · ");
	paused_at = now;
	eno_save();
	snd_stop();
	ble_close();		/* the controller is free for others meanwhile */
	rec_flush();
	if (watch_path())
		watch_save(watch_path());
	snprintf(line, sizeof(line), "BLEak paused at %s", rec_time(now, t, 0));
	log_line(line);
}

static void resume(void)
{
	char t[16], line[96];

	now = (uint32_t)wos_ms();
	snprintf(line, sizeof(line), "BLEak back at %s after %u s: a gap in the scan", rec_time(now, t, 0),
		 (unsigned)((now - paused_at) / 1000));
	log_line(line);
	rec_comment(line);
	if (wos_top() == &gatt_s || wos_top() == &char_s)
		wos_message("The connection ended while BLEak was paused");
	while (wos_top() == &gatt_s || wos_top() == &char_s)
		wos_pop();
	ble_start(getenv("BLEAK_HCI"), now);
	ble_scan(!paused);
}

static void state_changed(void)
{
}

int main(void)
{
	static const wos_app app = {
		.name = "BLEak",
		.about = "Bluetooth LE devices near the badge, live. Each row is one address: name, address, its type, "
			 "vendor, signal and how long ago it was seen. A grey name is BLEak's guess from the advert; one "
			 "ending in ? came along with an address that changed. Type to filter; ✕ identifies the devices "
			 "without a name by connecting to them.",
		.settings = settings,
		.tick = app_tick,
		.tick_ms = TICK_MS,
		.quit = quit,
		.suspend = suspend,
		.resume = resume,
		.keep_on = 0,
	};
	char path[160];

	now = (uint32_t)wos_ms();
	rec_clock(now);
	if (wos_path(WOS_DIR, "ids.txt", path, sizeof(path)))
		ids_load(path);
	if (watch_path())
		watch_load(watch_path());
	if (known_path())
		known_load(known_path());
	if (bonds_path())
		bonds_load(bonds_path());
	if (eno_path())
		eno_keys_load(eno_path());
	ble_bonds_changed = bonds_changed;
	for (int i = 0; i < 6; i++)
		if (!strcmp(wos_get("sort", "signal"), sort_keys[i]))
			sort_by = i;
	ble_log = log_line;
	ble_packet = on_packet;
	ble_advert = on_advert;
	ble_changed = state_changed;

	list_s = (wos_screen){ .kind = WOS_LIST, .row = list_row, .choose = list_choose, .key = list_key,
			       .actions = list_keys, .menu = list_menu, .update = list_update, .paint = list_paint };
	dev_s = (wos_screen){ .kind = WOS_LIST, .eyebrow = "BLEAK › DEVICE", .row = dev_row, .adjust = dev_adjust, .paint = dev_paint,
			      .menu = dev_menu, .actions = dev_keys, .update = dev_update, .abort = conn_abort,
			      .about = "One device: Overview (what BLEak makes of it), Data (every AD field decoded) and Raw "
				       "(the bytes, and the payloads it changed to). ← → changes the tab. Yellow notes matter "
				       "for privacy (it can be followed, it is a tracker); grey ones are information. "
				       "Connecting is seen by the device." };
	hunt_s = (wos_screen){ .kind = WOS_CANVAS, .paint = hunt_paint, .key = hunt_canvas_key, .actions = hunt_keys_on,
			       .update = hunt_update,
			       .about = "Find one device by its signal: the number is its strength, smoothed; it rises as you "
					"get closer. The tick through the sound output speeds up with it." };
	gatt_s = (wos_screen){ .kind = WOS_LIST, .title = "GATT", .row = gatt_row, .choose = gatt_choose, .paint = gatt_paint,
			       .menu = gatt_menu, .actions = gatt_keys, .update = gatt_update,
			       .about = "The services and characteristics of the connected device, with what a read gave: "
					"open, or needs pairing. ✕ pairs. Esc disconnects; the scan starts again. The chip at "
					"the top right says the link's security." };
	char_s = (wos_screen){ .kind = WOS_LIST, .row = char_row_get, .adjust = char_adjust, .menu = char_menu, .paint = char_paint,
			       .actions = char_keys, .update = char_update,
			       .about = "One characteristic: its value, whether it answered without security, notifications." };
	filter_s = (wos_screen){ .kind = WOS_LIST, .eyebrow = "BLEAK ›", .title = "Filter", .fields = filter_fields,
				 .actions = filter_keys, .update = filter_update,
				 .about = "Which devices the list shows. Typing on the list filters on name, address and vendor too." };
	rec_s = (wos_screen){ .kind = WOS_LIST, .eyebrow = "RECORD ›", .title = "Start recording", .fields = rec_fields,
			      .actions = rec_keys, .update = rec_update,
			      .about = "A recording goes to the app's folder on the SD card: pcapng for Wireshark, a CSV with "
				       "a row per device at the stop, JSON lines with every advert decoded." };
	recording_s = (wos_screen){ .kind = WOS_LIST, .eyebrow = "BLEAK › RECORD", .title = "Recording", .row = dev_row,
				    .update = recording_update, .paint = recording_paint, .actions = recording_keys_on,
				    .about = "The recording that runs, with what it wrote so far. Stop writes it out; Esc goes "
					     "back to the list while it goes on." };
	recs_s = (wos_screen){ .kind = WOS_LIST, .eyebrow = "BLEAK ›", .title = "Recordings", .row = recs_row,
			       .choose = recs_choose, .menu = recs_menu, .actions = recs_keys, .update = recs_update,
			       .paint = recs_paint,
			       .about = "The recordings on the card, the newest first. Enter shows the devices one saw; "
					"the pcapng opens in Wireshark on a computer." };
	recv_s = (wos_screen){ .kind = WOS_LIST, .eyebrow = "RECORDINGS ›", .row = recv_row, .update = recv_update,
			       .paint = recv_paint,
			       .about = "The devices a recording saw, from its CSV: the strongest first. ▲ shows its packets." };
	pk_s = (wos_screen){ .kind = WOS_LIST, .row = pk_row, .update = pk_update, .paint = pk_paint, .key = pk_key,
			     .about = "Every HCI packet, decoded: adverts, HCI commands and events, ATT, SMP and L2CAP, each "
				      "in its colour. Type to filter on the summary, the fields or the bytes in hex; "
				      "■ Filter… picks a device, kinds and a time; ■ Find… and ✕ go from match to match." };
	pd_s = (wos_screen){ .kind = WOS_LIST, .row = pd_row, .update = pd_update, .paint = pd_paint, .adjust = pd_adjust,
			     .actions = pd_keys,
			     .about = "One packet: its fields layer by layer, and its bytes. The field in focus is marked "
				      "in the bytes. ← → goes to the packet before or after it." };
	kept_s = (wos_screen){ .kind = WOS_LIST, .eyebrow = "BLEAK ›", .title = "Kept on the badge", .row = kept_row,
			       .update = kept_update, .paint = kept_paint, .actions = kept_keys,
			       .about = "What BLEak keeps about other people's devices: the ones you watch, the ones paired "
					"with (their keys), and the names read from them over GATT. Enter forgets one." };
	pf_s = (wos_screen){ .kind = WOS_LIST, .eyebrow = "PACKETS ›", .title = "Filter", .fields = pk_fields,
			     .actions = pf_keys, .update = pf_update,
			     .about = "Which packets show: a device (its address, part of it, or its name), the kinds, a "
				      "time window. Typing on the packets filters on their text too." };
	dec_handle_name = handle_name;
	apply_cfg();
	if (getenv("BLEAK_RING"))	/* the live ring's bytes: small, a test sees packets dropped soon */
		pkt_live_size((uint32_t)atoi(getenv("BLEAK_RING")));
	ble_start(getenv("BLEAK_HCI"), now);
	ble_scan(1);
	return wos_run(&app, &list_s);
}
