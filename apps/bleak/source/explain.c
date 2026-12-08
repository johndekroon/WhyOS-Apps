/* SPDX-License-Identifier: MIT */
/*
 * The packet screen's help (explain.h): what each kind of HCI packet, ATT,
 * SMP and signalling message does, what each field the decoder (dec.c)
 * makes is for, and what the error codes mean. From the Core specification
 * 5.4 (Vol 4 Part E for HCI, Vol 3 Parts A, F and H for L2CAP, ATT and SMP,
 * Vol 6 for the link layer) and the Assigned Numbers.
 */
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "ble.h"
#include "explain.h"

struct text { uint16_t code; const char *text; };

static const char *find(const struct text *t, int n, int code)
{
	for (int i = 0; i < n; i++)
		if (t[i].code == code)
			return t[i].text;
	return 0;
}

#define FIND(t, code) find(t, (int)(sizeof(t) / sizeof(t[0])), code)

static void add(char *buf, int size, const char *fmt, ...) __attribute__((format(printf, 3, 4)));
static void add(char *buf, int size, const char *fmt, ...)
{
	int k = (int)strlen(buf);
	va_list ap;

	if (k >= size - 1)
		return;
	va_start(ap, fmt);
	vsnprintf(buf + k, (size_t)(size - k), fmt, ap);
	va_end(ap);
}

static int u16(const uint8_t *h4, int len, int at)
{
	return at + 2 <= len ? h4[at] | h4[at + 1] << 8 : -1;
}

static int byte(const uint8_t *h4, int len, int at)
{
	return at >= 0 && at < len ? h4[at] : -1;
}

/* ---- HCI commands --------------------------------------------------------------------------- */

static const struct text commands[] = {
	{ 0x0406, "Ends a connection. The reason code goes to the other device, which sees it in its own "
		  "Disconnection Complete." },
	{ 0x041D, "Asks the connected device's controller for its Bluetooth version, its maker and its "
		  "subversion; the answer comes in Read Remote Version Information Complete." },
	{ 0x0C01, "Says which of the general (not LE) events the controller sends to the host." },
	{ 0x0C03, "Resets the controller: every connection, scan and advertising set ends and the settings go "
		  "back to their defaults. BLEak sends it first when it starts." },
	{ 0x0C63, "Switches on the events of the second event mask page." },
	{ 0x1001, "Asks which HCI and link layer version the controller implements, and who made it." },
	{ 0x1002, "Asks which HCI commands the controller supports: a bitmap of 64 bytes." },
	{ 0x1003, "Asks for the controller's general feature bits." },
	{ 0x1009, "Asks for the controller's own public address: the badge's Bluetooth address." },
	{ 0x1405, "Asks for the signal strength of a connection's last packets." },
	{ 0x1408, "Asks how long the key of an encrypted connection is: 7 to 16 bytes, and a shorter key is "
		  "weaker." },
	{ 0x2001, "Says which LE events (inside LE Meta) the controller sends: advertising reports, connection "
		  "complete and the others." },
	{ 0x2002, "Asks how big the controller's ACL buffers are and how many it has. BLEak never has more "
		  "packets on their way than that." },
	{ 0x2003, "Asks which LE features the controller has, such as extended advertising, the 2M and Coded "
		  "PHYs and longer packets." },
	{ 0x2005, "Sets the random address the controller uses when it advertises, scans or connects with a "
		  "random address." },
	{ 0x2006, "Sets how the badge would advertise: the interval, the kind of advert, its address and the "
		  "channels." },
	{ 0x2007, "Asks for the power the controller advertises with." },
	{ 0x2008, "Sets the AD fields, up to 31 bytes, of the badge's own adverts." },
	{ 0x2009, "Sets what the badge answers a scan request with." },
	{ 0x200A, "Starts or stops the badge's own (legacy) advertising." },
	{ 0x200B, "Sets how the controller scans: actively (it sends scan requests, so devices send it their "
		  "scan responses) or passively, how often and how long it listens, and with which address." },
	{ 0x200C, "Starts or stops scanning. While it scans, the controller reports every advert it hears in "
		  "an LE Advertising Report. With Filter duplicates it reports each device only once." },
	{ 0x200D, "Asks the controller to connect to a device: it waits for that device's next connectable "
		  "advert and answers it at once with a CONNECT_IND, which carries the connection's timing. The "
		  "outcome comes in LE Connection Complete." },
	{ 0x200E, "Stops a connection attempt that has not succeeded yet; LE Connection Complete then says "
		  "Unknown Connection Identifier." },
	{ 0x200F, "Asks how many addresses the filter accept list (once the white list) holds." },
	{ 0x2013, "Asks for other connection timing (interval, latency, supervision timeout) on a connection "
		  "where the badge is central." },
	{ 0x2016, "Asks the connected device's link layer which LE features it has." },
	{ 0x2017, "Has the controller encrypt 16 bytes with AES-128 under a key: a tool for the host's own "
		  "calculations." },
	{ 0x2018, "Asks the controller for 8 random bytes." },
	{ 0x2019, "Starts encrypting a connection with a long-term key (LTK) from an earlier pairing; EDIV "
		  "and Rand tell the other device which key. The outcome comes in Encryption Change." },
	{ 0x201A, "Gives the controller the key it asked for as peripheral, so the link can be encrypted." },
	{ 0x201B, "Tells the controller that the host has no key for its request: encryption fails." },
	{ 0x201C, "Asks which combinations of roles (scanning, advertising, central, peripheral) the controller "
		  "can do at the same time." },
	{ 0x201E, "Starts a test transmission of a fixed pattern on one channel, for radio measurements; LE "
		  "Test End stops it." },
	{ 0x201F, "Ends a transmitter or receiver test; after a receiver test it says how many packets "
		  "arrived." },
	{ 0x2022, "Asks for longer link layer packets on a connection: up to 251 bytes instead of 27, so the "
		  "same data takes fewer packets." },
	{ 0x2025, "Has the controller make an elliptic curve (P-256) key pair for LE Secure Connections "
		  "pairing; the public key comes in an event." },
	{ 0x2026, "Has the controller compute the shared Diffie-Hellman key from the other device's public key: "
		  "the secret that LE Secure Connections pairing builds on." },
	{ 0x202D, "Switches the controller's resolving of private addresses (with the IRKs in its resolving list) "
		  "on or off." },
	{ 0x2030, "Asks which PHY (1M, 2M or Coded) a connection uses each way." },
	{ 0x2032, "Asks for another PHY on a connection: 2M for speed, Coded for range." },
	{ 0x2034, "A transmitter test that also chooses the PHY." },
	{ 0x2035, "Sets the random address of one extended advertising set." },
	{ 0x2036, "Sets one extended advertising set's kind, interval, PHYs and power." },
	{ 0x2037, "Sets an extended advertising set's data: up to 1650 bytes, in parts." },
	{ 0x2038, "Sets an extended advertising set's scan response." },
	{ 0x2039, "Starts or stops one or more extended advertising sets." },
	{ 0x203E, "Sets the interval of a set's periodic advertising: adverts at a fixed rhythm that a receiver "
		  "synchronises to. LE Audio broadcasts (Auracast) use it." },
	{ 0x203F, "Sets the data that periodic advertising carries." },
	{ 0x2040, "Starts or stops periodic advertising." },
	{ 0x2041, "Sets scanning for extended advertising, for each PHY (1M and Coded): actively or "
		  "passively, how often and how long." },
	{ 0x2042, "Starts or stops extended scanning. Reports come in LE Extended Advertising Report events, "
		  "which carry legacy adverts too." },
	{ 0x2043, "Connects as LE Create Connection does, on the PHYs it lists: it can connect over the Coded "
		  "PHY too." },
	{ 0x2044, "Asks the controller to follow one device's periodic advertising (its address and advertising "
		  "set): it listens at the train's rhythm and reports each part. Scanning has to be on until the "
		  "train is found." },
	{ 0x2045, "Stops looking for the periodic advertising asked for; the controller then reports the sync as "
		  "failed with Operation Cancelled by Host (0x44)." },
	{ 0x2046, "Stops following a periodic advertising train." },
	{ 0x2068, "Starts a Broadcast Isochronous Group: the streams of an LE Audio (Auracast) broadcast." },
	{ 0x206A, "Ends a broadcast group." },
	{ 0x206E, "Tells the controller where an isochronous stream's data comes from or goes to." },
};

