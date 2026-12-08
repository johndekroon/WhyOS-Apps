#!/usr/bin/env python3
"""ids.txt for BLEak (ids.c) from the Bluetooth SIG's Assigned Numbers
(https://bitbucket.org/bluetooth-SIG/public, assigned_numbers/): company
identifiers, and the 16-bit UUIDs of services, characteristics, descriptors
and members. One line per number, sorted: "C004C Apple, Inc.", "U2A00 Device Name".

    mkids.py <assigned_numbers dir> > ids.txt
"""
import os
import re
import sys

FILES = {
    "C": ["company_identifiers/company_identifiers.yaml"],
    "U": ["uuids/service_uuids.yaml", "uuids/characteristic_uuids.yaml", "uuids/descriptors.yaml",
          "uuids/member_uuids.yaml"],
}


def entries(path):
    """(value, name) pairs of a SIG yaml file, without a yaml library."""
    value = None
    with open(path, encoding="utf-8") as f:
        for line in f:
            m = re.match(r"\s*-?\s*(uuid|value):\s*0x([0-9A-Fa-f]+)", line)
            if m:
                value = int(m.group(2), 16)
                continue
            m = re.match(r"\s*name:\s*(.*)$", line)
            if m and value is not None:
                name = m.group(1).strip()
                if len(name) >= 2 and name[0] == name[-1] and name[0] in "'\"":
                    name = name[1:-1].replace("''", "'")
                yield value, name
                value = None


def main():
    root = sys.argv[1]
    out = {}
    for kind, files in FILES.items():
        for rel in files:
            path = os.path.join(root, rel)
            if not os.path.exists(path):
                path = os.path.join(root, os.path.basename(rel))
            for value, name in entries(path):
                if value <= 0xFFFF:
                    out.setdefault((kind, value), name)
    for (kind, value), name in sorted(out.items()):
        sys.stdout.write("%s%04X %s\n" % (kind, value, name))


if __name__ == "__main__":
    main()
