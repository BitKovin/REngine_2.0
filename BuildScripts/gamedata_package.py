#!/usr/bin/env python3
"""
GameData packaging helpers used by finalize_gamedata.py (Docs/PACKAGING.md).

Input: the per-map file lists of the bake (Build/<Game>/Bake/maps/<map>.files.txt, Docs/BAKE.md),
one `GameData/...` path per line.

Two optional features, both driven by those lists:

  used-only   delete every file no map list mentions. Everything under shaders/ is always kept.
  bundles     split the used files into
                - the base set: what the menu map reads (or, with no menu map, what every map reads) plus all of shaders/;
                  it is shipped loose and is what a web build downloads first,
                - .zip bundles grouped by usage: files read by the same set of maps end up in the same bundle, small groups
                  are merged (the merge that wastes the fewest downloaded bytes goes first),
              plus bundles.json: which bundles every level needs.

Paths are compared case-insensitively (Windows recorded them, the build host may not be Windows).
"""

import hashlib
import json
import os
import shutil
import zipfile
from pathlib import Path

LIST_SUFFIX = ".files.txt"
ROOT_PREFIX = "GameData/"
ALWAYS_KEEP_DIRS = ("shaders/",)          # never pruned, always in the base set
ZIP_DATE = (2000, 1, 1, 0, 0, 0)          # fixed, so identical content gives an identical (cache-friendly) zip
BUNDLES_JSON_VERSION = 1


def _key(rel):
    return rel.casefold()


def is_always_kept(rel):
    k = _key(rel)
    return any(k.startswith(d) for d in ALWAYS_KEEP_DIRS)


# ---------------------------------------------------------------------------------------------------------------------
# Used lists
# ---------------------------------------------------------------------------------------------------------------------

def read_used_lists(lists_dir):
    """{map stem: {casefolded path relative to GameData: path as recorded}} from every <map>.files.txt in lists_dir."""
    lists_dir = Path(lists_dir)
    if not lists_dir.is_dir():
        raise SystemExit(f"error: used-file lists directory not found: {lists_dir}\n"
                         f"       Run the bake first (Docs/BAKE.md): it writes <map>.files.txt there.")

    result = {}
    for f in sorted(lists_dir.glob("*" + LIST_SUFFIX)):
        stem = f.name[:-len(LIST_SUFFIX)]
        files = {}
        with open(f, "r", encoding="utf-8") as fh:
            for line in fh:
                line = line.strip().replace("\\", "/")
                if not line:
                    continue
                if line.endswith("/"):
                    continue                      # a directory that was looked up, not a file
                if not line.startswith(ROOT_PREFIX):
                    print(f"Warning: {f.name}: ignoring '{line}' (not below {ROOT_PREFIX})")
                    continue
                rel = line[len(ROOT_PREFIX):]
                files[_key(rel)] = rel
        result[stem] = files

    if not result:
        raise SystemExit(f"error: no *{LIST_SUFFIX} files in {lists_dir}. Run the bake first (Docs/BAKE.md).")

    return result


def base_set(lists, menu_map):
    """Keys of the files shipped in the first download (before the always-kept shaders)."""
    if menu_map:
        if menu_map not in lists:
            raise SystemExit(f"error: menu map '{menu_map}' has no list: known maps are {', '.join(sorted(lists))}")
        return set(lists[menu_map])

    return set.intersection(*(set(v) for v in lists.values()))


# ---------------------------------------------------------------------------------------------------------------------
# Inventory / prune
# ---------------------------------------------------------------------------------------------------------------------

def inventory(root):
    """[(rel posix path, size)] of every file below root, sorted."""
    root = Path(root)
    out = []
    for p in root.rglob("*"):
        if p.is_file():
            out.append((p.relative_to(root).as_posix(), p.stat().st_size))
    out.sort()
    return out


def used_keys(lists):
    keys = set()
    for v in lists.values():
        keys.update(v)
    return keys


def report_missing(root, lists):
    """Listed files the GameData does not have (ignored by .ignoreFiles, or only ever existed in the bake's work copy)."""
    present = {_key(rel) for rel, _ in inventory(root)}
    missing = {}
    for stem, files in lists.items():
        for k, rel in files.items():
            if k not in present:
                missing.setdefault(rel, []).append(stem)

    if missing:
        print(f"Warning: {len(missing)} listed file(s) are not in the GameData (ignored by .ignoreFiles, or created by the bake run):")
        for rel in sorted(missing)[:20]:
            print(f"  {rel}   (read by {', '.join(sorted(missing[rel]))})")
        if len(missing) > 20:
            print(f"  ... and {len(missing) - 20} more")


