"""Local display queue shared by the Fennsill Agent and Desk.

Jobs claimed from the cloud are rendered here (frame + preview), then played
in order. Desk can reorder waiting items and remove them. The Agent holds the
panel for hold_sec after a successful show before advancing.
"""

from __future__ import annotations

import json
import os
import sys
import time
import uuid
from contextlib import contextmanager
from pathlib import Path
from typing import Callable

_HERE = Path(__file__).resolve().parent
_DEFAULT_ROOT = _HERE.parents[1] if _HERE.name == "runtime" else _HERE.parent
ROOT = Path(os.environ.get("FENNSILL_ROOT") or _DEFAULT_ROOT)

FRAME_BYTES = 48000
MAX_HOLD_SEC = 6 * 3600
STATUS_WAITING = "waiting"
STATUS_SHOWING = "showing"


def _local_app() -> Path:
    local = os.environ.get("LOCALAPPDATA")
    if local:
        return Path(local) / "FennsillApp"
    return ROOT


def queue_path() -> Path:
    env = os.environ.get("FENNSILL_DISPLAY_QUEUE")
    if env:
        return Path(env)
    preferred = ROOT / "connector" / "display_queue.json"
    if preferred.parent.is_dir() or ROOT.is_dir():
        return preferred
    return _local_app() / "display_queue.json"


def previews_dir() -> Path:
    env = os.environ.get("FENNSILL_QUEUE_PREVIEWS")
    if env:
        return Path(env)
    d = ROOT / "connector" / "queue_previews"
    d.mkdir(parents=True, exist_ok=True)
    return d


def clamp_hold_sec(value) -> int:
    try:
        n = int(value or 0)
    except (TypeError, ValueError):
        n = 0
    return max(0, min(n, MAX_HOLD_SEC))


class QueueLockError(OSError):
    """Could not acquire the shared Desk/Agent queue lock in time."""


class QueueParseError(ValueError):
    """Queue JSON was unreadable; must not be overwritten with an empty queue."""


def _lock_path_for(path: Path) -> Path:
    # Match Desk: display_queue.json.lock (not Path.with_suffix tricks).
    return Path(str(path) + ".lock")


@contextmanager
def _file_lock(path: Path):
    """Exclusive lock compatible with Desk's FileShare.None on the .lock file."""
    path.parent.mkdir(parents=True, exist_ok=True)
    lock_path = _lock_path_for(path)
    deadline = time.time() + 8.0
    if sys.platform == "win32":
        import ctypes
        from ctypes import wintypes

        kernel32 = ctypes.windll.kernel32
        GENERIC_READ = 0x80000000
        GENERIC_WRITE = 0x40000000
        OPEN_ALWAYS = 4
        FILE_ATTRIBUTE_NORMAL = 0x80
        INVALID_HANDLE_VALUE = wintypes.HANDLE(-1).value

        handle = INVALID_HANDLE_VALUE
        while True:
            handle = kernel32.CreateFileW(
                str(lock_path),
                GENERIC_READ | GENERIC_WRITE,
                0,  # FILE_SHARE_NONE — same as Desk FileShare.None
                None,
                OPEN_ALWAYS,
                FILE_ATTRIBUTE_NORMAL,
                None,
            )
            if handle != INVALID_HANDLE_VALUE:
                break
            if time.time() >= deadline:
                raise QueueLockError(f"Timeout locking {lock_path}")
            time.sleep(0.05)
        try:
            yield
        finally:
            kernel32.CloseHandle(handle)
        return

    fd = None
    while True:
        try:
            fd = os.open(str(lock_path), os.O_CREAT | os.O_RDWR)
            break
        except OSError:
            if time.time() >= deadline:
                raise QueueLockError(f"Timeout locking {lock_path}")
            time.sleep(0.05)
    try:
        import fcntl

        while True:
            try:
                fcntl.flock(fd, fcntl.LOCK_EX | fcntl.LOCK_NB)
                break
            except OSError:
                if time.time() >= deadline:
                    raise QueueLockError(f"Timeout locking {lock_path}")
                time.sleep(0.05)
        yield
    finally:
        try:
            import fcntl

            fcntl.flock(fd, fcntl.LOCK_UN)
        except OSError:
            pass
        try:
            os.close(fd)
        except OSError:
            pass