/* ---- HCI events ------------------------------------------------------------------------------ */

static const struct text events[] = {
	{ 0x05, "A connection ended: one of the two ended it, or the link was lost. The reason says which." },
	{ 0x08, "Encryption on a connection was switched on or off, or failed to start." },
	{ 0x0C, "The other device's Bluetooth version, its maker and its subversion." },
	{ 0x0E, "The controller finished a command and gives back its result: the status first, then what "
		"the command returns." },
	{ 0x0F, "The controller took a command (status pending) or refused it. A command that takes time "
		"reports its outcome later, in its own event." },
	{ 0x10, "The controller reports a fault in its hardware or firmware; it usually needs a reset." },
	{ 0x13, "The controller sent ACL packets on a connection and has room again. This is flow control: "
		"BLEak never sends more than the controller can hold." },
	{ 0x1A, "The controller lost data: the host sent more than it could hold." },
	{ 0x30, "An encrypted link got a fresh session key." },
	{ 0x3E, "The event that carries every LE event; the subevent says which." },
	{ 0x59, "As Encryption Change, with the key's size." },
	{ 0xFF, "An event of the controller's maker, outside the specification." },
};

static const struct text meta_events[] = {
	{ 0x01, "A connection is made, or the attempt failed. It gives the handle the controller chose for "
		"it, the badge's role, the other device's address and the connection's timing." },
	{ 0x02, "One or more adverts the controller heard while scanning." },
	{ 0x03, "A connection's timing changed: its interval, latency or supervision timeout." },
	{ 0x04, "The LE features of the other device's link layer." },
	{ 0x05, "As peripheral, the controller asks the host for the key to encrypt a link that the central "
		"wants encrypted." },
	{ 0x06, "The other device asks for other connection timing; the host accepts or refuses." },
	{ 0x07, "The longest link layer packets each way on a connection changed (27 to 251 bytes)." },
	{ 0x08, "The controller's new public key for LE Secure Connections pairing." },
	{ 0x09, "The shared Diffie-Hellman key the controller computed: LE Secure Connections pairing derives "
		"its keys from it." },
	{ 0x0A, "As LE Connection Complete, with the resolvable private addresses used on both sides." },
	{ 0x0C, "A connection now uses another PHY." },
	{ 0x0D, "Adverts heard while extended scanning: legacy ones and extended ones, which can be longer and "
		"come on the 2M or Coded PHY." },
	{ 0x0E, "The controller synchronised to a periodic advertising train." },
	{ 0x0F, "Data from a periodic advertising train the controller follows." },
	{ 0x12, "An advertising set stopped: its time ran out, it sent as many adverts as asked, or a "
		"connection was made from it." },
	{ 0x13, "Someone sent a scan request to one of the badge's advertising sets." },
	{ 0x10, "The controller lost a periodic advertising train it followed: it heard nothing for the timeout "
		"given when the sync was asked for." },
	{ 0x22, "The BIGInfo in a periodic advertising train: how an LE Audio broadcast's isochronous streams are "
		"laid out, so a receiver can find them. It is the train that announces the broadcast group." },
	{ 0x14, "Which channel hopping a new connection uses: algorithm #1 (simple) or #2 (pseudo-random)." },
};

static const struct text adv_kinds[] = {
	{ 0, "ADV_IND: connectable and scannable, for anyone. One may connect to it, or ask it for more with "
	     "a scan request." },
	{ 1, "ADV_DIRECT_IND: an invitation to connect for one device, whose address it names. It carries no "
	     "data." },
	{ 2, "ADV_SCAN_IND: scannable but not connectable: it answers a scan request but takes no "
	     "connection." },
	{ 3, "ADV_NONCONN_IND: neither connectable nor scannable, only a broadcast. Beacons and trackers "
	     "(an AirTag, for one) send it, so BLEak cannot connect to them." },
	{ 4, "SCAN_RSP: the device's answer to the controller's scan request (Scan type active, in BLEak's "
	     "settings): more AD fields, often its name." },
};

/* ---- ATT, SMP, signalling --------------------------------------------------------------------- */

