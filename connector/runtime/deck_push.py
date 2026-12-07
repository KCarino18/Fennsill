"""Send one color deck card over USB. The e-ink queue does not use this."""

from __future__ import annotations

import os
import sys
from pathlib import Path

_HERE = Path(__file__).resolve().parent
_ROOT = Path(os.environ.get("FENNSILL_ROOT") or (_HERE.parents[1] if _HERE.name == "runtime" else _HERE.parent))
sys.path.insert(0, str(_ROOT / "firmware"))
sys.path.insert(0, str(_ROOT / "connector"))
sys.path.insert(0, str(_HERE))

from push_page import DEFAULT_READY_TIMEOUT, DEFAULT_SHOW_TIMEOUT, open_panel, read_line, wait_ready  # noqa: E402
from security import SecurityError  # noqa: E402
from serial_guard import SerialBusy, SerialGuard  # noqa: E402
from usb_protocol import encode_deck_show, split_deck  # noqa: E402

LOCK_TIMEOUT = float(os.environ.get("FENNSILL_SERIAL_LOCK_TIMEOUT") or 45.0)


def deck_card_key(blob: bytes) -> str:
    """Stable replace key. An empty string is the single front one-shot card."""
    if len(blob) < 37 or blob[0] != 1:
        raise ValueError("deck card is too short")
    if blob[2] or blob[5] == 0:
        return ""
    return blob[5:37].split(b"\x00", 1)[0].decode("utf-8", "replace")


def _deck_path() -> Path:
    from display_queue import queue_path

    return queue_path().with_name("color_deck.json")


def _read_deck_file(path: Path | None = None) -> dict:
    import json

    target = path or _deck_path()
    try:
        data = json.loads(target.read_text(encoding="utf-8"))
    except (OSError, ValueError):
        return {"boot": "", "cards": []}
    if not isinstance(data, dict):
        return {"boot": "", "cards": []}
    cards = data.get("cards") if isinstance(data.get("cards"), list) else []
    return {"boot": str(data.get("boot") or ""), "cards": cards}


def _write_deck_file(data: dict, path: Path | None = None) -> None:
    import json

    target = path or _deck_path()
    target.parent.mkdir(parents=True, exist_ok=True)
    target.write_text(json.dumps(data), encoding="utf-8")


def remember_deck_blob(blob: bytes, path: Path | None = None) -> None:
    """Keep the latest card for a slot so a reboot can be restored without the cloud."""
    import base64

    key = deck_card_key(blob)
    data = _read_deck_file(path)
    cards = []
    for card in data["cards"]:
        if not isinstance(card, dict) or card.get("key") == key:
            continue
        cards.append(card)
    cards.append({"key": key, "blob": base64.b64encode(blob).decode("ascii")})
    data["cards"] = cards[-8:]
    _write_deck_file(data, path)


def _pending_path() -> Path:
    return _deck_path().with_name("color_pending.json")


def _read_pending(path: Path | None = None) -> list:
    import json

    target = path or _pending_path()
    try:
        data = json.loads(target.read_text(encoding="utf-8"))
    except (OSError, ValueError):
        return []
    return data if isinstance(data, list) else []


def save_pending_color(job: dict, path: Path | None = None) -> None:
    """Keep a claimed color job until the panel accepts it."""
    import json

    job_id = str(job.get("job_id") or "")
    if not job_id:
        return
    kept = {
        "job_id": job_id,
        "title": job.get("title") or "",
        "model": job.get("model") or "",
        "payload": job.get("payload") or "",
        "html": job.get("html") or "",
        "svg": job.get("svg") or "",
    }
    rows = [row for row in _read_pending(path) if str(row.get("job_id") or "") != job_id]
    rows.append(kept)
    target = path or _pending_path()
    target.parent.mkdir(parents=True, exist_ok=True)
    target.write_text(json.dumps(rows[-8:]), encoding="utf-8")


def pending_color_jobs(path: Path | None = None) -> list:
    return [row for row in _read_pending(path) if isinstance(row, dict) and row.get("job_id")]


def drop_pending_color(job_id: str, path: Path | None = None) -> None:
    import json

    rows = [row for row in _read_pending(path) if str(row.get("job_id") or "") != str(job_id)]
    target = path or _pending_path()
    target.parent.mkdir(parents=True, exist_ok=True)
    target.write_text(json.dumps(rows), encoding="utf-8")


def restore_deck_after_boot(boot: str, path: Path | None = None) -> int:
    """Resend saved cards when the panel's RAM boot id changes. Returns how many were sent."""
    import base64

    token = str(boot or "")
    if not token:
        return 0
    data = _read_deck_file(path)
    if data.get("boot") == token:
        return 0
    sent = 0
    for card in list(data.get("cards") or []):
        if not isinstance(card, dict):
            continue
        raw = card.get("blob")
        if not isinstance(raw, str) or not raw:
            continue
        push_deck_blob(base64.b64decode(raw), remember=False)
        sent += 1
    data = _read_deck_file(path)
    data["boot"] = token
    _write_deck_file(data, path)
    return sent


DECK_FULL_ERROR = (
    "Touch deck is full (5 tabs). Reuse a slot to replace a scheduled tab."
)


def _read_deck_reply(ser, timeout: float, prefix: str) -> str:
    """Skip boot-log lines until the deck ACK, NAK, or OK."""
    import time

    deadline = time.time() + timeout
    last = ""
    while time.time() < deadline:
        last = read_line(ser, max(0.2, min(2.0, deadline - time.time())))
        if not last:
            continue
        if last.startswith(prefix) or last.startswith("NAK") or last.startswith("ERR"):
            return last
    return last


def push_deck_blob(blob: bytes, *, remember: bool = True) -> list[str]:
    import serial

    from panel_ports import list_candidate_ports, panel_absence_message

    packets = split_deck(blob)
    show = encode_deck_show(blob)
    try:
        with SerialGuard(timeout=LOCK_TIMEOUT):
            candidates = list_candidate_ports()
            if len(candidates) != 1:
                scan = {"ready": candidates if len(candidates) > 1 else [], "busy": [], "silent": [], "candidates": len(candidates)}
                raise SecurityError(panel_absence_message(scan))
            port = candidates[0]["port"]
            ser = None
            last_open_err = None
            for attempt in range(1, 4):
                try:
                    ser = open_panel(port)
                    break
                except serial.SerialException as exc:
                    last_open_err = exc
                    import time

                    time.sleep(0.35 * attempt)
            if ser is None:
                raise SecurityError(f"{port} is busy. Retry in a few seconds.") from last_open_err
            replies = []
            try:
                wait_ready(ser, timeout=DEFAULT_READY_TIMEOUT)
                for packet in packets:
                    ser.write(packet)
                    ser.flush()
                    line = _read_deck_reply(ser, 8.0, "ACK")
                    replies.append(line)
                    if not line.startswith("ACK"):
                        raise SecurityError(line or "Deck chunk failed.")
                ser.write(show)
                ser.flush()
                done = _read_deck_reply(ser, DEFAULT_SHOW_TIMEOUT, "OK")
                replies.append(done)
                if not done.startswith("OK"):
                    if "deck full" in done.lower():
                        raise SecurityError(DECK_FULL_ERROR)
                    raise SecurityError(done or "Deck show failed.")
                if remember:
                    remember_deck_blob(blob)
                return replies
            finally:
                ser.close()
    except SerialBusy as exc:
        raise SecurityError(str(exc)) from exc
    except TimeoutError as exc:
        raise SecurityError(str(exc)) from exc
