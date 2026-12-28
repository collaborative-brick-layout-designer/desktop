#!/usr/bin/env python3
"""Tests make_packs.py on a made-up library with tiny pictures. Run it directly."""

import contextlib
import hashlib
import io
import json
import pathlib
import struct
import sys
import tempfile
import unittest
import zipfile
import zlib

sys.dont_write_bytecode = True
sys.path.insert(0, str(pathlib.Path(__file__).parent))
import make_packs  # noqa: E402


def png(w, h):
    def chunk(kind, data):
        return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data))

    rows = (b"\0" + b"\x20\x80\x20" * w) * h
    return b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0)) + chunk(b"IDAT", zlib.compress(rows)) + chunk(b"IEND", b"")


def gif(w, h):
    return b"GIF89a" + struct.pack("<HH", w, h) + b"\0\0\0;"


class MakePacks(unittest.TestCase):
    def setUp(self):
        self.dir = tempfile.TemporaryDirectory()
        self.addCleanup(self.dir.cleanup)
        root = pathlib.Path(self.dir.name)
        self.library, self.drawn, self.sets, self.ldraw, self.out = (root / n for n in ("library", "drawn", "sets", "ldraw", "out"))
        for name in ("Track/2865.8", "Track/2866.8", "Train/7740-1.set", "Table/Table64x64", "Logo/Club"):
            self.put(self.library / f"{name}.gif", gif(4, 2))
            self.put(self.library / f"{name}.xml", b"<part/>")
        self.put(self.ldraw / "parts/2865.dat", b"0 Track\n0 Author: Ann Author [ann]\n0 !LICENSE Licensed under CC BY 4.0 : see CAreadme.txt\n")
        self.parts = []
        self.part("Track", "2865.8", ldraw="2865.dat")
        self.part("Table", "Table64x64", svg=True)
        self.put(self.sets / "7740-1.set/new.png", png(16, 8))
        self.set_ = {"folder": "Train", "part": "7740-1.set", "model": {"author": "Mo Deler", "license": "CC BY 2.0", "source": "https://example.com/7740", "file": "x.mpd"}}

    @staticmethod
    def put(path, data):
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(data)

    def part(self, folder, part, size=(16, 8), status="rendered", **how):
        self.put(self.drawn / folder / f"{part}.png", png(*size))
        self.parts.append({"folder": folder, "part": part, "status": status, **how})

    def run_tool(self, *more):
        self.put(self.drawn / "report.json", json.dumps({"parts": self.parts}).encode())
        self.put(self.sets / "sets.json", json.dumps({"sets": [self.set_]}).encode())
        self.said = io.StringIO()
        with contextlib.redirect_stdout(self.said), contextlib.redirect_stderr(self.said):
            return make_packs.main(
                ["--library", str(self.library), "--parts", str(self.drawn), "--ldraw", str(self.ldraw)]
                + ["--sets", str(self.sets / "sets.json"), "--version", "1.2", "--out", str(self.out), *more]
            )

    def pack(self, name):
        with zipfile.ZipFile(self.out / name) as z:
            return json.loads(z.read("pack.json")), {n: z.read(n) for n in z.namelist() if n != "pack.json"}

    def assertRefused(self, why):
        self.assertEqual(self.run_tool(), 1)
        self.assertIn(why, self.said.getvalue())
        self.assertFalse(self.out.exists())

    def test_a_pack_for_each_folder(self):
        self.assertEqual(self.run_tool("--min-desktop", "2.2.0"), 0)
        listing = json.loads((self.out / "hd-packs.json").read_text())
        self.assertEqual([p["id"] for p in listing["packs"]], ["hd-table", "hd-track", "hd-train"])
        for p in listing["packs"]:
            data = (self.out / p["file"]).read_bytes()
            self.assertEqual((p["size"], p["sha256"]), (len(data), hashlib.sha256(data).hexdigest()))
            self.assertEqual((p["version"], p["pictures"], p["minAppVersion"]), ("1.2", 1, {"desktop": "2.2.0"}))
        info, files = self.pack("hd-train-1.2.zip")
        self.assertEqual((info["format"], info["kind"], info["name"], info["parent"]), (1, "hd-pictures", "Train HD", "Train"))
        self.assertEqual(files, {"7740-1.set.png": png(16, 8)})
        self.assertEqual(info["pictures"]["7740-1.set"]["of"], hashlib.sha256(gif(4, 2)).hexdigest())

    def test_every_picture_names_its_authors(self):
        self.run_tool()

        def authors(name, part):
            info, _ = self.pack(name)
            return [(info["credits"][n]["author"], info["credits"][n]["license"]) for n in info["pictures"][part]["credits"]]

        self.assertEqual(authors("hd-track-1.2.zip", "2865.8"), [("Ann Author [ann]", "CC BY 4.0"), ("LDraw Parts Library", "CC BY 2.0 and CC BY 4.0")])
        self.assertEqual(authors("hd-train-1.2.zip", "7740-1.set")[0], ("Mo Deler", "CC BY 2.0"))
        self.assertEqual(authors("hd-table-1.2.zip", "Table64x64"), [("Collaborative Brick Layout Designer", "GPL-3.0")])

    def test_the_credits_say_what_was_changed(self):
        def changes(name, part):
            info, _ = self.pack(name)
            return [info["credits"][n].get("changes") for n in info["pictures"][part]["credits"]]

        self.run_tool()
        self.assertEqual(changes("hd-track-1.2.zip", "2865.8"), ["Drawn from above"] * 2)
        self.assertEqual(changes("hd-train-1.2.zip", "7740-1.set")[0], "Drawn from above; parts moved, left out or added")
        self.assertEqual(changes("hd-table-1.2.zip", "Table64x64"), [None])
        self.set_["model"]["changes"] = "Drawn from above; the figure is left out"
        self.run_tool()
        self.assertEqual(changes("hd-train-1.2.zip", "7740-1.set")[0], "Drawn from above; the figure is left out")

    def test_a_list_brings_its_own_credits(self):
        new = png(16, 8) + b"later"
        self.put(self.sets / "final/Train/x.png", new)
        credit = {"author": "Bo Builder", "license": "Used with permission", "changes": "Drawn again"}
        listing = self.sets / "final/pictures.json"
        self.put(listing, json.dumps({"pictures": [{"folder": "Train", "part": "7740-1.set", "picture": "Train/x.png", "credits": [credit]}]}).encode())
        self.assertEqual(self.run_tool("--list", str(listing)), 0)
        info, files = self.pack("hd-train-1.2.zip")
        self.assertEqual(files, {"7740-1.set.png": new})  # over the set's own picture
        self.assertEqual([info["credits"][n] for n in info["pictures"]["7740-1.set"]["credits"]], [credit])
        with contextlib.redirect_stdout(io.StringIO()):
            alone = ["--library", str(self.library), "--list", str(listing), "--version", "1.2", "--out", str(self.out / "alone")]
            self.assertEqual(make_packs.main(alone), 0)
        self.assertEqual([p.name for p in sorted((self.out / "alone").iterdir())], ["hd-packs.json", "hd-train-1.2.zip"])

    def test_the_same_pictures_give_the_same_zips(self):
        self.run_tool()
        first = {p.name: p.read_bytes() for p in self.out.iterdir()}
        self.run_tool()
        self.assertEqual(first, {p.name: p.read_bytes() for p in self.out.iterdir()})

    def test_only_and_leave_out(self):
        self.part("Track", "2866.8", svg=True)
        self.assertEqual(self.run_tool("--only", "track", "--leave-out", "2865.8"), 0)
        self.assertEqual([p.name for p in sorted(self.out.glob("*.zip"))], ["hd-track-1.2.zip"])
        self.assertEqual(list(self.pack("hd-track-1.2.zip")[1]), ["2866.8.png"])

    def test_skipped_and_unknown_pictures_stay_out(self):
        self.part("Track", "2866.8", status="skipped")
        self.run_tool()
        self.assertEqual(list(self.pack("hd-track-1.2.zip")[0]["pictures"]), ["2865.8"])

    def test_the_part_is_named_as_the_library_spells_it(self):
        self.parts.clear()
        self.part("table", "TABLE64X64", svg=True)
        self.run_tool()
        info, files = self.pack("hd-table-1.2.zip")
        self.assertEqual((info["parent"], list(files)), ("Table", ["Table64x64.png"]))

    def test_a_wrong_size_is_refused(self):
        self.part("Track", "2866.8", size=(16, 9), svg=True)
        self.assertRefused("Track/2866.8: is 16 x 9, not 16 x 8")

    def test_a_logo_is_refused(self):
        self.part("Logo", "Club", svg=True)
        self.assertRefused("club logos keep their own pictures")

    def test_a_picture_without_a_credit_is_refused(self):
        self.set_["model"].pop("author")
        self.assertRefused("no author or no license")

    def test_a_part_the_library_lacks_is_refused(self):
        self.part("Track", "9999.8", svg=True)
        self.assertRefused("Track/9999.8: the library has no such part")

    def test_nothing_goes_into_the_repository(self):
        self.out = pathlib.Path(__file__).parent / "packs"
        with self.assertRaises(SystemExit):
            self.run_tool()
        self.assertFalse(self.out.exists())


if __name__ == "__main__":
    unittest.main()
