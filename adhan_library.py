"""Adhan recording library shared by the dashboard, cron triggers and desktop app.

Recordings live in ``DATA_DIR/adhans``. The bundled ``DEFAULT_AUDIO_FILE`` and
``FAJR_AUDIO_FILE`` (the default Fajr adhan, also synced to ESP32 clocks) are
always available and cannot be deleted. A small JSON file keeps display names,
which recordings take part in the random rotation, the Fajr choice and the
choice for the other four prayers.

Scheduled jobs point at a stable per-prayer placeholder such as
``/audio/prayer-Fajr.mp3``. ``resolve_media_url`` swaps that placeholder for a
concrete recording when the adhan is triggered, so a random pick is made once
per adhan and speakers that fetch the file in several byte ranges always get
the same recording.
"""

from __future__ import annotations

import json
import os
import random
import re
import secrets
import shutil
import threading
from datetime import datetime
from pathlib import Path
from urllib.parse import unquote, urlparse, urlunparse

from adhan_config import APP_DIR, DATA_DIR, DEFAULT_AUDIO_FILE, PRAYER_ORDER, audio_url_for

LIBRARY_DIR = Path(os.getenv("ADHAN_LIBRARY_DIR", str(DATA_DIR / "adhans"))).resolve()
LIBRARY_FILE = Path(os.getenv("ADHAN_LIBRARY_FILE", str(DATA_DIR / "adhan_library.json"))).resolve()

MB = 1024 * 1024
MAX_UPLOAD_BYTES = int(float(os.getenv("ADHAN_MAX_UPLOAD_MB", "15")) * MB)
LIBRARY_QUOTA_BYTES = int(float(os.getenv("ADHAN_LIBRARY_MAX_MB", "250")) * MB)
MIN_FREE_BYTES = int(float(os.getenv("ADHAN_MIN_FREE_MB", "100")) * MB)
MAX_FILES = int(os.getenv("ADHAN_LIBRARY_MAX_FILES", "40"))

# Fajr adhan bundled with every edition (and synced to ESP32 clocks).
FAJR_AUDIO_FILE = os.getenv("ADHAN_FAJR_AUDIO_FILE", "fajr_adhan.mp3")
BUNDLED_NAMES = {DEFAULT_AUDIO_FILE: "Bundled adhan", FAJR_AUDIO_FILE: "Fajr adhan (bundled)"}

RANDOM = "random"
PRAYER_PLACEHOLDER = re.compile(r"^prayer-(?P<prayer>[A-Za-z]+)\.mp3$")
LIBRARY_FILENAME = re.compile(r"^adhan-[a-z0-9-]{1,48}-[0-9a-f]{6}\.mp3$")

_lock = threading.RLock()


class LibraryError(ValueError):
    """A request the library cannot satisfy; the message is shown to the user."""

    def __init__(self, message: str, status_code: int = 400) -> None:
        super().__init__(message)
        self.status_code = status_code


# --------------------------------------------------------------------------- state


def default_fajr() -> str:
    return FAJR_AUDIO_FILE if bundled_path(FAJR_AUDIO_FILE) else DEFAULT_AUDIO_FILE


def _default_state() -> dict:
    # Until the owner chooses otherwise, Fajr plays the bundled Fajr adhan.
    return {"files": {}, "fajr": default_fajr(), "others": DEFAULT_AUDIO_FILE, "last": ""}


def _load_state() -> dict:
    state = _default_state()
    try:
        with open(LIBRARY_FILE, "r", encoding="utf-8") as f:
            stored = json.load(f)
    except (FileNotFoundError, json.JSONDecodeError, OSError):
        return state
    if isinstance(stored, dict):
        for key in ("fajr", "others", "last"):
            if isinstance(stored.get(key), str):
                state[key] = stored[key]
        if isinstance(stored.get("files"), dict):
            state["files"] = {
                name: meta for name, meta in stored["files"].items() if isinstance(meta, dict)
            }
    return state


