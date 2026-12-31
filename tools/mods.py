#!/usr/bin/env -S python3 -I
"""mods.py CARD [ID,ID...]: puts the mods that are active in the game on this computer onto the SD card, and switches them on there.

CARD is the root of the SD card, or a folder whose contents you copy there. All mods go into one file, switch/rimworld-nx/packs/mods.tar:
the runtime reads them out of it, which is much faster than thousands of files. The list and its order come from the game on this
computer; with IDs only those of them, and the expansions named. The settings from before are kept in ModsConfig.before-mods.xml.
"""
import os, re, struct, sys, tarfile, tempfile, xml.etree.ElementTree as ET
from pathlib import Path

STEAM = Path(os.environ.get("STEAMAPPS", Path.home() / ".local/share/Steam/steamapps"))
CONFIG = Path(os.environ.get("RIMWORLD_CONFIG", Path.home() / ".config/unity3d/Ludeon Studios/RimWorld by Ludeon Studios/Config")) / "ModsConfig.xml"
JUNK = {"source", "src", ".git", ".vs", ".github", "obj"}   # the game never reads these


def about(folder):
    try:
        root = ET.fromstring(re.sub(rb"&(?!\w+;|#)", b"&amp;", (folder / "About/About.xml").read_bytes()))
    except (OSError, ET.ParseError):
        return None
    one = lambda tag: (root.findtext(tag) or "").strip()
    return one("packageId").lower(), one("name"), [v.text.strip() for v in root.iterfind("supportedVersions/li") if v.text]


def pack(out, files):
    """A tar file whose first member, .index, says where the others are (runtime/src/lx_tarfs.c)."""
    up = lambda n: (n + 511) & ~511
    with tempfile.TemporaryFile(dir=out.parent) as body:
        found = []
        with tarfile.open(fileobj=body, mode="w", format=tarfile.GNU_FORMAT) as t:
            for name, path in files:
                i, st, folder = tarfile.TarInfo(name), path.stat(), path.is_dir()
                i.mtime, i.mode = int(st.st_mtime), 0o755 if folder else 0o644
                if folder:
                    i.type = tarfile.DIRTYPE
                    t.addfile(i)
                else:
                    i.size = st.st_size
                    with open(path, "rb") as f:
                        t.addfile(i, f)
                found.append((t.offset - up(i.size), i.size, i.mtime, folder, name.encode()))
        first = tarfile.TarInfo(".index")
        first.size = sum(23 + len(n) for *_, n in found)
        shift = 512 + up(first.size)
        index = b"".join(struct.pack("<QQIBH", at + shift, size, time, folder, len(n)) + n for at, size, time, folder, n in found)
        body.seek(0)
        with open(out, "wb") as f:
            f.write(first.tobuf(tarfile.GNU_FORMAT) + index.ljust(up(first.size), b"\0"))
            while b := body.read(1 << 20):
                f.write(b)


def main():
    if len(sys.argv) < 2:
        sys.exit(__doc__)
    home = Path(sys.argv[1]) / "switch/rimworld-nx"
    active = [li.text.strip().lower() for li in ET.parse(CONFIG).getroot().iterfind("activeMods/li")]
    if len(sys.argv) > 2:
        wanted = sys.argv[2].lower().split(",")
        active = [i for i in active if i in wanted or i == "ludeon.rimworld"] + [i for i in wanted if i not in active]
    have = {}
    for folder in sorted([*(STEAM / "workshop/content/294100").glob("*/"), *(STEAM / "common/RimWorld/Mods").glob("*/")]):
        if a := about(folder):
            have[a[0]] = (folder, a)
    on, files = [], []
    for i in active:
        if i.startswith("ludeon.rimworld"):
            on.append(i)
        elif i not in have:
            print(f"NOT FOUND  {i}")
        else:
            folder, (_, name, versions) = have[i]
            mine = [(f"game/Mods/{folder.name}", folder)]
            for p in sorted(folder.rglob("*")):
                rel = p.relative_to(folder)
                if not any(part.lower() in JUNK for part in (rel if p.is_dir() else rel.parent).parts):
                    mine.append((f"game/Mods/{folder.name}/{rel.as_posix()}", p))
            print(f"{i}  ({name}{'' if '1.7' in versions else ', NOT MARKED FOR 1.7'}, {sum(p.is_file() for _, p in mine)} files)")
            files += mine
            on.append(i)
    (home / "packs").mkdir(parents=True, exist_ok=True)
    pack(home / "packs/mods.tar", files)
    config = home / "saves/Config/ModsConfig.xml"
    items = lambda tag, ids: f"<{tag}>" + "".join(f"\n    <li>{i}</li>" for i in ids) + f"\n  </{tag}>"
    if config.exists():
        text = config.read_text()
        config.with_name("ModsConfig.before-mods.xml").write_text(text)
        text = re.sub(r"<activeMods>.*?</activeMods>", items("activeMods", on), text, flags=re.S)
    else:
        config.parent.mkdir(parents=True, exist_ok=True)
        text = '<?xml version="1.0" encoding="utf-8"?>\n<ModsConfigData>\n  <version>1.7</version>\n  ' + items("activeMods", on) + \
            "\n  " + items("knownExpansions", [i for i in on if i.startswith("ludeon.rimworld.")]) + "\n</ModsConfigData>\n"
    config.write_text(text)
    print(f"{len(files)} files and folders, {(home / 'packs/mods.tar').stat().st_size >> 20} MB")


main()