static const struct text att_ops[] = {
	{ 0x01, "The server refuses a request: it names the request, the handle and why. Attribute Not Found "
		"ends every discovery and is no fault." },
	{ 0x02, "The client says the largest ATT packet it can receive and asks the server's; from then on "
		"both use the smaller. Sent once, at the start." },
	{ 0x03, "The server's largest ATT packet; from now on both sides use the smaller of the two." },
	{ 0x04, "Asks for the handle and type of every attribute in a range: this is how a client finds a "
		"characteristic's descriptors, such as the CCCD (0x2902) that switches notifications on." },
	{ 0x05, "Handles with their types, from the start of the range. The client asks again from after the "
		"last one, until Attribute Not Found." },
	{ 0x06, "Asks which attributes of a type have a given value: how a client finds one service by its "
		"UUID." },
	{ 0x07, "The handle ranges of what was found." },
	{ 0x08, "Asks for every attribute of a type in a range with its value. With type 0x2803 it finds the "
		"characteristics of a service." },
	{ 0x09, "The attributes of the type asked for, with their values, all of the same length. For 0x2803 "
		"each is a characteristic's declaration." },
	{ 0x0A, "Asks for an attribute's value by its handle. Up to MTU - 1 bytes come back; a longer value "
		"takes Read Blob Requests." },
	{ 0x0B, "The value asked for. What it means depends on the characteristic (its UUID); BLEak shows text "
		"as text, else the bytes." },
	{ 0x0C, "Asks for a part of a long value, from an offset." },
	{ 0x0D, "A part of a long value." },
	{ 0x0E, "Asks for the values of several handles at once." },
	{ 0x0F, "The values of several handles, one after the other." },
	{ 0x10, "Asks for the groups of a type in a range. With 0x2800 it finds the primary services: every "
		"GATT exploration starts with it." },
	{ 0x11, "Services, each with its first and last handle and its UUID; everything between belongs to "
		"that service." },
	{ 0x12, "Writes a value to a handle and wants an answer: a Write Response, or an Error Response." },
	{ 0x13, "The write was done." },
	{ 0x16, "Queues a part of a long write at an offset; Execute Write Request then writes it all at "
		"once." },
	{ 0x17, "Sends the queued part back, so the client can check that it arrived unchanged." },
	{ 0x18, "Writes, or throws away, everything queued with Prepare Write Requests." },
	{ 0x19, "The queued writes are done." },
	{ 0x1B, "The server sends a value by itself, without being asked, because the client switched "
		"notifications on in the characteristic's CCCD. Nothing answers it." },
	{ 0x1D, "As a notification, but the client confirms it (Handle Value Confirmation) before the server "
		"sends the next." },
	{ 0x1E, "The client confirms an indication." },
	{ 0x52, "Writes a value without an answer (Write Without Response): faster, but the client does not "
		"learn whether it worked." },
	{ 0xD2, "A Write Command with a signature (made with the CSRK) instead of encryption." },
};

static const struct text smp_codes[] = {
	{ 0x01, "The central starts pairing and says what it can: its input and output (IO capability), "
		"whether it wants bonding (keeping the keys), protection against a man in the middle (MITM) and "
		"LE Secure Connections, and which keys it will hand out." },
	{ 0x02, "The peripheral's answer, with what it can. Together the two decide the method: Just Works, "
		"Passkey Entry, Numeric Comparison or Out of Band." },
	{ 0x03, "A commitment: a value made from a random number that the sender keeps secret until the other "
		"has committed too, so neither can cheat." },
	{ 0x04, "The random number behind the earlier confirm value; the other side checks that they match." },
	{ 0x05, "Pairing stopped; the reason says why." },
	{ 0x06, "Hands over the long-term key (LTK) for later connections (legacy pairing), over the link "
		"that is encrypted by now." },
	{ 0x07, "EDIV and Rand: they name the key just handed over, when a later connection asks for it." },
	{ 0x08, "Hands over the identity resolving key (IRK): with it the other device recognises this one "
		"behind its changing private addresses." },
	{ 0x09, "The device's fixed identity address, which its IRK resolves its private addresses to." },
	{ 0x0A, "Hands over the signature key (CSRK) for signed writes." },
	{ 0x0B, "The peripheral asks the central to pair, or to encrypt with the keys of an earlier "
		"pairing." },
	{ 0x0C, "A P-256 public key, for LE Secure Connections. Both sides send theirs and compute the same "
		"secret (the DHKey), which someone listening cannot." },
	{ 0x0D, "Proves that the sender computed the same DHKey and saw the same pairing; the last step "
		"before encryption." },
	{ 0x0E, "Says that a key was pressed while the passkey is being typed." },
};

static const struct text signals[] = {
	{ 0x01, "The other side does not understand, or does not allow, a signalling command." },
	{ 0x06, "Closes an L2CAP channel." },
	{ 0x12, "The peripheral asks the central for other connection timing, often a longer interval to "
		"save its battery." },
	{ 0x13, "The central accepts or rejects; when it accepts, it changes the timing with a link layer "
		"procedure." },
	{ 0x14, "Opens a channel with credit based flow control." },
	{ 0x15, "The answer to a credit based connection request." },
};

/* ---- error codes ------------------------------------------------------------------------------ */

static const struct text hci_errors[] = {
	{ 0x00, "Success." },
	{ 0x01, "The controller does not know this command." },
	{ 0x02, "There is no connection with that handle (any more)." },
	{ 0x05, "Authentication failed: a key did not match." },
	{ 0x06, "PIN or key missing: one of the two lost the keys of an earlier pairing, or never had "
		"them. Forgetting the pairing on both sides and pairing again helps." },
	{ 0x07, "The controller has no memory left for this." },
	{ 0x08, "Connection timeout: no packet arrived within the supervision timeout, so the link is lost. "
		"The device went out of range or was switched off." },
	{ 0x0C, "Command disallowed: not possible in the controller's present state, such as starting a scan "
		"that runs already." },
	{ 0x0D, "Rejected: the controller has no resources for it." },
	{ 0x0E, "Rejected for security reasons." },
	{ 0x11, "A feature or parameter value the controller does not support." },
	{ 0x12, "Invalid command parameters." },
	{ 0x13, "The other device ended the connection on purpose." },
	{ 0x14, "The other device ended the connection: it is low on resources." },
	{ 0x15, "The other device ended the connection: it is switching off." },
	{ 0x16, "The badge's own host (BLEak) ended the connection." },
	{ 0x1A, "The other device lacks the feature that was asked for." },
	{ 0x1F, "An error without a closer description." },
	{ 0x22, "LL response timeout: the other device did not answer a link layer procedure within 40 "
		"seconds." },
	{ 0x23, "LL procedure collision: both sides started a procedure at the same time." },
	{ 0x28, "Instant passed: a change planned for a certain connection event came too late." },
	{ 0x2A, "Two different procedures collided." },
	{ 0x3A, "The controller is busy." },
	{ 0x3B, "The other device does not accept the connection's timing." },
	{ 0x3C, "Advertising timed out." },
	{ 0x3D, "A packet failed its integrity check (MIC failure), which an encrypted link does not accept, "
		"so it ended." },
	{ 0x3E, "Failed to be established: the central sent its CONNECT_IND, but the connection's first "
		"packets never got through. A busy radio or a device far away; trying again often works, and "
		"BLEak tries twice more." },
};

static const struct text att_errors[] = {
	{ 0x01, "There is no attribute with that handle." },
	{ 0x02, "This attribute cannot be read." },
	{ 0x03, "This attribute cannot be written." },
	{ 0x04, "The server did not understand the request." },
	{ 0x05, "Insufficient authentication: the attribute needs a paired link. ✕ on the GATT screen pairs." },
	{ 0x06, "The server does not support this request." },
	{ 0x07, "The offset lies past the value's end." },
	{ 0x08, "Insufficient authorization: the device itself must allow it, often through its own app." },
	{ 0x09, "Too many prepared writes are queued." },
	{ 0x0A, "Attribute Not Found: there is nothing (more) in that range. The normal end of a "
		"discovery, no fault." },
	{ 0x0B, "The value is short: it needs no Read Blob." },
	{ 0x0C, "The link's encryption key is too short for this attribute." },
	{ 0x0D, "The value written has the wrong length." },
	{ 0x0E, "The server could not do it, for a reason it does not say." },
	{ 0x0F, "Insufficient encryption: the attribute needs an encrypted link. Pairing, or encrypting with "
		"the keys of an earlier pairing, lets it through." },
	{ 0x10, "The server does not group attributes of that type." },
	{ 0x11, "The server has no resources left for it." },
	{ 0x12, "The server's table changed since the client last looked; it should explore it again." },
	{ 0x13, "The value is not allowed." },
	{ 0xFC, "The write was refused." },
	{ 0xFD, "Notifications or indications are not switched on in the CCCD as this request needs." },
	{ 0xFE, "A procedure is already running." },
	{ 0xFF, "The value is out of range." },
};