def _save_state(state: dict) -> None:
    LIBRARY_FILE.parent.mkdir(parents=True, exist_ok=True)
    temporary = LIBRARY_FILE.with_suffix(".tmp")
    with open(temporary, "w", encoding="utf-8") as f:
        json.dump(state, f, indent=2)
    os.chmod(temporary, 0o600)
    temporary.replace(LIBRARY_FILE)


# --------------------------------------------------------------------------- files


def builtin_path() -> Path:
    return (APP_DIR / DEFAULT_AUDIO_FILE).resolve()


def bundled_path(filename: str) -> Path | None:
    """Path of a recording shipped with the app, if it is present."""
    if filename not in BUNDLED_NAMES:
        return None
    path = (APP_DIR / filename).resolve()
    return path if path.is_file() else None


def library_path(filename: str) -> Path | None:
    """Return the on-disk path of a library recording, or None if unknown."""
    if filename in BUNDLED_NAMES:
        return bundled_path(filename)
    if not LIBRARY_FILENAME.match(filename):
        return None
    path = (LIBRARY_DIR / filename).resolve()
    if path.parent != LIBRARY_DIR or not path.is_file():
        return None
    return path


def _uploaded_files() -> list[Path]:
    if not LIBRARY_DIR.is_dir():
        return []
    return sorted(
        (path for path in LIBRARY_DIR.iterdir() if path.is_file() and LIBRARY_FILENAME.match(path.name)),
        key=lambda path: path.stat().st_mtime,
    )


def _display_name(filename: str, meta: dict) -> str:
    name = meta.get("name")
    if isinstance(name, str) and name.strip():
        return name.strip()
    return BUNDLED_NAMES.get(filename, filename)


def list_adhans() -> list[dict]:
    with _lock:
        state = _load_state()
        entries: list[dict] = []
        for filename in BUNDLED_NAMES:
            path = bundled_path(filename)
            if path is None:
                continue
            meta = state["files"].get(filename, {})
            # The Fajr recording stays out of the random choice by default.
            default_rotation = filename != FAJR_AUDIO_FILE
            entries.append(
                {
                    "id": filename,
                    "name": _display_name(filename, meta),
                    "size": path.stat().st_size,
                    "builtin": True,
                    "rotation": meta.get("rotation", default_rotation) is not False,
                }
            )
        for path in _uploaded_files():
            meta = state["files"].get(path.name, {})
            entries.append(
                {
                    "id": path.name,
                    "name": _display_name(path.name, meta),
                    "size": path.stat().st_size,
                    "builtin": False,
                    "rotation": meta.get("rotation", True) is not False,
                    "uploaded": meta.get("uploaded", ""),
                }
            )
        selection = _selection_from_state(state)
        for entry in entries:
            entry["fajr_only"] = is_fajr_recording(entry, selection)
        return entries


def _library_bytes() -> int:
    return sum(path.stat().st_size for path in _uploaded_files())


def storage_status() -> dict:
    LIBRARY_DIR.mkdir(parents=True, exist_ok=True)
    usage = shutil.disk_usage(LIBRARY_DIR)
    used = _library_bytes()
    return {
        "used_bytes": used,
        "quota_bytes": LIBRARY_QUOTA_BYTES,
        "disk_free_bytes": usage.free,
        "reserved_bytes": MIN_FREE_BYTES,
        "max_upload_bytes": MAX_UPLOAD_BYTES,
        "max_files": MAX_FILES,
        "file_count": len(_uploaded_files()),
        "available_bytes": max(0, min(LIBRARY_QUOTA_BYTES - used, usage.free - MIN_FREE_BYTES)),
    }


def looks_like_mp3(content: bytes) -> bool:
    return content.startswith(b"ID3") or (
        len(content) > 1 and content[0] == 0xFF and content[1] & 0xE0 == 0xE0
    )


