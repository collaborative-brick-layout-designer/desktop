#!/usr/bin/env python3
"""Makes the HD packs: one zip of sharper pictures for each folder of a parts library.

    python3 scripts/hd-parts/make_packs.py --library parts/BlueBrickParts/parts \\
        --parts <bld-hd-render's folder> --ldraw <LDraw's folder> \\
        --sets <folder>/batch2.json --version 1.0 --min-desktop 2.2.0 --out <folder outside the repo>

A pack holds pictures and credits only: `pack.json` and `<part>.png`, each named
like the picture of the part it draws. It belongs to one folder of a library (its
parent), and README.md says what each field of pack.json means. `hd-packs.json`,
beside the zips, lists them for the apps. The library is only read. Needs nothing
but Python.

A picture that isn't exactly 4 times its part's, or that has no credit, stops the
tool: nothing is written then. Of a part drawn twice, the later picture is used
(the sets' after the parts', a list's after both; else the order given).
"""

import argparse
import hashlib
import json
import pathlib
import re
import struct
import sys
import zipfile

FORMAT = 1
SCALE = 4
MAX_SIDE, MAX_PIXELS = 16384, 40_000_000  # the apps refuse bigger pictures
MAX_PICTURE_BYTES = 8 * 1024 * 1024
MAX_PACK_BYTES = 100 * 1024 * 1024
MAX_PICTURES = 4000
NEVER = {"logo"}  # the clubs' logos are theirs, and keep their own pictures
ZIP_TIME = (2000, 1, 1, 0, 0, 0)  # the same pictures give the same zip
NAME = re.compile(r"""(?![. ])[^\x00-\x1f/\\:*?"<>|\x7f-\U0010ffff]{1,120}(?<![. ])""")  # ASCII, and a file name on any computer
VERSION = re.compile(r"\d{1,5}(\.\d{1,5}){1,3}")


class PackError(Exception):
    pass


def png_size(data):
    if data[:8] != b"\x89PNG\r\n\x1a\n" or data[12:16] != b"IHDR":
        raise PackError("isn't a PNG")
    return struct.unpack(">II", data[16:24])


def gif_size(data):
    if data[:6] not in (b"GIF87a", b"GIF89a"):
        raise PackError("the part's own picture isn't a GIF")
    return struct.unpack("<HH", data[6:10])


def library_pictures(library):
    """Folder (as the library spells it) -> {part, lower case: its GIF}."""
    out = {}
    for folder in sorted(p for p in library.iterdir() if p.is_dir()):
        out[folder.name] = {
            g.stem.lower(): g
            for g in sorted(folder.rglob("*"))
            if g.suffix.lower() == ".gif" and g.with_suffix(".xml").exists()
        }
    return out


class Credits:
    """A pack's list of credits, each said once."""

    def __init__(self):
        self.list = []

    def number(self, credit):
        entry = {k: credit[k].strip() for k in ("author", "license", "source", "changes") if credit.get(k, "").strip()}
        if "author" not in entry or "license" not in entry:
            raise PackError("its credit has no author or no license")
        if entry not in self.list:
            self.list.append(entry)
        return self.list.index(entry)


def ldraw_credit(ldraw, name, changes):
    """The author and the license an LDraw file states."""
    for sub in ("parts", "unofficial/parts"):
        path = ldraw / sub / name.lower()
        if not path.exists():
            continue
        head = path.read_text(encoding="utf-8", errors="replace")[:4000]
        author = re.search(r"^0 Author: *(.+?)\s*$", head, re.M)
        license_ = re.search(r"^0 !LICENSE Licensed under (.+?) *:", head, re.M)
        if author and license_:
            return {
                "author": author[1],
                "license": license_[1],
                "source": f"https://library.ldraw.org/library/official/parts/{name.lower()}",
                "changes": changes,
            }
        raise PackError(f"LDraw's {name} names no author or license")
    raise PackError(f"LDraw's {name} isn't in {ldraw}")