static const struct text smp_errors[] = {
	{ 0x01, "The passkey was not entered, or entering it was cancelled." },
	{ 0x02, "Out of band data is not available." },
	{ 0x03, "The two cannot meet each other's demands, such as protection against a man in the middle "
		"without a display or a keyboard." },
	{ 0x04, "The confirm values did not match: a wrong passkey, or someone in between." },
	{ 0x05, "The device does not pair, or not now." },
	{ 0x06, "The key would be too short." },
	{ 0x07, "The device does not support this SMP command." },
	{ 0x08, "No reason given; often the user said no on the device." },
	{ 0x09, "Too many pairing attempts in a short time; wait a while." },
	{ 0x0A, "Invalid parameters." },
	{ 0x0B, "The two sides computed different keys." },
	{ 0x0C, "The numbers did not match, or someone said no." },
	{ 0x0D, "A Bluetooth Classic pairing is running." },
	{ 0x0E, "The key may not be used for the other transport." },
	{ 0x0F, "The device rejected a key." },
};

static const char *att_error(int code)
{
	const char *t = FIND(att_errors, code);

	return t ? t : code >= 0x80 && code <= 0x9F ? "An error of the device's own application, with its "
						      "own meaning." : "An error code BLEak does not know.";
}

/* ---- addresses -------------------------------------------------------------------------------- */

/* what kind of address: from its type and, for a random one, the top two bits of its first byte */
static const char *addr_kind(int type, int msb)
{
	if (type == 0)
		return "A public address: given out by the maker, the same for the device's whole life.";
	if (type == 2 || type == 3)
		return "An identity address: the controller recognised a private address by an IRK from a "
		       "pairing, and reports who it is.";
	if (type == 0xFF)
		return "No address: the device sent its advert anonymously.";
	switch (msb >> 6) {
	case 3: return "A random static address: random, but kept until the device restarts or is reset.";
	case 1: return "A resolvable private address: it changes every few minutes (often 15), so no one can "
		       "follow the device by it. Who has the device's IRK from a pairing can still recognise it.";
	case 0: return "A non-resolvable private address: random, and no one can tell whose it is.";
	}
	return "A random address of a kind the specification reserves.";
}

/* the address field near field i (the type before it, the address after it) */
static void addr_about(const uint8_t *h4, int len, const struct dec *d, int i, char *buf, int size)
{
	int type = -1, msb = -1;

	for (int k = i - 1; k <= i + 1; k++) {
		if (k < 0 || k >= d->n)
			continue;
		if (strstr(d->f[k].label, "ddress type"))
			type = byte(h4, len, d->f[k].off);
		else if (d->f[k].len == 6 && strstr(d->f[k].label, "ddress"))
			msb = byte(h4, len, d->f[k].off + 5);
	}
	if (type >= 0 && msb >= 0)
		add(buf, size, " %s", addr_kind(type, msb));
}

/* ---- the packet ------------------------------------------------------------------------------- */

int ex_packet(const uint8_t *h4, int len, int in, const struct dec *d, char *buf, int size)
{
	const char *t = 0;
	int known = 1;

	buf[0] = 0;
	if (len < 1)
		return 0;
	if (h4[0] == 1) {
		int op = u16(h4, len, 1);

		add(buf, size, "An HCI command, from BLEak to the badge's Bluetooth controller (on the C6). Commands "
			       "stay on the badge; the controller answers with Command Status or Command Complete. ");
		if ((t = FIND(commands, op)))
			add(buf, size, "%s", t);
		else
			add(buf, size, "BLEak does not know this command (OGF 0x%02X, OCF 0x%03X). The OGF names its "
				       "group: 0x01 link control, 0x03 controller, 0x04 information, 0x05 status, 0x08 "
				       "LE, 0x3F the maker's own.", op >> 10, op & 0x3FF), known = 0;
		return known;
	}
	if (h4[0] == 4) {
		int code = byte(h4, len, 1), sub = byte(h4, len, 3);

		if (code == 0x3E && (sub == 0x02 || sub == 0x0D)) {
			add(buf, size, "An HCI event: the controller heard an advert on one of the advertising channels "
				       "(37, 38 and 39) and passes on the address, the AD fields and the signal "
				       "strength. The radio packet itself stays in the controller. ");
			if (sub == 0x02 && (t = FIND(adv_kinds, byte(h4, len, 5))))
				add(buf, size, "%s", t);
			else if (sub == 0x0D) {
				int p = u16(h4, len, 5);

				add(buf, size, "An extended advert can be up to 255 bytes and chained, on the 2M or Coded "
					       "PHY: on the advertising channels it points to the rest on a data channel. ");
				if (p >= 0)
					add(buf, size, "This one is %s%s%s%s%s.", p & 16 ? "a legacy advert, " : "",
					    p & 1 ? "connectable" : "not connectable", p & 2 ? ", scannable" : "",
					    p & 4 ? ", directed at one device" : "", p & 8 ? ", a scan response" : "");
				if (p >= 0 && (p >> 5 & 3) == 1)
					add(buf, size, " More of its data follows in the next report.");
				else if (p >= 0 && (p >> 5 & 3) == 2)
					add(buf, size, " Its data was cut short: the rest did not arrive.");
			}
			return 1;
		}
		add(buf, size, "An HCI event, from the controller to BLEak: an answer to a command, or news from "
			       "the radio. ");
		if (code == 0x3E) {
			if ((t = FIND(meta_events, sub)))
				add(buf, size, "%s", t);
			else
				add(buf, size, "An LE event (subevent 0x%02X) BLEak does not decode.", sub), known = 0;
		} else if ((t = FIND(events, code))) {
			add(buf, size, "%s", t);
		} else {
			add(buf, size, "An event (0x%02X) BLEak does not decode.", code);
			known = 0;
		}
		if (code == 0x0E || code == 0x0F) {
			int op = u16(h4, len, code == 0x0E ? 4 : 5), st = byte(h4, len, code == 0x0E ? 6 : 3);
			const char *c = FIND(commands, op);

			for (int k = 0; k < d->n && op >= 0; k++)
				if (!strcmp(d->f[k].label, "Opcode") && strchr(d->f[k].value, ' '))
					add(buf, size, " It answers %s%s", strchr(d->f[k].value, ' ') + 1, c ? ": " : ".");
			if (c)
				add(buf, size, "%c%s", c[0] + 'a' - 'A', c + 1);
			if (st > 0)
				add(buf, size, " It failed: %s", FIND(hci_errors, st) ? FIND(hci_errors, st) :
				    "an error code BLEak does not know.");
		}
		if (code == 0x05 && (t = FIND(hci_errors, byte(h4, len, 6))))
			add(buf, size, " %s", t);
		return known;
	}
	if (h4[0] == 2) {
		int pb = byte(h4, len, 2) >> 4 & 3, cid = u16(h4, len, 7), op = byte(h4, len, 9);

		add(buf, size, in ? "ACL data from a connected device: what it sent over the link, after the "
				    "controller took off the radio's framing. " :
				    "ACL data BLEak sends to a connected device; the controller puts it on the air in "
				    "the next connection events. ");
		if (pb == 1) {
			add(buf, size, "A continuing fragment: the rest of an L2CAP frame that did not fit in the "
				       "packet before it.");
			return 1;
		}
		if (cid == 4) {
			add(buf, size, "ATT (the Attribute Protocol, L2CAP channel 4): a client reads and writes the "
				       "attribute table of a server; GATT's services, characteristics and descriptors "
				       "are its entries. ");
			if ((t = FIND(att_ops, op)))
				add(buf, size, "%s", t);
			else
				add(buf, size, "An ATT opcode BLEak does not know."), known = 0;
			if (op == 0x01 && len > 13)
				add(buf, size, " %s", att_error(h4[13]));
		} else if (cid == 6) {
			add(buf, size, "SMP (the Security Manager Protocol, L2CAP channel 6) pairs: the two agree on "
				       "keys and encrypt the link, and with bonding they keep the keys for later. ");
			if ((t = FIND(smp_codes, op)))
				add(buf, size, "%s", t);
			else
				add(buf, size, "An SMP code BLEak does not know."), known = 0;
			if (op == 0x05 && (t = FIND(smp_errors, byte(h4, len, 10))))
				add(buf, size, " %s", t);
		} else if (cid == 5) {
			add(buf, size, "The LE signalling channel (L2CAP channel 5) manages L2CAP itself: channels and "
				       "connection timing. ");
			if ((t = FIND(signals, op)))
				add(buf, size, "%s", t);
			else
				add(buf, size, "A signalling command BLEak does not know."), known = 0;
		} else if (cid >= 0) {
			add(buf, size, "Data on L2CAP channel 0x%04X, which BLEak does not decode; channels from 0x0040 "
				       "up are opened as needed.", cid);
		}
		return known;
	}
	add(buf, size, h4[0] == 5 ? "ISO data: timed data, such as audio, of an isochronous stream (LE Audio)." :
		       "A packet of a type HCI does not have.");
	return h4[0] == 5;
}

