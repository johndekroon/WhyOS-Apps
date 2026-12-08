# BLEak

BLEak shows which Bluetooth LE devices are near the badge, what each one sends and what it gives
away when you connect: from a first look around (what is here, whose is it, can it be followed)
down to the bytes of one advert and the GATT table of one device, with a recording you open later
in Wireshark.

## Screens

| Screen | What it shows | Keys |
|---|---|---|
| The list | One row per address: name (its own, else what it said over GATT, else one derived from the advert in grey, such as "Find My accessory"; one carried over from a changed address ends in ?), chips for its kind (TRACKER, BEACON, SENSOR, CONN) and what you set or BLEak found (WATCHED, PAIRED, FOLLOWED, NEW NAME for a minute after Identify), the address, its type and the vendor, the signal and how long ago it was seen. A row whose address changed is dimmed and says where it went. The filter bar names the filters that are on | Enter details, ■ options, ▲ pause or scan, ✕ identify, letters filter |
| A device | Three tabs, ← →: Overview (address and what its type means, vendor, what it said over GATT, pairing, its earlier or later address when it was followed, kind in a word from its appearance or tags, advert type and interval, TX power and path loss, first and last seen, signal with the -70 line, for an EnOcean device its key, its sensor's values and its last telegrams, notes: yellow for privacy, grey for information), Data (every AD field decoded, with what its bytes are), Raw (the bytes of the advert and the scan response, and the last 16 different payloads while the screen is open) | ■ options (watch or stop watching, an EnOcean device's key, its packets, save adverts, JSON to the log), ▲ connect (connectable devices), ✕ hunt |
| Hunt | One device's signal, smoothed over 1, 2 or 5 s: the number, Very close / Near / Far, a trend, the peak, a meter from −100 to −30 dBm and the last 60 s; a tick through the sound output that speeds up as the signal gets stronger. With no advert for three of its intervals (3 s at least) the reading turns grey, says how long, and the tick stops. A paused scan goes on again for Hunt, and Hunt follows the device to a new address when BLEak follows it | ■ smoothing, ▲ mute or unmute |
| GATT | The services and characteristics of a connected device, their properties (R, W, WnR, N, I), the value, and whether a read worked ("open") or was refused for want of security ("needs pairing"); the link's state as a chip at the top right (CONNECTED, ENCRYPTED, AUTHENTICATED, PAIRING, READING). Esc disconnects | Enter a characteristic, ▲ read all, ✕ pair (until the link is encrypted), ■ what the characteristic in focus can do, pair (again), packets of this device, save as JSON, disconnect, forget pairing |
| A characteristic | UUID, handles (and the CCCD's), properties spelled out, the security outcome, the value as HEX, TEXT or U8, the notifications as they come and how many; a message after each read, write and switch | ▲ write or read, ✕ notify on or off, ← → format, ■ what it can do, save or clear the log |
| Filter, Record | Forms: what the list shows; a recording's name and formats | Filter: ▲ reset; Record: ▲ start |
| Recording | The recording that runs: its files and what it wrote so far | ▲ stop; Esc back to the list while it goes on |
| Recordings | The recordings on the card, the newest first, with their formats and size | Enter its devices (from its CSV, the strongest first; Enter on one shows its packets, ▲ all packets), ■ Packets, Delete… |
| Kept on the badge | The devices you watch, the ones paired with, the EnOcean keys, and how many names were read over GATT | Enter stops watching one, forgets a pairing or a key, or forgets all names (each asks first) |
| Packets | Every HCI packet, live or of a recording: a coloured tag per layer (ADV, CMD, EVT, ACL, L2CAP, ATT, SMP; errors in red), a line that says what it is (with the device's name), the time, the direction, its number and size; the bar names the filter and the find, and how many packets a paused view missed | Enter the packet, ▲ pause or follow (live), ✕ next (after ■ Find…), ■ follow the device of the packet in focus, filter, find, show all, save these packets as a pcapng, clear (asks), letters filter |
| A packet | Its fields layer by layer (HCI, L2CAP, ATT or SMP, the AD fields of an advert) and its bytes, the bytes of the field in focus marked | ← → the packet before or after it, ■ follow its device (live; in a recording only its device's packets), find these bytes, write it to the log, ◆ what the packet and the field in focus mean |

Typing on the list filters on name, address and vendor, also on part of an address ("2c:91");
Esc clears the filter. The list redraws at most once a second and changes its order at most once
every 3 s, and not within 5 s of a key that moved the focus; the focus stays on its device and on
its place on the screen. By signal the order follows each device's signal smoothed over about 4 s,
and a device passes the one above it only when it is 6 dB stronger, so signals that waver by a few
dB leave the list as it is.

The ■ options of the list: first the device in focus (Details, Connect, Hunt, Watch this device…
or Rename the watch… and Stop watching, Packets of this device, Save adverts), under a line the
list's own (All packets, Filter…, Sort by… with the present order on the right, Start recording…
or Stop recording…, Recordings, Identify unnamed devices…, Kept on the badge, and Clear list… in
red). Esc on the list closes BLEak; while it records it asks first, since closing ends the
recording (the logo key leaves BLEak running instead).

A device that sends periodic advertising (adverts at a fixed rhythm on the data channels, which
LE Audio broadcasts use for their BASE and BIGInfo) shows its rhythm on Overview, and its ■ menu
has Follow periodic advertising: the controller synchronises to the train (LE Periodic Advertising
Create Sync, while scanning), and Overview shows what the train carries, read like an advert's
data, with a broadcast's BASE in words (codec, sampling rate, frame, octets and bit rate, the
channel of each BIS, the content) and its BIGInfo (the streams, ISO interval, open or encrypted).
The train is followed until Stop following periodic advertising, another device's train, or the
controller losing it (nothing heard for six intervals). Reports come in the packet view and the
pcapng with the other HCI events.

The list, a device's tabs, GATT, a characteristic and the recordings are drawn as the design's
frosted panel (the SDK's lists with `paint`): rows that open something take the focus, rows that
only tell something do not, and ↑ ↓ scroll through those.

## Watching

Watch this device… keeps an address under a name you give it. When it shows up while BLEak runs
(for the first time, or after at least 5 minutes away), a pop-up says so on every screen but Hunt,
with a chime: Hunt it, Quiet for 5 min (Esc too), Stop watching. An address that changes (RPA,
NRPA) cannot be watched for long; the dialog says so first. On a watched device ■ offers Rename
the watch… and Stop watching; ■ › Kept on the badge lists every watch. The watch list is
`APP_CONFIG/watch`.

## Names read over GATT

Many devices send no name in their adverts, and BLEak can only guess at one ("Apple device ·
Nearby Info"). Connecting reads what the device says about itself: GAP's Device Name and Device
Information's Model Number and Manufacturer Name (a Mac answers "Mac17,15" and "Apple Inc.").
BLEak keeps these for the address, in `APP_CONFIG/known` (64 addresses, the one read longest ago
goes), and from then on names the device by its Device Name, else its model: in the list, its
title, the filter, the sort and a recording's CSV, also in a later run. Overview shows them as
"Over GATT". A name the device sends itself comes first.

✕ on the list, Identify, does this for every connectable device without a name that the list
shows: after a question (the devices can see the badge), BLEak connects to each in turn, the
strongest first (at most 32, those heard within 10 s before ✕), reads, and disconnects; at most
15 s each, Esc stops it. The scan is off meanwhile; the busy pop-up names the device and its step.
At the end a dialog says how many it named, how many did not answer and how many had gone, and the
named ones carry NEW NAME in the list for a minute. Identify only reads.

## Following an address that changes

Phones, computers and trackers use a private address (RPA) that changes about every quarter of
an hour, and their adverts change with it, so that they cannot be followed. The address is the
key of the list, so after a change the device is a new row. BLEak guesses which new address is a
device that changed its own (Settings › Follow address changes, on by default), and does so only
when everything points one way:

- the old address falls silent just as the new one starts (within three of its advert intervals,
  5 s at most), both are RPAs, and the scan ran all along: from before the old one's last advert
  until 3 s before the new one's first (a pause, a connection or a change of settings hides what
  changed meanwhile);
- both were heard at least six times, and their adverts are alike: the same AD fields in the same
  order and lengths, the same values where they do not change with the address (flags, name, TX
  power, service UUIDs, appearance, vendor; for Apple the same Continuity messages and lengths),
  the same advert type, PHY and scan response;
- the same rhythm (median intervals within a quarter of each other) and signal (6 dB at most);
- no other address fell silent then that is alike, and no other new one started then that the old
  one could have become, however few times it was heard.

The new row then says FOLLOWED and the old one ADDRESS CHANGED, Overview shows the earlier address, and a name from GATT comes
along as a guess (in grey, not kept in `known`). When the old address is heard again, the guess
is undone. Identify reads followed devices again and logs whether the guess held.

## Files

A recording, saved adverts and a GATT table go to the app's folder on the SD card
(`/mnt/sd/badge/appdata/bleak`):

| File | What |
|---|---|
| `NAME.pcapng` | Every HCI packet, link type 201 (`BLUETOOTH_HCI_H4_WITH_PHDR`): Wireshark decodes the commands, events and ATT. A pause leaves a comment on the next packet |
| `NAME.jsonl` | Every advert: `ts`, `address`, `address_type`, `rssi`, `phy`, `event_type`, `data_hex`, `fields` (each AD field decoded) |
| `NAME.csv` | Written at the stop, a row per device: `address`, `address_type`, `name`, `vendor`, `company_id`, `first_seen`, `last_seen`, `adverts`, `rssi_last`, `rssi_max`, `tags`, `watch_name`, `name_guess` (BLEak's name for a device without one) |
| `adverts-ADDRESS.jsonl` | Save adverts…: the device's payloads as JSON lines |
| `gatt-ADDRESS.json` | Save GATT as JSON |

## Settings

Scan type (Active, which asks for scan responses and lets the device see the badge, or Passive),
PHY (1M, or 1M + Coded), Radio time (Balanced scans 50 ms of every 100
and leaves room for Wi-Fi on the same radio; Continuous scans all the time), Hide weaker than,
Forget devices after (1, 5, 15, 60 minutes or never; watched devices stay), Follow address
changes, Alert sound, Hunt sound.

## How it works

BLEak binds hci0 as a user channel (`HCI_CHANNEL_USER`), as `ble_scan` does, and speaks HCI
itself: LE Set (Extended) Scan Parameters and Enable with duplicates not filtered, so every
advert brings a new signal value. It scans extended whenever the controller can, since only
extended scanning reports extended adverts (LE Audio broadcasts, periodic advertising); with a
controller that cannot, it scans legacy adverts on 1M. The C6 starts its controller only on request, and the sandbox
does not let an app make that request: apprun makes it before it starts an app with the
`bluetooth` permission (unless Settings has Bluetooth off), and hci0 is there a few seconds
later. Without a controller after 20 s BLEak says that Bluetooth did not start. One program at a time can hold the controller. When the sound
output is the Bluetooth broadcast, it pauses while BLEak is in front: apprun tells sysui that an
app with the `bluetooth` permission is in front, and sysui stops `auracast` until that app is
paused or ends (`docs/SOUND.md`). While another program (`ble_scan`, `ble_adv`, `auracast`) has the
controller, BLEak tries eight times 500 ms apart and then says that Bluetooth is in use; Enter
tries again. The logo key pauses BLEak like any app: it closes the channel, so the controller is
free meanwhile (the broadcast goes on the air again), and scans again when it comes back.

Connecting is LE Create Connection with a 5 s limit (a link that fails to be established, 0x3E,
when the first connection event is missed, is tried twice more before BLEak says it could not
connect), then a small ATT client of BLEak's own over
L2CAP channel 4 in ACL packets: Exchange MTU (247), Read By Group Type, Read By Type, Find
Information, Read and Read Blob, Write Request and Write Command, the CCCD for notifications and
indications. The scan is off while the connection lasts; the controller has one radio. Read all
only reads; BLEak writes only what you type in Write.

## Packets

BLEak keeps every HCI packet it sends and gets in memory (the newest 8192, or 256 kB of them),
whether it records or not. ■ › All packets on the list shows them all, ■ › Packets of this device
on the list, a device or the GATT screen those of that device: its adverts, connecting to it, its
ATT and SMP and its disconnection, as they happen. The list follows the newest packet until ▲
pauses it. Each opening starts with every kind of packet and no time window.

While the view is paused, the ring keeps what it has: a new packet that finds no room is not kept,
and the bar says how many were missed (a recording on the card still gets every packet). Opening a
packet pauses the view, so the list is as it was when you come back. With the focus moved off the
newest packet, newer packets go on pushing older ones out until the one in focus is the oldest;
then the view pauses. ▲ follows the newest again and lets the ring drop the oldest; so does leaving
the packet view. ■ › Follow this device, on a packet or on the list, shows that device's packets
from then on, following. ■ › Save these packets… writes the packets in the list, as filtered, to
`NAME.pcapng` beside the recordings (the name asked, `packets-` and the time by default); it is in
Recordings… afterwards. A
recording's packets come from its pcapng (▲ on the recording, up to 131072 packets), read on the
card a little at a time.

`dec.c` decodes each packet: HCI commands and events by name with their parameters, advertising
reports with every AD field, ACL with L2CAP, ATT (each opcode, handles named from the GATT table
while the connection is up, values as text when they are text), the LE signalling channel and
SMP. Each field knows its bytes, so the packet's screen marks them in its hex dump.

◆ on a packet explains it, under the help's usual text: what kind of packet it is (a command to
the controller, an event from it, an advert the controller heard, ACL data to or from a device),
what this one does, and what the field in focus is for and what its value says, such as the kind
of address, why a connection ended or why a server refused a request. On the packet list ◆
explains the packet in focus. `explain.c` holds these texts, from the Core specification and the
Assigned Numbers: every command, event, LE event, ATT, SMP and signalling message that `dec.c`
names, every field it makes, and the HCI, ATT and SMP error codes. A help taller than the screen
scrolls with ↑ ↓.

The packet's screen shows a copy of the packet.

Typing filters on the summary, the fields' names and values, and, typed in hex ("4e912c",
"0c 20 02 01"), on the packet's bytes. ■ › Filter… shows one device (an address, part of one, or a
name; its connection follows from its Connection Complete), some kinds of packets, and a time of
day from and to. ■ › Find… looks for the same kinds of text without hiding the rest; ✕ goes to the
next packet with it.

