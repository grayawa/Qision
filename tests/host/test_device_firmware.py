# SPDX-License-Identifier: GPL-3.0-or-later
"""The app's device list (app/src/dev/pision/app/Device.java) and fwprep's firmware sets
(tools/fwprep/install.go, vision.go) name the same IPSW members: the app downloads what fwprep
then reads. Checks every device the app lists against fwprep's set for its model: the IPSW's
size, the System image and its size (stored, so the same in the ZIP), the optional cryptexes
and the device tree's name. A device whose system comes from an update (`ota`) and not from an IPSW
has no such members and is left out."""

import os
import re
import unittest

REPO = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..")


def read(path):
    with open(os.path.join(REPO, path), encoding="utf-8") as f:
        return f.read()


def number(text):
    return int(text.replace("_", "").rstrip("L"))


def app_devices():
    """{model: (ipswSize, members, sizes)} from Device.java's enum constants."""
    src = read("app/src/dev/pision/app/Device.java")
    out = {}
    entry = re.compile(
        r'^    [A-Z]+\("([^"]+)",.*?,\s*(\d+)L,\s*new String\[\] \{(.*?)\},.*?new long\[\] \{([^}]*)\}',
        re.S | re.M)
    for m in entry.finditer(src):
        model = m.group(1)
        members = re.findall(r'"([^"]+)"', m.group(3))
        sizes = [number(s.strip()) for s in m.group(4).split(",") if s.strip()]
        out[model] = (int(m.group(2)), members, sizes)
    return out


def from_an_update():
    """The models whose set in install.go names an `ota`."""
    install = read("tools/fwprep/install.go")
    consts = dict(re.findall(r'^\s*(\w+)\s*=\s*"([^"]*)"', install, re.M))
    block = install[install.index("var firmwares = map[string]firmwareSet{"):]
    block = block[:block.index("\n}\n")]
    return {consts.get(key, key.strip('"')) for key, body in re.findall(r'^\t("?[\w,]+"?):\s*\{\n(.*?)^\t\},$', block, re.S | re.M)
            if re.search(r'^\s*ota:', body, re.M)}


def fwprep_sets():
    """{model: dict} from install.go's firmwares map and vision.go's visionFirmware."""
    install = read("tools/fwprep/install.go")
    vision = read("tools/fwprep/vision.go")
    consts = {}
    for name, value in re.findall(r'^\s*(?:const\s+)?(\w+)\s*=\s*("[^"]*"|[\d_]+)\s*(?://.*)?$', install + "\n" + vision, re.M):
        consts[name] = value.strip('"') if value.startswith('"') else number(value)

    def value(tok):
        tok = tok.strip()
        if tok.startswith('"'):
            return tok.strip('"')
        if re.fullmatch(r"[\d_]+", tok):
            return number(tok)
        return consts[tok]

    fields = ["ipswSize", "systemImage", "systemSize", "cryptexImage", "cryptexSize",
              "appCryptexImage", "appCryptexSize", "deviceTree", "deviceTreeSize"]
    out = {}
    block = install[install.index("var firmwares = map[string]firmwareSet{"):]
    block = block[:block.index("\n}\n")]
    for key, body in re.findall(r'^\s*("?[\w,]+"?):\s*\{(.*)\},\s*$', block, re.M):
        out[value(key)] = dict(zip(fields, [value(t) for t in body.split(",")]))
    body = vision[vision.index("var visionFirmware = firmwareSet{"):]
    body = body[:body.index("\n}\n")]
    v = {k: value(t) for k, t in re.findall(r'^\s*(\w+):\s*([^,\n]+),', body, re.M)}
    out[consts["visionDevice"]] = {f: v.get(f, "" if f.endswith("Image") else 0) for f in fields}
    return out


class DeviceFirmwareTest(unittest.TestCase):
    def test_every_app_device_matches_fwprep(self):
        apps = app_devices()
        sets = fwprep_sets()
        self.assertIn("RealityDevice14,1", apps)
        updates = from_an_update()
        self.assertEqual(set(apps), set(sets) | updates)
        for model, (ipsw, members, sizes) in apps.items():
            if model in updates:
                continue
            with self.subTest(model=model):
                f = sets[model]
                self.assertEqual(ipsw, f["ipswSize"])
                self.assertEqual(len(members), len(sizes))
                self.assertEqual(members[0], "Firmware/all_flash/" + f["deviceTree"])
                # The ZIP may store the tree deflated: its packed size is within a few bytes.
                self.assertLess(abs(sizes[0] - f["deviceTreeSize"]), 256)
                self.assertEqual(members[-1], f["systemImage"])
                self.assertEqual(sizes[-1], f["systemSize"])
                if f["cryptexImage"]:
                    i = members.index(f["cryptexImage"])
                    self.assertEqual(sizes[i], f["cryptexSize"])
                else:
                    self.assertFalse(any(m.endswith(".aea") for m in members[:-1]))
                if f["appCryptexImage"]:
                    self.assertIn(f["appCryptexImage"], members)
                else:
                    self.assertFalse(any(m.endswith(".dmg") for m in members))


if __name__ == "__main__":
    unittest.main()