def _slug(name: str) -> str:
    stem = Path(name).stem if name.lower().endswith(".mp3") else name
    slug = re.sub(r"[^a-z0-9]+", "-", stem.lower()).strip("-")
    return slug[:48].strip("-") or "recording"


def _clean_display_name(name: str, fallback: str) -> str:
    text = re.sub(r"\s+", " ", Path((name or "").replace("\\", "/")).name).strip()
    if text.lower().endswith(".mp3"):
        text = text[:-4].strip()
    return text[:80] or fallback


def check_upload_size(declared_length: int) -> None:
    """Reject an upload early, before reading its body, when it cannot fit."""
    if declared_length > MAX_UPLOAD_BYTES:
        raise LibraryError(f"Choose an MP3 smaller than {MAX_UPLOAD_BYTES // MB} MB", 413)
    if declared_length > 0:
        _ensure_capacity(declared_length)


def _ensure_capacity(size: int) -> None:
    status = storage_status()
    if status["file_count"] >= MAX_FILES:
        raise LibraryError(
            f"The adhan library is limited to {MAX_FILES} recordings. Delete one before uploading another.",
            507,
        )
    if size > status["available_bytes"]:
        raise LibraryError(
            "Not enough storage for this recording. Delete an adhan you no longer use and try again.",
            507,
        )


def save_upload(content: bytes, original_name: str = "") -> dict:
    if not content:
        raise LibraryError("Choose an adhan MP3")
    if len(content) > MAX_UPLOAD_BYTES:
        raise LibraryError(f"Choose an MP3 smaller than {MAX_UPLOAD_BYTES // MB} MB", 413)
    if not looks_like_mp3(content):
        raise LibraryError("The uploaded file does not look like an MP3")
    with _lock:
        _ensure_capacity(len(content))
        LIBRARY_DIR.mkdir(parents=True, exist_ok=True)
        filename = f"adhan-{_slug(original_name)}-{secrets.token_hex(3)}.mp3"
        destination = LIBRARY_DIR / filename
        temporary = destination.with_suffix(".tmp")
        temporary.write_bytes(content)
        os.chmod(temporary, 0o600)
        temporary.replace(destination)
        state = _load_state()
        state["files"][filename] = {
            "name": _clean_display_name(original_name, filename),
            "uploaded": datetime.now().isoformat(timespec="seconds"),
            "rotation": True,
        }
        _save_state(state)
    return next(entry for entry in list_adhans() if entry["id"] == filename)


def update_adhan(filename: str, name: str | None = None, rotation: bool | None = None) -> dict:
    with _lock:
        if library_path(filename) is None:
            raise LibraryError("Adhan recording not found", 404)
        state = _load_state()
        meta = state["files"].setdefault(filename, {})
        if name is not None:
            meta["name"] = _clean_display_name(name, _display_name(filename, meta))
        if rotation is not None:
            meta["rotation"] = bool(rotation)
        _save_state(state)
    return next(entry for entry in list_adhans() if entry["id"] == filename)


def delete_adhan(filename: str) -> None:
    with _lock:
        if filename in BUNDLED_NAMES:
            raise LibraryError("Bundled recordings cannot be deleted")
        path = library_path(filename)
        if path is None:
            raise LibraryError("Adhan recording not found", 404)
        path.unlink()
        state = _load_state()
        state["files"].pop(filename, None)
        # Anything that pointed at the deleted recording falls back to the
        # bundled adhan so the schedule never references a missing file.
        if state["fajr"] == filename:
            state["fajr"] = default_fajr()
        if state["others"] == filename:
            state["others"] = DEFAULT_AUDIO_FILE
        if state["last"] == filename:
            state["last"] = ""
        _save_state(state)


# --------------------------------------------------------------------------- selection


def _selection_from_state(state: dict) -> dict:
    fajr = state["fajr"] if library_path(state["fajr"]) else default_fajr()
    others = state["others"]
    if others != RANDOM and not library_path(others):
        others = DEFAULT_AUDIO_FILE
    return {"fajr": fajr, "others": others}