def from_parts(folder, sources, ldraw):
    """What bld-hd-render drew: (library folder, part, PNG, its credits)."""
    for p in json.loads((folder / "report.json").read_text(encoding="utf-8"))["parts"]:
        if p["status"] != "rendered":
            continue
        try:
            if p.get("svg"):
                credits = [sources["svg"]]
            elif p.get("stl"):
                credits = [sources["stl"]]
            elif p.get("ldraw"):
                credits = [ldraw_credit(ldraw, p["ldraw"], sources["ldraw"]["changes"]), sources["ldraw"]]
            else:
                raise PackError("the report doesn't say what it was drawn from")
        except PackError as e:
            raise PackError(f"{p['folder']}/{p['part']}: {e}") from None
        yield p["folder"], p["part"], folder / p["folder"] / f"{p['part']}.png", credits


def from_sets(listing, sources):
    """The sets drawn from models: `<part>/new.png` beside the list that names each model's author."""
    for s in json.loads(listing.read_text(encoding="utf-8"))["sets"]:
        # A set's model is somebody's own work: CC BY asks to say what we changed.
        model = {**s["model"], "changes": s["model"].get("changes") or sources["sets"]["changes"]}
        yield s["folder"], s["part"], listing.parent / s["part"] / "new.png", [model, sources["ldraw"]]


def from_list(listing):
    """Pictures from anywhere, each with its own credits: beside the list, or in folders below it."""
    for p in json.loads(listing.read_text(encoding="utf-8"))["pictures"]:
        yield p["folder"], p["part"], listing.parent / p["picture"], p["credits"]


def pack_id(parent):
    return "hd-" + re.sub(r"[^a-z0-9]+", "-", parent.lower()).strip("-")


def check_picture(png, gif):
    if len(png) > MAX_PICTURE_BYTES:
        raise PackError("is too big a file")
    w, h = png_size(png)
    gw, gh = gif_size(gif)
    if (w, h) != (gw * SCALE, gh * SCALE):
        raise PackError(f"is {w} x {h}, not {gw * SCALE} x {gh * SCALE} (4 times the part's own picture)")
    if max(w, h) > MAX_SIDE or w * h > MAX_PIXELS:
        raise PackError(f"has too many pixels ({w} x {h})")


def make_packs(library, pictures, version, minimum, only=(), leave_out=()):
    """Checks every picture, then gives [(pack.json as a dict, {file name: bytes})], by parent."""
    if not VERSION.fullmatch(version):
        raise PackError(f"{version} isn't a version like 1.0")
    folders = library_pictures(library)
    spelled = {f.lower(): f for f in folders}
    only = {o.lower() for o in only}
    leave_out = {o.lower() for o in leave_out}
    packs, problems = {}, []
    for folder, part, path, credits in pictures:
        if (only and folder.lower() not in only) or part.lower() in leave_out:
            continue
        try:
            if folder.lower() in NEVER:
                raise PackError("club logos keep their own pictures")
            parent = spelled.get(folder.lower())
            gif = folders.get(parent, {}).get(part.lower())
            if gif is None:
                raise PackError(f"the library has no such part in {folder}")
            if not NAME.fullmatch(gif.stem):
                raise PackError("its name can't be used in a pack")
            old, new = gif.read_bytes(), path.read_bytes()
            check_picture(new, old)
            info, files, list_ = packs.setdefault(parent, ({}, {}, Credits()))
            if gif.stem in info:
                print(f"{folder}/{part}: drawn twice, using {path}", file=sys.stderr)
            numbers = [list_.number(c) for c in credits]
            if not numbers:
                raise PackError("has no credit")
            info[gif.stem] = {"credits": numbers, "of": hashlib.sha256(old).hexdigest()}
            files[f"{gif.stem}.png"] = new
        except (PackError, OSError) as e:
            problems.append(f"{folder}/{part}: {e}")
    if problems:
        raise PackError("\n".join(problems))
    out = []
    for parent, (info, files, list_) in sorted(packs.items()):
        if len(files) > MAX_PICTURES:
            raise PackError(f"{parent}: too many pictures for one pack")
        head = {
            "format": FORMAT,
            "kind": "hd-pictures",
            "id": pack_id(parent),
            "name": f"{parent} HD",
            "parent": parent,
            "version": version,
        }
        if minimum:
            head["minAppVersion"] = minimum
        out.append(({**head, "credits": list_.list, "pictures": dict(sorted(info.items()))}, files))
    return out