## Pairing

✕ on the GATT screen (or ■ › Pair) pairs with the device after a question, since the device may
prompt its owner and its keys are kept (`smp.c`, the Security Manager as the central):
LE Secure Connections when the device offers it, legacy pairing when not. BLEak asks for MITM
protection and bonding and says it has a keyboard and a display, so the device's own means decide
how the keys are checked:

| The device has | Pairing |
|---|---|
| no display or keys | Just Works: encrypted, not authenticated |
| a display | it shows six digits, BLEak asks for them |
| keys | BLEak shows six digits to type there |
| a display and yes/no, or keys and a display | LE Secure Connections: both show a number, BLEak asks whether they are the same; legacy: a passkey, as above |

The P-256 key pair and the DHKey come from the controller (LE Read Local P-256 Public Key, LE
Generate DHKey, a new pair for each pairing; a public key that is our own sent back is refused);
AES-128, AES-CMAC and the Security Manager's functions are `crypt.c`. Once encrypted, BLEak reads
everything again: what needed security reads now. The keys the device hands out (its LTK with
legacy pairing, its IRK and identity address) are kept in `APP_CONFIG/bonds` (16 devices; they
are keys, so not on the card). A bonded device is encrypted with them as soon as it is connected
again, before anything is read; its private addresses resolve with its IRK, so it keeps its name
and shows PAIRED in the list whatever its address, with no guess. A device that asks to be paired
(a Security Request) gets a question: Pair or Not now. The pop-ups put the six digits to type or
compare in their title, grouped in threes; in a comparison the focus is on No. A failed pairing
says why in a sentence and offers Try again. BLEak hands out no keys of its own. The log shows
each SMP message.

