#!/usr/bin/env -S python3 -I
"""mods.py CARD [all | ID,ID...]: puts the mods that are active in the game on this computer onto the SD card, and switches them on there.

CARD is the root of the SD card, or a folder whose contents you copy there. All mods go into one file, switch/rimworld-nx/packs/mods.tar:
the runtime reads them out of it, so that thousands of small files need not go to the card. The list and its order come from the game on
this computer; with IDs only those of them, and the expansions named. With "all" the other installed mods go along, switched off.
The settings from before are kept in ModsConfig.before-mods.xml.
"""
import os, re, shutil, struct, sys, tarfile, xml.etree.ElementTree as ET
from pathlib import Path

STEAM = Path(os.environ.get("STEAMAPPS", Path.home() / ".local/share/Steam/steamapps"))
CONFIG = Path(os.environ.get("RIMWORLD_CONFIG", Path.home() / ".config/unity3d/Ludeon Studios/RimWorld by Ludeon Studios/Config")) / "ModsConfig.xml"
JUNK = {"source", "src", ".git", ".vs", ".github", "obj"}   # the game never reads these, except inside of
CONTENT = {"textures", "sounds", "defs", "patches", "languages", "strings"}


def junk(parts):
    parts = [p.lower() for p in parts]
    return any(p in JUNK and not CONTENT & set(parts[:i]) for i, p in enumerate(parts))


def made_up(name, author, description):
    """The ID that the game gives an old mod which has none."""
    number = 23
    for c in description:
        number = (number * 31 + ord(c)) & 0xffffffff
    number = str(number - (1 << 32) if number >> 31 else number).replace("-", "")[:3] if description else "none"
    return ".".join("".join(c if c.isalnum() and c < "\x80" else chr(ord(c) % 25 + 65) for c in part) for part in (author + number, name))


def plain(ident):
    return ident.removesuffix("_steam")


def about(folder):
    file = next((f for f in folder.glob("*/*") if f.relative_to(folder).as_posix().lower() == "about/about.xml"), None)
    try:
        text = file.read_bytes()
        root = ET.fromstring(re.sub(rb"&(?!\w+;|#)", b"&amp;", text))
    except (AttributeError, OSError, ET.ParseError):
        return None
    one = lambda tag: root.findtext(tag) or ""
    ident = one("packageId").strip() or made_up(one("name"), one("author"), one("description").replace("\n", "\r\n" if b"\r\n" in text else "\n"))
    return ident.lower(), one("name").strip(), [v.text.strip() for v in root.iterfind("supportedVersions/li") if v.text]


def pack(out, files):
    """A tar file whose first member, .index, says where the others are (runtime/src/lx_tarfs.c)."""
    up = lambda n: (n + 511) & ~511
    first, found, new = tarfile.TarInfo(".index"), [], out.with_name(out.name + ".new")
    first.size = sum(23 + len(name.encode()) for name, _ in files)
    try:   # an older archive stays until this one is complete
        with open(new, "wb") as f:
            f.write(first.tobuf(tarfile.GNU_FORMAT) + bytes(up(first.size)))
            with tarfile.open(fileobj=f, mode="w", format=tarfile.GNU_FORMAT) as t:
                for name, path in files:
                    i, st, folder = tarfile.TarInfo(name), path.stat(), path.is_dir()
                    i.mtime, i.mode = int(st.st_mtime), 0o755 if folder else 0o644
                    if folder:
                        i.type = tarfile.DIRTYPE
                        t.addfile(i)
                    else:
                        i.size = st.st_size
                        with open(path, "rb") as b:
                            t.addfile(i, b)
                    found.append((t.offset - up(i.size), i.size, i.mtime, folder, name.encode()))
            f.seek(512)
            f.write(b"".join(struct.pack("<QQIBH", at, size, time, folder, len(n)) + n for at, size, time, folder, n in found))
            f.flush()
            os.fsync(f.fileno())
        os.replace(new, out)
    finally:
        new.unlink(missing_ok=True)


def main():
    if len(sys.argv) not in (2, 3):
        sys.exit(__doc__)
    home = Path(sys.argv[1]) / "switch/rimworld-nx"
    active = [li.text.strip().lower() for li in ET.parse(CONFIG).getroot().iterfind("activeMods/li")]
    everything = sys.argv[2:] == ["all"]
    if len(sys.argv) > 2 and not everything:
        wanted = [i.strip() for i in sys.argv[2].lower().split(",")]
        active = [i for i in active if plain(i) in wanted or i == "ludeon.rimworld"]
        active += [i for i in wanted if i not in map(plain, active)]
    have = {}
    for folder in [*sorted((STEAM / "common/RimWorld/Mods").glob("*/")), *sorted((STEAM / "workshop/content/294100").glob("*/"))]:
        if a := about(folder):
            have.setdefault(a[0] + "_steam" if a[0] in have else a[0], (folder, a))   # as the game names the Workshop's copy of a mod in Mods
        else:
            print(f"NOT A MOD  {folder.name}")
    on, files, done = [], [], set()
    for i in active + ([i for i in have if i not in active] if everything else []):
        if i.startswith("ludeon.rimworld"):
            on.append(i)
        elif plain(i) in done:
            continue
        elif not (mod := have.get(i) or have.get(plain(i))):
            print(f"NOT FOUND  {i}")
        else:
            folder, (_, name, versions) = mod
            mine = [(f"game/Mods/{folder.name}", folder)]
            for at, folders, names in os.walk(folder, followlinks=True):
                rel = Path(at).relative_to(folder)
                folders[:] = sorted(f for f in folders if not junk((rel / f).parts))
                mine += [(f"game/Mods/{folder.name}/{(rel / n).as_posix()}", Path(at, n)) for n in folders + sorted(names)]
            taken = {n for n, _ in mine}   # languages get their plain names, "Spanish (Español)" becomes "Spanish": the game finds those with either name
            for k, (n, p) in enumerate(mine):
                if (m := re.match(r"(.*/Languages/[^/(]+?) *\([^/]*(.*)", n, re.I)) and m[1] not in taken:
                    mine[k] = m[1] + m[2], p
            print(f"{'on ' if i in active else 'off'}  {plain(i)}  ({name}{'' if '1.7' in versions else ', NOT MARKED FOR 1.7'}, {sum(p.is_file() for _, p in mine)} files)")
            files += mine
            done.add(plain(i))
            if i in active:
                on.append(plain(i))
    (home / "packs").mkdir(parents=True, exist_ok=True)
    need = sum(p.stat().st_size + 1536 for _, p in files)
    if shutil.disk_usage(home).free < need:
        sys.exit(f"There is not enough room on the card: this needs {need >> 20} MB, and the older mods.tar stays until it is done.")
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