def report_unread_ui(root, lists):
    """UI pages and style sheets that no map read. Nothing preloads them (UiPreload::Page in the LoadAssets of what opens the page,
    Docs/UI/Rework/P9_PRELOAD.md), so the game would read them while it runs, and --used-only deletes them."""
    used = used_keys(lists)
    unread = []
    for rel, _ in inventory(root):
        k = _key(rel)
        if not k.startswith("ui/") or not k.endswith((".xml", ".css")) or "/tests/" in k:
            continue
        if k not in used:
            unread.append(rel)

    if unread:
        print(f"Warning: {len(unread)} UI file(s) were read by no map (a page opened only while the game runs is read lazily; "
              f"add UiPreload::Page(\"<page>\") to the LoadAssets of what opens it):")
        for rel in unread[:20]:
            print(f"  {rel}")
        if len(unread) > 20:
            print(f"  ... and {len(unread) - 20} more")


def prune_unused(root, lists):
    """used-only: delete every file no list mentions (shaders/ stays), then empty directories."""
    root = Path(root)
    keep = used_keys(lists)
    removed = 0
    removed_bytes = 0
    kept = 0

    for rel, size in inventory(root):
        if _key(rel) in keep or is_always_kept(rel):
            kept += 1
            continue
        (root / rel).unlink()
        removed += 1
        removed_bytes += size

    # empty directories, deepest first
    for d in sorted((p for p in root.rglob("*") if p.is_dir()), key=lambda p: len(p.parts), reverse=True):
        try:
            d.rmdir()
        except OSError:
            pass

    print(f"Used-only: kept {kept} file(s), removed {removed} unused file(s) ({removed_bytes / (1024 * 1024):.1f} MB)")


# ---------------------------------------------------------------------------------------------------------------------
# Bundle planning
# ---------------------------------------------------------------------------------------------------------------------

class _Group:
    def __init__(self, sig, files, size):
        self.sig = frozenset(sig)       # maps that need these files
        self.files = list(files)        # rel paths
        self.size = size                # uncompressed bytes


def _waste(a, b):
    """Bytes downloaded needlessly when a and b become one bundle every map of both signatures downloads."""
    return a.size * len(b.sig - a.sig) + b.size * len(a.sig - b.sig)


def plan_bundles(files, lists, min_bytes):
    """files: [(rel, size)] to distribute (not in the base set). Returns [_Group] sorted by name later."""
    sizes = dict(files)
    by_key = {_key(rel): rel for rel, _ in files}

    sig_files = {}
    for stem, listed in lists.items():
        for k in listed:
            rel = by_key.get(k)
            if rel is not None:
                sig_files.setdefault(rel, set()).add(stem)

    groups = {}
    for rel, sig in sig_files.items():
        s = frozenset(sig)
        g = groups.setdefault(s, _Group(s, [], 0))
        g.files.append(rel)
        g.size += sizes[rel]

    groups = list(groups.values())

    # Merge small groups: the smallest group takes the partner that wastes the fewest bytes.
    while len(groups) > 1:
        small = min(groups, key=lambda g: (g.size, sorted(g.sig)))
        if small.size >= min_bytes:
            break

        others = [g for g in groups if g is not small]
        partner = min(others, key=lambda g: (_waste(small, g), g.size, sorted(g.sig)))
        merged = _Group(small.sig | partner.sig, small.files + partner.files, small.size + partner.size)
        groups = [g for g in groups if g is not small and g is not partner]

        twin = next((g for g in groups if g.sig == merged.sig), None)   # same signature after the union: one bundle
        if twin is not None:
            groups.remove(twin)
            merged = _Group(merged.sig, merged.files + twin.files, merged.size + twin.size)

        groups.append(merged)

    return groups


def _bundle_name(sig, all_maps):
    if sig == frozenset(all_maps):
        return "common"
    if len(sig) == 1:
        return next(iter(sig))
    if len(sig) <= 3:
        return "+".join(sorted(sig))
    return "shared_" + hashlib.sha1(",".join(sorted(sig)).encode("utf-8")).hexdigest()[:6]


# ---------------------------------------------------------------------------------------------------------------------
# Writing
# ---------------------------------------------------------------------------------------------------------------------

def requested_spellings(lists):
    """{casefolded path: the spelling the game asked for}, from the lists. Windows finds a file whatever its case, the web file systems do not: the bundles store each file under the spelling
    the bake saw the game use (a map "testgraph" asks for scripts/levels/testgraph.g.rscript, the file on disk is testGraph.g.rscript)."""
    spelled = {}
    for name in sorted(lists):
        for key, rel in lists[name].items():
            spelled.setdefault(key, rel)
    return spelled