def zip_name(info):
    return f"{info['id']}-{info['version']}.zip"


def write_zip(path, info, files):
    with zipfile.ZipFile(path, "w") as z:
        text = json.dumps(info, ensure_ascii=False, indent=1).encode()
        for name, data in [("pack.json", text), *sorted(files.items())]:
            entry = zipfile.ZipInfo(name, ZIP_TIME)
            entry.external_attr = 0o644 << 16
            # A PNG is compressed already.
            entry.compress_type = zipfile.ZIP_STORED if name.endswith(".png") else zipfile.ZIP_DEFLATED
            z.writestr(entry, data)


def write_packs(packs, out):
    out.mkdir(parents=True, exist_ok=True)
    listing = []
    for info, files in packs:
        path = out / zip_name(info)
        write_zip(path, info, files)
        data = path.read_bytes()
        if len(data) > MAX_PACK_BYTES:
            path.unlink()
            raise PackError(f"{path.name} is bigger than {MAX_PACK_BYTES >> 20} MB")
        listing.append(
            {k: info[k] for k in ("id", "name", "parent", "version", "minAppVersion") if k in info}
            | {"pictures": len(files), "file": path.name, "size": len(data), "sha256": hashlib.sha256(data).hexdigest()}
        )
    text = json.dumps({"format": FORMAT, "packs": listing}, ensure_ascii=False, indent=1) + "\n"
    (out / "hd-packs.json").write_text(text, encoding="utf-8")
    return listing


def main(argv=None):
    here = pathlib.Path(__file__).resolve().parent
    a = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    a.add_argument("--library", type=pathlib.Path, required=True, help="the parts library, a folder for each parent")
    a.add_argument("--parts", type=pathlib.Path, action="append", default=[], help="a folder bld-hd-render wrote (with report.json)")
    a.add_argument("--sets", type=pathlib.Path, action="append", default=[], help="the .json that lists sets and their models, <part>/new.png beside it")
    a.add_argument("--list", type=pathlib.Path, action="append", default=[], help="a .json that lists pictures with their credits (README.md)")
    a.add_argument("--ldraw", type=pathlib.Path, help="LDraw's library, for its parts' authors (needed with --parts)")
    a.add_argument("--version", required=True)
    a.add_argument("--min-desktop", help="the oldest desktop app that can use the packs")
    a.add_argument("--min-web", help="the oldest server that can use the packs")
    a.add_argument("--only", action="append", default=[], help="only this parent (repeat for more)")
    a.add_argument("--leave-out", action="append", default=[], help="a part to leave out (repeat for more)")
    a.add_argument("--out", type=pathlib.Path, required=True)
    o = a.parse_args(argv)
    if not o.parts and not o.sets and not o.list:
        a.error("nothing to pack: give --parts, --sets or --list")
    if o.parts and not o.ldraw:
        a.error("--parts needs --ldraw, for the authors")
    if o.out.resolve().is_relative_to(here.parents[1]):
        a.error("--out is in the repository: no HD picture is committed")
    minimum = {k: v for k, v in (("desktop", o.min_desktop), ("web", o.min_web)) if v}
    for v in minimum.values():
        if not VERSION.fullmatch(v):
            a.error(f"{v} isn't a version like 2.2.0")
    try:
        sources = json.loads((here / "credits.json").read_text(encoding="utf-8"))
        pictures = [p for d in o.parts for p in from_parts(d, sources, o.ldraw)]
        pictures += [p for f in o.sets for p in from_sets(f, sources)]
        pictures += [p for f in o.list for p in from_list(f)]
        listing = write_packs(make_packs(o.library, pictures, o.version, minimum, o.only, o.leave_out), o.out)
    except (PackError, OSError) as e:
        print(f"No packs made:\n{e}", file=sys.stderr)
        return 1
    for p in listing:
        print(f"{p['file']}: {p['pictures']} pictures, {p['size'] / 1e6:.1f} MB, for {p['parent']}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