/* ---- the fields ------------------------------------------------------------------------------- */

static const struct text ad_types[] = {
	{ 0x01, "How it may be found: bit 0 limited discoverable (for a short time, as in a pairing mode), bit "
		"1 general discoverable (always), bit 2 no Bluetooth Classic (BR/EDR). Connectable adverts "
		"need it." },
	{ 0x02, "Services the device offers, by their 16-bit numbers from the Bluetooth SIG (0x180F battery, "
		"0x180A device information; 0xFCxx–0xFExx belong to members). Incomplete: it has more than it lists "
		"here." },
	{ 0x03, "The services the device offers, by their 16-bit numbers from the Bluetooth SIG (0x180F "
		"battery, 0x180A device information; 0xFCxx–0xFExx belong to members): all of them." },
	{ 0x04, "Services by a 32-bit number; incomplete: it has more." },
	{ 0x05, "Services by a 32-bit number: all of them." },
	{ 0x06, "Services by a full 128-bit UUID, usually the maker's own; incomplete: it has more." },
	{ 0x07, "Services by a full 128-bit UUID, usually the maker's own: all of them." },
	{ 0x08, "A shortened name: the full one did not fit." },
	{ 0x09, "The device's name, as it calls itself." },
	{ 0x0A, "The power the advert was sent with, in dBm. TX power minus the RSSI is the path loss: the "
		"larger, the farther." },
	{ 0x0D, "A Bluetooth Classic device class, from a device that does both." },
	{ 0x10, "Vendor, product and version numbers (the Device ID profile)." },
	{ 0x12, "The connection intervals the device would like, in 1.25 ms steps." },
	{ 0x14, "Services the device looks for on others: it asks a device that has one to connect to it." },
	{ 0x15, "Services, by 128-bit UUID, that the device looks for on others." },
	{ 0x16, "Data that belongs to one service: its UUID first, then that service's own format. Google Fast "
		"Pair (0xFE2C), Exposure Notification (0xFD6F) and Eddystone (0xFEAA) use it." },
	{ 0x17, "The public address of the device it wants to reach." },
	{ 0x18, "The random address of the device it wants to reach." },
	{ 0x19, "What sort of device it says it is: a category (the top 10 bits) and a subcategory (the low 6), "
		"such as 0x0841 speaker. Phones choose an icon by it." },
	{ 0x1A, "How often it advertises, in 0.625 ms steps." },
	{ 0x1B, "Its own address, in the data as well." },
	{ 0x1C, "Which roles it can take (central, peripheral, both) and which it prefers." },
	{ 0x20, "Data that belongs to one service, by its 32-bit number first." },
	{ 0x21, "Data that belongs to one service, by its 128-bit UUID first." },
	{ 0x24, "A web address; its scheme (https:) is coded in one character." },
	{ 0x27, "The LE features of its link layer." },
	{ 0x2A, "A Bluetooth Mesh network message." },
	{ 0x2B, "A Bluetooth Mesh beacon, of a device that is or is not part of a mesh network yet." },
	{ 0x2C, "Where and how to receive an LE Audio broadcast group: its timing, PHY and whether it is "
		"encrypted." },
	{ 0x2D, "The code that decrypts a broadcast." },
	{ 0x2E, "Lets a member of a coordinated set (the two earbuds of one pair) be recognised by whoever "
		"knows the set's key." },
	{ 0x30, "The name of an Auracast broadcast." },
	{ 0x31, "AD fields encrypted with a key shared beforehand." },
	{ 0xFF, "Data in a company's own format. Its first two bytes (least significant first) are the "
		"company's number from the Bluetooth SIG: 0x004C Apple, 0x0006 Microsoft, 0x0075 Samsung. Apple "
		"devices put their Continuity messages here: Nearby Info, Find My, AirPods status." },
};