| File | What |
|---|---|
| `bleak.c` | The screens, on the WhyOS SDK (`../../sdk/README.md`) |
| `hci.c` | The controller: the user channel, commands, scanning, the connection, ATT |
| `smp.c` | Pairing, encryption and bonds |
| `crypt.c` | AES-128, AES-CMAC and the Security Manager's functions (c1, s1, f4, f5, f6, g2, ah) |
| `dec.c` | A packet decoded: what it is, its fields and their bytes |
| `explain.c` | What a packet and each of its fields mean, for the help on the packet's screen |
| `enocean.c` | EnOcean's telegrams: what they say, their signatures (AES-128 CCM), the keys and the telegrams heard |
| `formats.c` | What other devices' adverts and the SIG's characteristics say |
| `pkt.c` | The packets: the live ring and a pcapng read back |
| `adv.c` | What an advert says: AD fields, tags, notes, derived names; the device list (at most 512 addresses: the one not seen for longest goes, a watched one stays) |
| `rec.c` | The files, the watch list and the names kept from GATT |
| `ids.c`, `ids.txt` | Names of company IDs and 16-bit UUIDs from the Bluetooth SIG's Assigned Numbers; `mkids.py` makes `ids.txt` from them |
| `sound.c` | Hunt's tick and the chime, through bsound (`../sound/bsound.h`) |

