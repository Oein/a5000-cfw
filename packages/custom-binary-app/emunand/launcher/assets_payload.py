"""Read UI assets for card assembly and verify an optional packed font set."""
import hashlib
import json
from pathlib import Path
import re


def card_asset(name, data):
    if name == "icons.bin":
        return "ICONS.BIN", data, 0x18
    stem = "F" + name[5:] if name.startswith("font_") else name
    return stem.replace("_", "").upper(), data, 0


def read_assets(directory, ui_data):
    root = Path(directory)
    manifest = root / "packed-fonts.json"
    compact = sorted(root.glob("font_*.uifa"))
    ordinary = sorted(root.glob("*.bin"))
    if not manifest.is_file():
        if compact:
            raise ValueError("packed fonts require their generated manifest")
        return (card_asset(path.name, path.read_bytes()) for path in ordinary)

    info = json.loads(manifest.read_text(encoding="ascii"))
    if not isinstance(info, dict) or info.get("version") != 1:
        raise ValueError("invalid packed font manifest version")
    pack_id = info.get("pack_id")
    catalog_id = info.get("catalog_id")
    for identifier in (pack_id, catalog_id):
        if not isinstance(identifier, str) or not re.fullmatch(r"[0-9a-f]{64}", identifier):
            raise ValueError("invalid packed font or catalog ID")
    paths = compact + ordinary
    sums = info.get("assets")
    if (not compact or [path.name for path in ordinary] != ["icons.bin"]
            or not isinstance(sums, dict) or sums.keys() != {path.name for path in paths}):
        raise ValueError("packed font manifest files do not match the asset directory")
    expected_id = hashlib.sha256(json.dumps(sums, sort_keys=True).encode("ascii")).hexdigest()
    if pack_id != expected_id:
        raise ValueError("packed font manifest does not match its ID")
    if (f"a5k-uifa1-pack:{catalog_id}:{pack_id}\0").encode("ascii") not in ui_data:
        raise ValueError("selected UI was not built for this packed font set")
    payload = []
    for path in sorted(paths):
        data = path.read_bytes()
        if hashlib.sha256(data).hexdigest() != sums[path.name]:
            raise ValueError(f"packed font payload checksum mismatch: {path.name}")
        name = path.with_suffix(".bin").name if path.suffix == ".uifa" else path.name
        payload.append(card_asset(name, data))
    return payload