/* the AD type of a field named as ble_ad_name() names it, the name cut to the label's size */
static int ad_type_of(const char *label)
{
	size_t n = strlen(label), most = sizeof(((struct dfield *)0)->label) - 1;

	for (size_t i = 0; i < sizeof(ad_types) / sizeof(ad_types[0]); i++) {
		const char *name = ble_ad_name(ad_types[i].code);

		if (!strncmp(name, label, n) && (!name[n] || n == most))
			return ad_types[i].code;
	}
	return -1;
}

/* by label: what a field is for, the same wherever it comes */
static const struct { const char *label, *text; } general[] = {
	{ "Packet type",
	  "The first byte, which frames the packet on the line between BLEak and the controller: 1 a command, 2 "
	  "ACL data, 4 an event, 5 ISO data. It does not go over the air." },
	{ "Event",
	  "The event's code. 0x3E (LE Meta) holds every LE event, with a subevent code after it." },
	{ "Parameter length",
	  "How many bytes of parameters follow: up to 255." },
	{ "Subevent",
	  "Which LE event this is, inside LE Meta." },
	{ "Command packets",
	  "How many more commands the controller can take now: BLEak waits for this before it sends the next "
	  "(flow control for commands)." },
	{ "Return parameters",
	  "What the command gives back after its status; their layout depends on the command." },
	{ "Reports",
	  "How many adverts this event carries; the controller may put several in one event." },
	{ "RSSI",
	  "How strongly the badge received it, in dBm: about -40 is close by, -90 at the edge of reach. Walls, "
	  "bodies and the antennas' angle change it too, so it is a rough distance only." },
	{ "Primary PHY",
	  "The PHY the advert came on: 1M (1 Mbit/s) or Coded (long range, 125 or 500 kbit/s)." },
	{ "Secondary PHY",
	  "The PHY of the packets the advert pointed to on a data channel: 1 = 1M, 2 = 2M, 3 = Coded; 0 = none, "
	  "everything came on the advertising channels." },
	{ "TX power",
	  "The power the device says it sent with, in dBm; 127 when it does not say. TX power minus the RSSI is "
	  "the path loss." },
	{ "Advertising SID",
	  "The number of the advertising set (0 to 15): one device can send several sets, such as a broadcast "
	  "and an ordinary advert, each with its own data." },
	{ "Periodic interval",
	  "The device also sends periodic advertising: adverts at this fixed rhythm, in 1.25 ms steps, on the "
	  "data channels. ■ › Follow periodic advertising shows what they carry." },
	{ "Sync handle",
	  "The controller's number for a periodic advertising train it follows." },
	{ "PHY",
	  "The PHY it was received on: 1 = 1M, 2 = 2M, 3 = Coded." },
	{ "Data status",
	  "Whether this part completes the data: long data comes in parts (more to come); cut off means the "
	  "controller missed a part and the rest will not come." },
	{ "BISes",
	  "How many broadcast isochronous streams the group has: one per audio channel, as a rule." },
	{ "Subevents (NSE)",
	  "How many times each stream may send in an ISO interval: new data plus repetitions." },
	{ "ISO interval",
	  "The time between the group's events, in 1.25 ms steps: usually one audio frame (10 or 7.5 ms)." },
	{ "Burst number (BN)",
	  "How many new packets each stream sends per ISO interval." },
	{ "Pre-transmission offset",
	  "How many intervals ahead packets may be sent early, a second chance for a receiver; 0 none." },
	{ "Repetitions (IRC)",
	  "How often each packet is repeated within an interval, so a receiver that missed one gets it again." },
	{ "Max PDU",
	  "The longest packet a stream sends, in bytes." },
	{ "SDU interval",
	  "The time between the audio frames the sender puts in, in µs." },
	{ "Max SDU",
	  "The largest audio frame (SDU), in bytes: with LC3 the octets per frame." },
	{ "Framing",
	  "Unframed: each packet carries whole audio frames; framed: frames may be split over packets." },
	{ "Broadcast encryption",
	  "Encrypted: the streams need the Broadcast Code (a password) to be heard; open: anyone can listen." },
	{ "Role",
	  "Which side the badge is: the central starts a connection and sets its timing; the peripheral "
	  "advertised and was connected to." },
	{ "Scan interval",
	  "How often the controller starts listening, in 0.625 ms steps." },
	{ "Scan window",
	  "How long the controller listens each time, in 0.625 ms steps; as long as the interval: all the time." },
	{ "Enable",
	  "On or off." },
	{ "Filter duplicates",
	  "With yes the controller reports each address only once per scan, which hides changes in the signal; "
	  "BLEak says no." },
	{ "Supervision timeout",
	  "How long the link may go without a packet before both sides call it lost (Connection Timeout, 0x08). "
	  "Sent in 10 ms steps." },
	{ "Latency",
	  "Peripheral latency: how many connection events in a row the peripheral may skip when it has nothing "
	  "to send, to save power." },
	{ "Interval",
	  "The connection interval: the time between connection events, in 1.25 ms steps (7.5 ms to 4 s). At "
	  "each event both sides may send; a short interval is fast and costs more power." },
	{ "Interval min",
	  "The shortest connection interval asked for, in 1.25 ms steps." },
	{ "Interval max",
	  "The longest connection interval asked for, in 1.25 ms steps." },
	{ "Max TX octets",
	  "The longest link layer payload the badge now sends: 27 bytes by default, up to 251 with longer "
	  "packets." },
	{ "Max RX octets",
	  "The longest link layer payload the badge now receives: 27 bytes by default, up to 251." },
	{ "TX PHY",
	  "The PHY the badge sends with: 1 = 1M (the default), 2 = 2M (twice as fast, less reach), 3 = Coded "
	  "(long range)." },
	{ "RX PHY",
	  "The PHY the badge receives with: 1 = 1M, 2 = 2M, 3 = Coded." },
	{ "Encryption",
	  "On: from now on the link's packets are encrypted (AES-CCM), and attributes that need encryption can "
	  "be read." },
	{ "Handles",
	  "How many connections this event reports on." },
	{ "Completed",
	  "A connection's handle and how many of BLEak's ACL packets the controller sent on it since its last "
	  "report: BLEak may send that many more." },
	{ "BD_ADDR",
	  "The controller's public address: the badge's own Bluetooth address." },
	{ "Remote key X",
	  "Half (X) of the other device's P-256 public key, from its Pairing Public Key." },
	{ "Remote key Y",
	  "Half (Y) of the other device's P-256 public key." },
	{ "Key X",
	  "Half (X) of the controller's new P-256 public key." },
	{ "Key Y",
	  "Half (Y) of the controller's new P-256 public key." },
	{ "DHKey",
	  "The shared secret both sides computed; the pairing's keys are derived from it. It never goes over the "
	  "air." },
	{ "L2CAP length",
	  "The length of the whole L2CAP frame. When it is longer than this packet, the rest comes in "
	  "continuing fragments." },
	{ "Channel",
	  "The L2CAP channel: 0x0004 ATT, 0x0005 LE signalling, 0x0006 SMP; from 0x0040 up, channels opened as "
	  "needed." },
	{ "Fragment",
	  "The rest of an L2CAP frame that began in an earlier packet." },
	{ "Timeout",
	  "How long the link may go without a packet before it counts as lost." },
	{ "Identifier",
	  "Pairs a request with its response." },
	{ "Result",
	  "Whether the central accepted the new timing." },
	{ "Client MTU",
	  "The largest ATT packet the client can receive; both sides use the smaller of the two MTUs. With the "
	  "default of 23 a read gives 22 bytes at a time." },
	{ "Server MTU",
	  "The largest ATT packet the server can receive; both sides use the smaller of the two MTUs." },
	{ "Starting handle",
	  "The first handle of the range to search; 0x0001 is the start of the table." },
	{ "Ending handle",
	  "The last handle of the range to search; 0xFFFF is the end of the table." },
	{ "Format",
	  "Whether the types that follow are 16-bit numbers or full 128-bit UUIDs." },
	{ "Length",
	  "The length of each item that follows: every item in one response has the same length." },
	{ "Service",
	  "A service: its first handle, its last handle and its UUID. Everything between belongs to it." },
	{ "Characteristic",
	  "A characteristic's declaration: its handle, its properties (what one may do with it: read, write, "
	  "notify), the handle of its value and its UUID." },
	{ "Offset",
	  "Where in a long value to read or write from; a long value takes several requests." },
	{ "Request",
	  "The request that failed." },
	{ "IO capability",
	  "What the device has for pairing: a display, yes and no buttons, a keyboard, or nothing. With "
	  "NoInputNoOutput on either side only Just Works is possible, which does not protect against a man in "
	  "the middle." },
	{ "OOB data",
	  "Whether it has pairing data that came another way, such as over NFC." },
	{ "AuthReq",
	  "What it asks of the pairing: bonding (keep the keys for later), MITM (protection against a man in the "
	  "middle: a passkey or comparing numbers), SC (LE Secure Connections, with P-256) and keypress "
	  "(report key presses)." },
	{ "Max key size",
	  "The longest encryption key it supports, 7 to 16 bytes; the shorter of the two is used." },
	{ "Initiator keys",
	  "Which keys the central will hand out after pairing: EncKey the long-term key (legacy pairing), IdKey "
	  "the IRK and identity address, SignKey the CSRK." },
	{ "Responder keys",
	  "Which keys the peripheral will hand out after pairing: EncKey the long-term key (legacy pairing), IdKey "
	  "the IRK and identity address, SignKey the CSRK." },
	{ "Public key X",
	  "Half (X) of a P-256 public key, 32 bytes, least significant first." },
	{ "Public key Y",
	  "Half (Y) of a P-256 public key." },
	{ "Confirm value",
	  "The commitment: a value made from the random number the sender reveals later." },
	{ "Random value",
	  "The random number behind the earlier confirm value." },
	{ "IRK",
	  "The identity resolving key: with it the other device recognises this one's resolvable private "
	  "addresses." },
	{ "CSRK",
	  "The signature key, for signed writes." },
	{ "DHKey check",
	  "The proof that the sender computed the same DHKey." },
	{ "Group type",
	  "The type of group to look for: 0x2800 a primary service, 0x2801 a secondary one." },
	{ "Type",
	  "The attribute type to look for: 0x2803 a characteristic's declaration, or a characteristic's own "
	  "UUID." },
	{ "Code",
	  "Which SMP command this is." },
	{ "Data",
	  "The bytes of the command, which BLEak shows without decoding." },
};


