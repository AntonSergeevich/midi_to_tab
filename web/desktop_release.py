"""Последняя версия программы NASLUX Stage для Windows (desktop/).

Сборку выкладывает CI (.github/workflows/desktop.yml) в релизы GitHub с
тегом stage-v<версия>: репозиторий публичный, файл скачивается без входа.
Сайт только отвечает, какая версия последняя и откуда её брать -- программа
спрашивает сайт, а не GitHub, чтобы адрес можно было поменять, не
выпуская новую программу.
"""
from __future__ import annotations

import json
import re
import threading
import time
import urllib.request

REPO = "AntonSergeevich/midi_to_tab"
RELEASES = f"https://api.github.com/repos/{REPO}/releases?per_page=30"
TTL = 600            # GitHub без ключа -- 60 запросов в час, хватает с запасом
TAG = re.compile(r"^stage-v(\d+)\.(\d+)\.(\d+)$")

_lock = threading.Lock()
_cache: dict = {"at": 0.0, "value": None}


def pick(releases: list) -> dict | None:
    """Самый новый релиз программы с .exe: {version, url, size, sha256, notes}."""
    best, best_key = None, None
    for r in releases or []:
        m = TAG.match(str(r.get("tag_name") or ""))
        if not m or r.get("draft") or r.get("prerelease"):
            continue
        exe = next((a for a in r.get("assets") or []
                    if str(a.get("name", "")).lower().endswith(".exe")), None)
        if exe is None:
            continue
        key = tuple(int(x) for x in m.groups())
        if best_key is None or key > best_key:
            digest = str(exe.get("digest") or "")
            best_key, best = key, {
                "version": ".".join(m.groups()),
                "url": exe.get("browser_download_url", ""),
                "size": int(exe.get("size") or 0),
                "sha256": digest[7:] if digest.startswith("sha256:") else "",
                "notes": str(r.get("body") or "")[:2000],
            }
    return best


def _fetch() -> list:
    request = urllib.request.Request(RELEASES, headers={
        "Accept": "application/vnd.github+json", "User-Agent": "naslux-site"})
    with urllib.request.urlopen(request, timeout=10) as response:
        return json.loads(response.read())


def latest(fetch=_fetch) -> dict | None:
    """Кэш на TTL; GitHub не ответил -- старый ответ, если был."""
    with _lock:
        if _cache["value"] is not None and time.time() - _cache["at"] < TTL:
            return _cache["value"]
    try:
        value = pick(fetch())
    except Exception as error:  # noqa: BLE001 -- сеть, JSON: отдаём что было
        print(f"desktop_release: GitHub не ответил: {error}")
        with _lock:
            return _cache["value"]
    with _lock:
        _cache.update(at=time.time(), value=value)
    return value