def _empty() -> dict:
    return {"version": 1, "items": [], "updated_at": _stamp(), "generation": 0}


def _stamp() -> str:
    return time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime())


def _atomic_write(path: Path, payload: dict) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    tmp = path.with_suffix(path.suffix + ".tmp")
    data = json.dumps(payload, indent=2)
    tmp.write_text(data, encoding="utf-8")
    os.replace(str(tmp), str(path))


def _parse_queue_unlocked(path: Path, *, allow_empty_missing: bool = True) -> dict:
    if not path.is_file():
        if allow_empty_missing:
            return _empty()
        raise QueueParseError(f"Queue file missing: {path}")
    try:
        # Desk (C# Encoding.UTF8) may write a BOM — utf-8-sig strips it.
        raw_text = path.read_text(encoding="utf-8-sig")
    except OSError as exc:
        raise QueueParseError(str(exc)) from exc
    if not raw_text.strip():
        return _empty()
    try:
        data = json.loads(raw_text)
    except json.JSONDecodeError as exc:
        # Torn read / partial write — never treat as empty or we wipe the queue.
        raise QueueParseError(str(exc)) from exc
    if not isinstance(data, dict):
        raise QueueParseError("Queue root must be an object")
    items = data.get("items")
    if not isinstance(items, list):
        items = []
    cleaned = []
    for raw in items:
        if not isinstance(raw, dict):
            continue
        item_id = str(raw.get("id") or "").strip()
        if not item_id:
            continue
        cleaned.append(
            {
                "id": item_id,
                "job_id": str(raw.get("job_id") or ""),
                "title": str(raw.get("title") or "")[:80],
                "hold_sec": clamp_hold_sec(raw.get("hold_sec")),
                "preview_path": str(raw.get("preview_path") or ""),
                "frame_path": str(raw.get("frame_path") or ""),
                "status": str(raw.get("status") or STATUS_WAITING),
                "created_at": str(raw.get("created_at") or _stamp()),
                "held_until": raw.get("held_until"),
            }
        )
    try:
        generation = int(data.get("generation") or 0)
    except (TypeError, ValueError):
        generation = 0
    return {
        "version": 1,
        "items": cleaned,
        "updated_at": data.get("updated_at") or _stamp(),
        "generation": generation,
    }


def _read_queue_retry(path: Path) -> dict:
    """Read under an already-held lock; retry briefly on torn JSON."""
    last_exc: Exception | None = None
    for _ in range(10):
        try:
            return _parse_queue_unlocked(path)
        except QueueParseError as exc:
            last_exc = exc
            time.sleep(0.05)
    assert last_exc is not None
    raise last_exc


def load_queue() -> dict:
    path = queue_path()
    with _file_lock(path):
        return _read_queue_retry(path)


def save_queue(data: dict) -> dict:
    path = queue_path()
    payload = {
        "version": 1,
        "items": list(data.get("items") or []),
        "updated_at": _stamp(),
        "generation": int(data.get("generation") or 0),
    }
    with _file_lock(path):
        _atomic_write(path, payload)
    return payload


def _mutate(mutator: Callable[[dict], object]) -> object:
    """Read-modify-write under one lock so Desk remove cannot be overwritten."""
    path = queue_path()
    with _file_lock(path):
        data = _read_queue_retry(path)
        result = mutator(data)
        payload = {
            "version": 1,
            "items": list(data.get("items") or []),
            "updated_at": _stamp(),
            "generation": int(data.get("generation") or 0),
        }
        _atomic_write(path, payload)
        return result