/* whether field i lies in an EnOcean AD structure (manufacturer data of 0x03DA) */
static int enocean_under(const uint8_t *h4, int len, const struct dec *d, int i)
{
	while (i > 0 && d->f[i].depth > 2)
		i--;
	return d->f[i].depth == 2 && byte(h4, len, d->f[i].off + 1) == 0xFF &&
	       byte(h4, len, d->f[i].off + 2) == 0xDA && byte(h4, len, d->f[i].off + 3) == 0x03;
}

static int field_about(const uint8_t *h4, int len, const struct dec *d, int i, char *buf, int size)
{
	const struct dfield *f = &d->f[i];
	const char *l = f->label, *t;
	int b = byte(h4, len, f->off), att = d->layer == DL_ATT && f->depth == 2;
	int smp = d->layer == DL_SMP && f->depth == 2, ad;

	/* the ones whose meaning depends on where they are */
	if (!strcmp(l, "Opcode")) {
		if (att)
			add(buf, size, "The ATT operation. Bit 6 (0x40) marks a command, which gets no response; bit 7 "
				       "(0x80) a signed one.");
		else if (h4[0] == 1)
			add(buf, size, "The command's number: the OGF in its top 6 bits names its group (0x08 LE, 0x03 "
				       "controller, 0x04 information, 0x01 link control), the OCF in the low 10 bits "
				       "the command. Sent least significant byte first.");
		else
			add(buf, size, "The command this event answers.");
		return 1;
	}
	if (!strcmp(l, "Handle")) {
		if (att)
			add(buf, size, strstr(f->value, "·") ? "An attribute's handle with what the server "
				       "says about it." : "An attribute handle: the server's number for one entry in its "
				       "table (a service, a characteristic's declaration, its value, a descriptor). "
				       "Handles mean something on this device only.");
		else
			add(buf, size, "The connection handle: the controller's number for one link, 12 bits. Every ACL "
				       "packet and every event about the connection names it.");
		return 1;
	}
	if (!strcmp(l, "Data length")) {
		add(buf, size, d->layer == DL_ADV ? "How many bytes of AD fields follow: at most 31 in a legacy "
						     "advert, more in an extended one." :
						     "How many bytes of L2CAP follow in this packet.");
		return 1;
	}
	if (!strcmp(l, "Status")) {
		if (h4[0] == 4 && byte(h4, len, 1) == 0x0F && b == 0)
			add(buf, size, "0, pending: the controller took the command, and its outcome comes in a later "
				       "event.");
		else if (b == 0)
			add(buf, size, "0: success.");
		else
			add(buf, size, "An HCI error code. %s", (t = FIND(hci_errors, b)) ? t : "BLEak does not know "
				       "this one.");
		return 1;
	}
	if (!strcmp(l, "Reason")) {
		if (smp) {
			add(buf, size, "Why pairing stopped. %s", (t = FIND(smp_errors, b)) ? t : "");
		} else {
			add(buf, size, "Why the connection ends, as an HCI error code. ");
			if ((t = FIND(hci_errors, b)))
				add(buf, size, "%s", t);
		}
		return 1;
	}
	if (!strcmp(l, "Error")) {
		add(buf, size, "Why the server refused. %s", att_error(b));
		return 1;
	}
	if (!strcmp(l, "Event type")) {
		if (byte(h4, len, 3) == 0x02 && (t = FIND(adv_kinds, b))) {
			add(buf, size, "The kind of advert. %s", t);
		} else {
			add(buf, size, "What the advert allows, as bits: 0 connectable, 1 scannable, 2 directed, 3 a scan "
				       "response, 4 a legacy advert; bits 5 and 6 say whether its data is complete.");
		}
		return 1;
	}
	if (strstr(l, "ddress type")) {
		add(buf, size, "Public (a fixed address from the maker) or random (chosen by the device).");
		addr_about(h4, len, d, i, buf, size);
		return 1;
	}
	if (f->len == 6 && strstr(l, "ddress")) {
		add(buf, size, "A Bluetooth address, shown most significant byte first; HCI and the air carry it the "
			       "other way round.");
		addr_about(h4, len, d, i, buf, size);
		return 1;
	}
	if (!strcmp(l, "Flags") && att) {
		add(buf, size, "1 writes the queued values, 0 throws them away.");
		return 1;
	}
	if (!strcmp(l, "Value")) {
		add(buf, size, att && (byte(h4, len, 9) == 0x06) ? "The value to look for: the UUID of the service "
			       "the client wants." : "The attribute's bytes. What they mean depends on the "
			       "characteristic (its UUID); BLEak shows text as text, else the bytes.");
		return 1;
	}
	if (!strcmp(l, "Parameters")) {
		add(buf, size, "Bytes BLEak shows without decoding them, in the order the Core specification lists "
			       "this %s's parameters.", h4[0] == 1 ? "command" : h4[0] == 4 ? "event" : "message");
		return 1;
	}
	if (!strcmp(l, "EDIV") || !strcmp(l, "Rand")) {
		add(buf, size, "%s: with %s it names a long-term key from a legacy pairing, so that a later connection "
			       "can ask for the right one. Secure Connections keys have both 0.",
		    !strcmp(l, "EDIV") ? "The encrypted diversifier" : "A random number",
		    !strcmp(l, "EDIV") ? "Rand" : "EDIV");
		return 1;
	}
	if (!strcmp(l, "LTK")) {
		add(buf, size, "The long-term key from a pairing: it encrypts later connections without pairing again. "
			       "%s", h4[0] == 1 ? "Here it goes only from BLEak to its controller, never over the air."
						: "It travels over the link that is encrypted by now.");
		return 1;
	}
	if (!strcmp(l, "Identity address")) {
		add(buf, size, "The device's fixed address, which its private addresses resolve to.");
		addr_about(h4, len, d, i, buf, size);
		return 1;
	}
	if (!strcmp(l, "ATT") || !strcmp(l, "SMP") || !strcmp(l, "LE signalling")) {
		add(buf, size, "%s", !strcmp(l, "ATT") ? "The Attribute Protocol message inside the L2CAP frame." :
				     !strcmp(l, "SMP") ? "The Security Manager message inside the L2CAP frame." :
				     "The signalling message inside the L2CAP frame.");
		return 1;
	}
	/* what formats.c reads in an AD structure (any but EnOcean's): under it, the structure's bytes */
	if (d->layer == DL_ADV && f->depth == 3 && !enocean_under(h4, len, d, i)) {
		add(buf, size, "What BLEak reads in this AD field, after the format of the device's maker or of the "
			       "standard it follows (BLEak's README names the source of each). The bytes marked are the "
			       "whole field.");
		return 1;
	}
	/* the parts of an EnOcean telegram */
	if (d->layer == DL_ADV && f->depth == 3) {
		static const struct { const char *label, *text; } eno[] = {
			{ "Sequence counter", "EnOcean: a counter the device adds one to for every telegram. Each telegram "
			  "goes out several times with the same counter; a receiver takes a counter only when it is higher "
			  "than the last, so a telegram recorded and sent again is refused." },
			{ "Switch status", "EnOcean pushbutton: bit 0 is the energy bar (1 pressed, 0 released), bits 1 to 4 "
			  "the contacts A0, A1, B0 and B1. Pressing powers the radio; the press and the release are two "
			  "telegrams." },
			{ "Optional data", "Up to 4 bytes the owner set over NFC, sent with every press; the signature "
			  "covers them." },
			{ "Signature", "AES-128 CCM over the telegram (from the length byte to the data) with the device's "
			  "own key; the nonce is the address and the counter. A changed byte, address or counter gives "
			  "another signature. Without the key it cannot be checked: BLEak learns a key from a "
			  "commissioning telegram, or from ■ › EnOcean key… on the device." },
			{ "Security key", "The device's own AES-128 key, sent in the clear in learn mode (commissioning). "
			  "Whoever hears it can check this device's telegrams, and make new ones. BLEak keeps it." },
			{ "Static address", "The address again, in the payload, for receivers (such as iPhones) that do "
			  "not get an advert's address." },
		};

		for (size_t k = 0; k < sizeof(eno) / sizeof(eno[0]); k++)
			if (!strcmp(eno[k].label, l)) {
				add(buf, size, "%s", eno[k].text);
				return 1;
			}
		add(buf, size, "A field of an EnOcean sensor: a descriptor byte (the size in bits 7-6, the type in "
			       "5-0), then the value, least significant byte first. %s",
		    !strcmp(l, "Temperature") ? "In 0.01 °C, signed." : !strcmp(l, "Voltage") ? "The supply, in 0.5 mV." :
		    !strcmp(l, "Energy level") ? "The energy store, in 0.5 %." : !strcmp(l, "Light") ? "In lux." :
		    !strcmp(l, "Humidity") ? "Relative humidity, in 0.5 %." : !strcmp(l, "Acceleration") ?
		    "Bits 31-30 why it was sent, then three 10-bit values: (value - 512) / 100 g." :
		    !strcmp(l, "Magnet contact") ? "1 open, 2 closed." : "A type BLEak does not know; the size lets "
		    "a receiver skip it.");
		return 1;
	}
	/* an AD field of an advert */
	if (d->layer == DL_ADV && f->depth == 2 && (ad = ad_type_of(l)) >= 0) {
		add(buf, size, "An AD field (type 0x%02X): length, type, data. %s", ad, FIND(ad_types, ad));
		return 1;
	}
	if (d->layer == DL_ADV && f->depth == 2) {
		add(buf, size, "An AD field of a type BLEak does not know (0x%02X).", byte(h4, len, f->off + 1));
		return 0;
	}
	for (size_t k = 0; k < sizeof(general) / sizeof(general[0]); k++)
		if (!strcmp(general[k].label, l)) {
			add(buf, size, "%s", general[k].text);
			return 1;
		}
	return 0;
}

int ex_field(const uint8_t *h4, int len, const struct dec *d, int i, char *buf, int size)
{
	buf[0] = 0;
	if (i < 0 || i >= d->n || len < 1)
		return 0;
	if (field_about(h4, len, d, i, buf, size))
		return 1;
	add(buf, size, "A field BLEak shows as it is.");
	return 0;
}
