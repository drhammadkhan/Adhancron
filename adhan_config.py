from __future__ import annotations

import os
from pathlib import Path
import shlex
import json


APP_DIR = Path(os.getenv("ADHAN_APP_DIR", Path(__file__).resolve().parent)).resolve()
DATA_DIR = Path(os.getenv("ADHAN_DATA_DIR", APP_DIR / "data")).resolve()
ENV_FILE = DATA_DIR / "adhan.env"

PRAYER_TIMES_FILE = Path(
    os.getenv("PRAYER_TIMES_FILE", str(DATA_DIR / "prayer_times.json"))
).resolve()
OVERRIDE_FILE = Path(
    os.getenv("ADHAN_OVERRIDE_FILE", str(DATA_DIR / "adhan_overrides.json"))
).resolve()
STATUS_FILE = Path(
    os.getenv("ADHAN_STATUS_FILE", str(DATA_DIR / "adhan_update_status.json"))
).resolve()
SETTINGS_FILE = Path(
    os.getenv("ADHAN_SETTINGS_FILE", str(DATA_DIR / "adhan_settings.json"))
).resolve()

PRAYER_ORDER = ["Fajr", "Dhuhr", "Asr", "Maghrib", "Isha"]

DEFAULT_VOLUME = os.getenv("ADHAN_VOLUME", "0.8")
DEFAULT_AUDIO_FILE = os.getenv("ADHAN_AUDIO_FILE", "adhan_final.mp3")
DEFAULT_TAKBEER_FILE = os.getenv("ADHAN_TAKBEER_FILE", "eid_takbeer.mp3")
PYTHON_EXECUTABLE = os.getenv("ADHAN_PYTHON", "/usr/local/bin/python")

PUBLIC_BASE_URL = os.getenv("PUBLIC_BASE_URL", "").rstrip("/")
ADHAN_AUDIO_BASE_URL = os.getenv("ADHAN_AUDIO_BASE_URL", "").rstrip("/")


def saved_setting(name: str) -> str:
    try:
        with open(SETTINGS_FILE, "r", encoding="utf-8") as f:
            value = json.load(f).get(name, "")
    except Exception:
        return ""
    return value.strip() if isinstance(value, str) else ""


def audio_url_for(filename: str, request_base_url: str = "") -> str:
    explicit_env = {
        DEFAULT_AUDIO_FILE: "ADHAN_AUDIO_URL",
        DEFAULT_TAKBEER_FILE: "ADHAN_TAKBEER_URL",
    }.get(filename)
    explicit_url = os.getenv(explicit_env) if explicit_env else ""
    if explicit_url:
        return explicit_url
    if ADHAN_AUDIO_BASE_URL:
        return f"{ADHAN_AUDIO_BASE_URL}/{filename}"
    saved_public_base_url = saved_setting("public_base_url").rstrip("/")
    if saved_public_base_url:
        return f"{saved_public_base_url}/audio/{filename}"
    if PUBLIC_BASE_URL:
        return f"{PUBLIC_BASE_URL}/audio/{filename}"
    if request_base_url:
        return f"{request_base_url.rstrip('/')}/audio/{filename}"
    return f"http://127.0.0.1:8090/audio/{filename}"


def default_audio_url(request_base_url: str = "") -> str:
    return audio_url_for(DEFAULT_AUDIO_FILE, request_base_url)


def default_takbeer_url(request_base_url: str = "") -> str:
    return audio_url_for(DEFAULT_TAKBEER_FILE, request_base_url)


def trigger_command(audio_url: str | None = None, volume: str | None = None) -> str:
    resolved_audio_url = audio_url or default_audio_url()
    resolved_volume = volume or DEFAULT_VOLUME
    return (
        f"cd {shlex.quote(str(APP_DIR))} && . {shlex.quote(str(ENV_FILE))} "
        f"&& {shlex.quote(PYTHON_EXECUTABLE)} {shlex.quote(str(APP_DIR / 'trigger_ha.py'))} "
        f"{shlex.quote(resolved_audio_url)} {shlex.quote(str(resolved_volume))} "
        f">> {shlex.quote(str(DATA_DIR / 'adhan.log'))} 2>&1"
    )