def _delete_files(item: dict) -> None:
    for key in ("preview_path", "frame_path"):
        p = Path(str(item.get(key) or ""))
        if not p.is_file():
            continue
        try:
            p.unlink()
        except OSError:
            pass


def append_item(
    *,
    job_id: str,
    title: str,
    hold_sec: int,
    frame: bytes,
) -> dict:
    if len(frame) != FRAME_BYTES:
        raise ValueError("frame must be 48000 bytes")
    item_id = uuid.uuid4().hex
    folder = previews_dir()
    folder.mkdir(parents=True, exist_ok=True)
    frame_path = folder / f"{item_id}.bin"
    preview_path = folder / f"{item_id}.png"
    frame_path.write_bytes(frame)
    from render import write_png

    write_png(frame, preview_path)
    item = {
        "id": item_id,
        "job_id": str(job_id or ""),
        "title": (title or "")[:80] or item_id[:8],
        "hold_sec": clamp_hold_sec(hold_sec),
        "preview_path": str(preview_path),
        "frame_path": str(frame_path),
        "status": STATUS_WAITING,
        "created_at": _stamp(),
        "held_until": None,
    }

    def _add(data: dict):
        data.setdefault("items", []).append(item)
        return item

    return _mutate(_add)  # type: ignore[return-value]


def has_job(job_id: str) -> bool:
    jid = str(job_id or "").strip()
    if not jid:
        return False
    return any(str(i.get("job_id") or "") == jid for i in load_queue()["items"])


def list_items() -> list[dict]:
    return list(load_queue()["items"])


def move_item(item_id: str, direction: int) -> bool:
    """Move a waiting item up (-1) or down (+1). Showing item stays at head."""

    def _move(data: dict):
        items = data["items"]
        idx = next((i for i, it in enumerate(items) if it["id"] == item_id), None)
        if idx is None:
            return False
        if items[idx].get("status") == STATUS_SHOWING:
            return False
        new_idx = idx + int(direction)
        if new_idx < 0 or new_idx >= len(items):
            return False
        if items[new_idx].get("status") == STATUS_SHOWING:
            return False
        items[idx], items[new_idx] = items[new_idx], items[idx]
        return True

    return bool(_mutate(_move))


def remove_item(item_id: str) -> dict | None:
    removed_box: dict = {"item": None}

    def _remove(data: dict):
        items = data["items"]
        idx = next((i for i, it in enumerate(items) if it["id"] == item_id), None)
        if idx is None:
            return None
        removed = items.pop(idx)
        # Desk removed the live page — bump generation so Agent interrupts hold.
        if removed.get("status") == STATUS_SHOWING:
            data["generation"] = int(data.get("generation") or 0) + 1
        removed_box["item"] = removed
        return removed

    removed = _mutate(_remove)
    if isinstance(removed, dict):
        _delete_files(removed)
        return removed
    return None


def head_item() -> dict | None:
    items = load_queue()["items"]
    return items[0] if items else None


def queue_generation() -> int:
    try:
        return int(load_queue().get("generation") or 0)
    except (TypeError, ValueError):
        return 0


def mark_showing(item_id: str, held_until: float | None = None) -> dict | None:
    def _mark(data: dict):
        found = None
        for it in data["items"]:
            if it["id"] == item_id:
                it["status"] = STATUS_SHOWING
                it["held_until"] = held_until
                found = it
            elif it.get("status") == STATUS_SHOWING:
                it["status"] = STATUS_WAITING
                it["held_until"] = None
        return found

    result = _mutate(_mark)
    return result if isinstance(result, dict) else None


def finish_head(item_id: str) -> dict | None:
    """Remove the finished showing item from the queue."""
    return remove_item(item_id)


def load_frame_bytes(item: dict) -> bytes:
    path = Path(str(item.get("frame_path") or ""))
    data = path.read_bytes()
    if len(data) != FRAME_BYTES:
        raise ValueError("Stored queue frame is damaged.")
    return data