def get_selection() -> dict:
    with _lock:
        state = _load_state()
    return _selection_from_state(state)


def set_selection(fajr: str | None = None, others: str | None = None) -> dict:
    with _lock:
        state = _load_state()
        if fajr is not None:
            if library_path(fajr) is None:
                raise LibraryError("Choose an adhan recording for Fajr")
            state["fajr"] = fajr
        if others is not None:
            if others != RANDOM and library_path(others) is None:
                raise LibraryError("Choose an adhan recording, or Random, for the other prayers")
            state["others"] = others
        _save_state(state)
    return get_selection()


def is_fajr_recording(entry: dict, selection: dict | None = None) -> bool:
    """A recording that must only ever play at Fajr.

    That is the recording chosen for Fajr, the bundled Fajr adhan, and any
    recording whose name mentions Fajr (such adhans usually contain the extra
    Fajr phrase).
    """
    selection = selection or get_selection()
    return (
        entry["id"] == selection["fajr"]
        or entry["id"] == FAJR_AUDIO_FILE
        or "fajr" in entry["id"].lower()
        or "fajr" in str(entry.get("name", "")).lower()
    )


def rotation_pool(selection: dict | None = None) -> list[str]:
    """Recordings eligible for the random choice used by Dhuhr to Isha.

    Fajr recordings are never eligible. Without any ticked non-Fajr
    recording, the regular bundled adhan is used.
    """
    selection = selection or get_selection()
    pool = [
        entry["id"]
        for entry in list_adhans()
        if entry["rotation"] and not is_fajr_recording(entry, selection)
    ]
    return pool or [DEFAULT_AUDIO_FILE]


def choose_for_prayer(prayer: str, rng: random.Random | None = None, record: bool = True) -> str:
    """Pick the recording to play for a prayer.

    Random choices avoid repeating the previous random pick when there is more
    than one recording in the rotation.
    """
    selection = get_selection()
    if prayer == "Fajr":
        return selection["fajr"]
    if selection["others"] != RANDOM:
        return selection["others"]
    pool = rotation_pool(selection)
    with _lock:
        state = _load_state()
        candidates = [name for name in pool if name != state.get("last")] if len(pool) > 1 else pool
        choice = (rng or random).choice(candidates)
        if record:
            state["last"] = choice
            _save_state(state)
    return choice


def placeholder_prayer(media_url: str) -> str | None:
    filename = Path(unquote(urlparse(media_url).path)).name
    match = PRAYER_PLACEHOLDER.match(filename)
    if not match:
        return None
    prayer = match.group("prayer").capitalize()
    return prayer if prayer in PRAYER_ORDER else None


def resolve_media_url(media_url: str, rng: random.Random | None = None) -> str:
    """Replace a per-prayer placeholder URL with the chosen recording's URL."""
    prayer = placeholder_prayer(media_url)
    if prayer is None:
        return media_url
    filename = choose_for_prayer(prayer, rng=rng)
    parsed = urlparse(media_url)
    directory = parsed.path.rsplit("/", 1)[0]
    return urlunparse(parsed._replace(path=f"{directory}/{filename}"))


def prayer_placeholder(prayer: str) -> str:
    return f"prayer-{prayer}.mp3"


def prayer_audio_url(prayer: str | None, request_base_url: str = "") -> str:
    """URL stored in a prayer's scheduled job.

    An explicit ``ADHAN_AUDIO_URL`` keeps its previous meaning: one external
    recording for every prayer, bypassing the library.
    """
    explicit_url = os.getenv("ADHAN_AUDIO_URL")
    if explicit_url:
        return explicit_url
    if prayer not in PRAYER_ORDER:
        return audio_url_for(DEFAULT_AUDIO_FILE, request_base_url)
    return audio_url_for(prayer_placeholder(prayer), request_base_url)