The tags follow public descriptions of those adverts:

| Tag | When |
|---|---|
| TRACKER | Apple manufacturer data of type 0x12 (Find My), service 0xFEED or 0xFEEC (Tile), 0xFD5A (Samsung SmartTag), 0xFEAA with frame 0x40 or 0x41 (Google's Find My Device network) |
| BEACON | iBeacon (Apple, 02 15), Eddystone (0xFEAA: UID, URL, TLM, EID), AltBeacon (BE AC) |
| SENSOR | BTHome (0xFCD2), Xiaomi MiBeacon (0xFE95), an EnOcean sensor's telegram, a name that starts with "GV" or "Govee" |
| CONN | A connectable advert (ADV_IND, ADV_DIRECT_IND, or an extended one with that bit) |

Hide phones and computers in the filter hides Apple Continuity adverts (Nearby Info, Handoff,
AirDrop, AirPlay and the like) and Microsoft's (Swift Pair, Connected Devices).

## EnOcean

EnOcean's Bluetooth LE devices send their telegrams as manufacturer data 0x03DA, without a
connection: the PTM 215B and PTM 216B pushbuttons (the press itself powers the radio; address
E215xxxxxxxx) and sensor modules such as the STM 550B (address E500xxxxxxxx). BLEak reads them
after EnOcean's user manuals:

| Telegram | What BLEak shows |
|---|---|
| A pushbutton's | Which contacts (A0, A1, B0, B1), pressed or released, and its optional data |
| A sensor's | Its fields: temperature, voltage, energy level, light, humidity, acceleration, magnet contact; a field of a type BLEak does not know is skipped by its size |
| Commissioning | The device's key, which it sends in the clear in learn mode |

Every telegram carries a sequence counter and a 32-bit signature: AES-128 CCM over the telegram
with the device's own key, the address and the counter as the nonce. BLEak learns a key from a
commissioning telegram (a pushbutton sends one after a long, a short and a long press of one
button; a sensor after a press of its LRN button), or it is typed under ■ › EnOcean key… on the
device: the 32 hex digits from the label, or the whole code beside its QR code (`30S…+Z…`). The
keys are kept in `APP_CONFIG/enocean` (32 devices; they are keys, so not on the card) and
forgotten under Kept on the badge. With a key, each new telegram's signature is checked: valid,
does not check out (another key, or a changed telegram), or valid with an older counter than one
already seen (sent again later). A PTM 216B that encrypts its status and data is decrypted with
the key. A device sends each telegram several times; BLEak takes each counter once and counts the
repeats.

The device's Overview shows the key, the sensor's last values and its last 12 telegrams, the
newest first; the list names such a device "EnOcean switch" or "EnOcean sensor". On the packet's
screen the telegram's parts sit under its manufacturer data, and ◆ explains them.

## Formats BLEak reads

`formats.c` turns these adverts into values. The device's Overview shows them under a heading of
their own, the Data tab and the packet view in their line, and a device without a name of its own
is named after them ("Ruuvi tag", "AirPods Pro", "Govee H5075"):

| Kind | Where | What BLEak shows | After |
|---|---|---|---|
| BTHome v2 | Service data 0xFCD2 | Every object of the format: temperature, humidity, pressure, power, energy, the binary sensors, buttons and dimmers, text; an encrypted one as encrypted | bthome.io, the format's specification |
| Ruuvi | Manufacturer data 0x0499, format 5 | Temperature, humidity, pressure, acceleration, battery, TX power, movements, sequence | docs.ruuvi.com, its test vectors |
| Xiaomi thermometers with pvvx's or atc1441's firmware | Service data 0x181A | Temperature, humidity, battery, count | The firmwares' READMEs, ble_monitor's tests |
| Xiaomi MiBeacon | Service data 0xFE95 | The product, and temperature, humidity, battery, light, moisture and conductivity when not encrypted | xiaomi-ble and ble_monitor (Home Assistant), reverse engineered |
| SwitchBot | Service data 0xFD3D (0x0D00) | The product; a Meter's temperature and humidity, a Contact Sensor's door, motion, light and button, a Motion Sensor's motion and light, a Bot's mode; the battery | SwitchBot's BLE API |
| Govee | Manufacturer data 0xEC88, 0x8801, and 0x0001 with a Govee name | Temperature, humidity, battery of the H5072/H5075, H5074, H5179, H5051/H5071, H5178 and the H51xx | govee-ble (Home Assistant), reverse engineered |
| Apple | Manufacturer data 0x004C | AirPods and Beats: model, where they are, left, right and case battery and charging; Nearby Info: what the device does, Wi-Fi; Find My: near or away from its owner, battery; Nearby Action; Handoff; AirPlay target's IPv4 address | furiousMAC's continuity dissector and papers, reverse engineered |
| Microsoft | Manufacturer data 0x0006 | Swift Pair: how it pairs, its name; Windows PCs' Connected Devices Platform beacon: the kind of device | Microsoft's documentation |
| Google Fast Pair | Service data 0xFE2C | Pairing mode and the model ID; otherwise the account key filter and the left, right and case battery | Google's Fast Pair specification |
| Samsung SmartTag | Service data 0xFD5A (0xFD59 not registered) | Its state and battery | Yu et al. (2022) and AirGuard, reverse engineered |
| Tile, Chipolo, Pebblebee | Service data 0xFEED/0xFEEC/0xFD84, 0xFE33/0xFE65, 0xFA25 | Which tracker it is | The SIG's member UUIDs, AirGuard |
| Eddystone | Service data 0xFEAA | UID, URL, TLM (battery, temperature, adverts, uptime), EID; Google's Find My Device trackers | Google's Eddystone specification |
| AltBeacon | Manufacturer data with 0xBEAC | ID, major and minor, RSSI at 1 m | The AltBeacon specification |
| Matter | Service data 0xFFF6 | Commissionable: discriminator, vendor and product ID | connectedhomeip |
| Auracast | Service data 0x1852, 0x1856 | Broadcast ID; open or encrypted, quality, programme, language | The SIG's BAP and PBP, after Bumble and Zephyr |
| LE Audio BASE | Service data 0x1851, in periodic advertising | Presentation delay; per subgroup the codec (LC3 or a vendor's), sampling rate, frame duration, octets per frame and bit rate, the content and programme; each BIS's channel | The SIG's BAP and the Assigned Numbers' Generic Audio LTVs |
| OKIN | 128-bit service 62741523-52f9-8864-b1ab-3b3a8d65950b | An adjustable bed motor (OKIN, Okimat) | ha-adjustable-bed, reverse engineered |

On the GATT screen the Bluetooth SIG's characteristics read in words too: heart rate (with skin
contact, energy and the last RR interval), body sensor location, temperature, humidity, pressure,
temperature measurement (IEEE 11073 FLOAT), PnP ID, cycling speed and cadence, running speed and
cadence, cycling power, weight, blood pressure (SFLOAT), date and time, current time, local time,
TX power, the preferred connection parameters, central address resolution, service changed, the
supported features, HID information and protocol mode (the GATT Specification Supplement).

## Vendors' GATT services

Some devices keep their own services under 128-bit UUIDs that their makers do not publish. BLEak
names the ones others have worked out, and shows their values in words:

| Device | Service | Characteristics |
|---|---|---|
| OKIN bed motors | Bed control (`62741523-52f9-8864-b1ab-3b3a8d65950b`) | Command (`62741525-…`: `04 02` and a 32-bit mask of the keys held, most significant byte first; head and feet up and down, the light, and stop in words, the other keys as their bits, which differ between remotes), status (`62741625-…`) |
| Philips Hue lamps | Light control (`932c32bd-0000-47a2-835a-a8d455b859dd`), device configuration (`0xFE0F`) | On/off (`…0002`: on or off), brightness (`…0003`: 1 to 254, in %), colour temperature (`…0004`: mired, in kelvin), colour (`…0005`), identify (`…0006`), combined control (`…0007`); its Zigbee address (`97fe6561-0001-…`) and the name it was given (`…0003`) |

A device that advertises Signify's `0xFE0F` without a name of its own is called "Philips Hue
device". A Hue lamp asks for pairing before it shows these values, and lets a new device connect
only while it is discoverable (the Hue app can make it so).

## Building and testing

`sdapps/build.sh bleak` builds it into `$BR_OUT/sdapps/badge/apps/bleak/`, with `app.conf` and
`ids.txt`; copy that folder to the card's `badge/apps/`. `PERMISSIONS="bluetooth"` lets it open
the HCI socket in the sandbox.

`python3 -m pytest sdapps/bleak/tests` (in the build VM) runs its logic without the screen
(`tests/test_ble.c`) and the app under the sandbox's simulation against `tests/fakehci.py`, a
controller written from the Core specification that answers on a Unix socket
(`BLEAK_HCI=unix:/path`): the list, filtering, the device's tabs, Hunt and its sound, watching,
connecting and GATT, names kept from GATT, Identify, following changed addresses (and not
following them when another device could be meant, or the signal differs), a guess checked,
writing and notifications, a failed connection, a recording, and pairing against a peripheral
of `tests/fakesmp.py` (the Security Manager written a second time, on Python's cryptography):
Just Works and the bond, a passkey either side shows, a wrong passkey, numeric comparison, legacy
pairing and an RPA resolved with the IRK; the packet view, live, of a connection and of a
recording, its filter, find and the packet's screen and help, the view holding the ring still
(`BLEAK_RING` makes the ring small), following a device and saving the list as a pcapng; EnOcean telegrams of a pushbutton and a
sensor (a key learned from a commissioning telegram, a valid signature, a changed one and a
replayed counter, a key typed from a label's code) and their parts in the packet view; a Hue
lamp's GATT table named and in words; and that
a recording holds exactly what the
controller gave BLEak and what BLEak sent it (the fake controller logs both). `tests/test_ble.c` checks `crypt.c` against FIPS-197,
RFC 4493 and the specification's sample data, decodes sample packets field by field (and every
packet cut short, in a buffer its size), checks that every command, event, message and field
the decoder names has its explanation, and reads the live ring and a pcapng back. It checks
`enocean.c` against the PTM 215B manual's worked examples (four signatures, a commissioning
telegram), the STM 550B manual's sensor telegram, RFC 3610's first CCM packet vector and a PTM
216B encrypted telegram made with Python's cryptography.

Not in BLEak: out-of-band pairing and signing keys; listening to connections between other devices
(that means following a connection's channel hops, which a standard HCI controller does not do);
Bluetooth Classic; advertising (`ble_adv` does that, from the Terminal).