def _write_zip(zip_path, root, rels, names):
    # Entry names are relative to GameData, like the top-level zips finalize_gamedata.py makes: ZipVFS puts
    # the zip's own folder (below GameData/) in front of them, so the engine mounts a bundle that sits in GameData/.
    # names: {path on disk: the name to store it under}.
    with zipfile.ZipFile(zip_path, "w", compression=zipfile.ZIP_DEFLATED, compresslevel=6) as zf:
        for rel in sorted(rels, key=lambda r: names[r]):
            info = zipfile.ZipInfo(names[rel], date_time=ZIP_DATE)
            info.compress_type = zipfile.ZIP_DEFLATED
            info.external_attr = 0o644 << 16
            with open(root / rel, "rb") as src, zf.open(info, "w") as dst:
                shutil.copyfileobj(src, dst, 1024 * 1024)


def _sha_file(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1024 * 1024), b""):
            h.update(chunk)
    return h.hexdigest()


def write_bundles(root, out_dir, lists, menu_map, min_bytes, level_order=()):
    """Split the used files of root into <out_dir>/GameData (base, loose) and <out_dir>/bundles (zips + bundles.json)."""
    root = Path(root)
    out_dir = Path(out_dir)
    root_name = root.name

    keep = used_keys(lists)
    base_keys = base_set(lists, menu_map)
    spelled = requested_spellings(lists)

    files = [(rel, size) for rel, size in inventory(root) if _key(rel) in keep or is_always_kept(rel)]
    base = [(rel, size) for rel, size in files if _key(rel) in base_keys or is_always_kept(rel)]
    rest = [(rel, size) for rel, size in files if not (_key(rel) in base_keys or is_always_kept(rel))]

    levels = sorted(lists)
    unknown = [n for n in level_order if n not in lists]
    if unknown:
        raise SystemExit(f"error: --level-order names unknown map(s) {', '.join(unknown)}: known maps are {', '.join(levels)}")
    # background download order: the named levels first, then the rest alphabetically; the menu map is already in the base set
    order = [n for n in level_order if n != menu_map]
    order += [n for n in levels if n not in order and n != menu_map]
    groups = plan_bundles(rest, lists, min_bytes)

    named = {}
    for g in groups:
        name = _bundle_name(g.sig, levels)
        if name in named:                       # cannot happen (signatures are unique), but never overwrite
            raise SystemExit(f"error: two bundles are named '{name}'")
        named[name] = g

    if out_dir.exists():
        shutil.rmtree(out_dir)
    base_dir = out_dir / root_name
    bundles_dir = out_dir / "bundles"
    base_dir.mkdir(parents=True)
    bundles_dir.mkdir(parents=True)

    names = {rel: spelled.get(_key(rel), rel) for rel, _ in files}
    for rel, name in sorted(names.items()):
        if rel != name:
            print(f"  stored as the game asks for it: {rel} -> {name}")

    for rel, _ in base:
        target = base_dir / names[rel]
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(root / rel, target)

    bundles = []
    for name in sorted(named, key=lambda n: (n != "common", n)):
        g = named[name]
        tmp = bundles_dir / (name + ".tmp.zip")
        _write_zip(tmp, root, g.files, names)
        digest = _sha_file(tmp)[:10]
        final = bundles_dir / f"{name}.{digest}.zip"
        tmp.replace(final)
        bundles.append({
            "name": name,
            "file": final.name,
            "size": final.stat().st_size,
            "bytes": g.size,
            "levels": sorted(g.sig),
            "files": sorted(f"{root_name}/{names[rel]}" for rel in g.files),
        })

    by_name = {b["name"]: b for b in bundles}
    level_info = {}
    for lvl in levels:
        needed = [b["name"] for b in bundles if lvl in b["levels"]]
        level_info[lvl] = {
            "map": f"{root_name}/maps/{lvl}.bsp",
            "bundles": needed,
            "download": sum(by_name[n]["size"] for n in needed),
        }

    index = {
        "version": BUNDLES_JSON_VERSION,
        "root": root_name,
        "menuMap": menu_map or None,
        "order": order,
        "base": {"files": len(base), "bytes": sum(s for _, s in base)},
        "bundles": bundles,
        "levels": level_info,
    }
    with open(bundles_dir / "bundles.json", "w", encoding="utf-8") as f:
        json.dump(index, f, indent=2)

    mb = 1024 * 1024
    print(f"Bundles -> {out_dir}")
    print(f"  base ({'menu map ' + menu_map if menu_map else 'files every map reads'} + shaders/): {len(base)} file(s), {index['base']['bytes'] / mb:.1f} MB")
    for b in bundles:
        print(f"  {b['file']}: {len(b['files'])} file(s), {b['bytes'] / mb:.1f} MB -> {b['size'] / mb:.1f} MB zip, levels: {', '.join(b['levels'])}")
    for lvl, info in level_info.items():
        print(f"  level {lvl}: {', '.join(info['bundles']) or '(base only)'} = {info['download'] / mb:.1f} MB")
