"""Color-page packets stay off the 1-bit path, and the longer READY line still parses."""

import struct
import sys
import zlib
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

from panel_ports import FENNSILL_READY_RE, parse_device_id
from usb_protocol import (
    COLOR_CHUNK_MAGIC,
    COLOR_SHOW_MAGIC,
    FRAME_BYTES,
    MODEL_COLOR,
    PanelLink,
    crc32,
    encode_deck_show,
    encode_jpeg_show,
    pack_deck_chart,
    pack_deck_jpeg,
    stable_slot,
    push_frame,
    split_deck,
    split_jpeg,
)


def test_jpeg_roundtrip():
    blob = bytes((index * 17) % 256 for index in range(1500))
    packets = split_jpeg(blob)
    assert len(packets) == 2
    parts = {}
    total = None
    for packet in packets:
        assert packet.startswith(COLOR_CHUNK_MAGIC)
        index, count, length, expected = struct.unpack_from("<HHHI", packet, 4)
        payload = packet[14 : 14 + length]
        assert crc32(payload) == expected
        assert zlib.crc32(payload) & 0xFFFFFFFF == expected
        parts[index] = payload
        total = count
    data = b"".join(parts[index] for index in range(total))
    assert data == blob
    show = encode_jpeg_show(blob)
    assert show.startswith(COLOR_SHOW_MAGIC)
    assert struct.unpack("<I", show[4:8])[0] == crc32(blob)


def test_ready_line_keeps_old_fields():
    line = b"READY 1.3.0 id=FS14C19FC1ED20 serial=FS14C19FC1ED20 panel=color touch=1\n"
    assert FENNSILL_READY_RE.search(line)
    assert parse_device_id(line) == "FS14C19FC1ED20"


def test_eink_link_does_not_accept_color():
    link = PanelLink()
    link.feed(split_jpeg(b"\xff\xd8\xff" + b"\x00" * 40)[0])
    assert link.frame is None


def test_one_bit_path_unchanged():
    frame = bytes([0xFF] * FRAME_BYTES)
    link = PanelLink()
    replies = push_frame(link, frame)
    assert replies[-1] == "OK"
    assert link.frame == frame


def test_stable_slot_replaces_same_command():
    assert stable_slot(title="NFL scores") == "nfl"
    assert stable_slot(kind="nfl_scores") == "nfl"
    assert stable_slot(title="Top commanders") == "commanders"
    assert stable_slot(slot="morning", title="NFL scores") == "morning"
    assert stable_slot(slot="nfl-sunday") == "nfl-sunday"
    assert stable_slot(title="NFL standings") == "nfl-standings"
    assert stable_slot(title="Week 13") == "week-13"
    assert stable_slot() == ""
    again = pack_deck_jpeg(slot=stable_slot(title="NFL scores"), title="NFL scores", jpeg=b"\xff\xd8\xff\xd9")
    first = pack_deck_jpeg(slot="nfl", title="NFL scores", jpeg=b"\xff\xd8\xff\xd9")
    assert again[5:37].split(b"\x00", 1)[0] == first[5:37].split(b"\x00", 1)[0]


def test_deck_card_replaces_by_slot():
    first = pack_deck_chart(
        slot="morning",
        title="Open",
        chart_type="bar",
        labels=["Mon", "Tue"],
        values=[1, 2],
        explanations=["start", ""],
    )
    again = pack_deck_chart(
        slot="morning",
        title="Open",
        labels=["Mon", "Tue"],
        values=[3, 4],
        explanations=["later", ""],
    )
    assert first[5:37].split(b"\x00", 1)[0] == b"morning"
    assert again[5:37].split(b"\x00", 1)[0] == b"morning"
    packets = split_deck(first)
    assert packets[0].startswith(b"AFD1")
    show = encode_deck_show(first)
    assert show.startswith(b"AFS3")
    assert struct.unpack("<I", show[4:8])[0] == crc32(first)


def test_deck_cache_replaces_slot_and_tracks_boot():
    import base64
    import json
    import os

    sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "connector" / "runtime"))
    from deck_push import deck_card_key, remember_deck_blob, restore_deck_after_boot

    path = Path(os.environ.get("TEMP") or ".") / "fennsill-deck-test.json"
    if path.exists():
        path.unlink()
    first = pack_deck_chart(slot="morning", title="Open", labels=["Mon"], values=[1])
    again = pack_deck_chart(slot="morning", title="Open", labels=["Mon"], values=[9])
    shot = pack_deck_chart(title="Now", labels=["Mon"], values=[2])
    assert deck_card_key(first) == "morning"
    assert deck_card_key(shot) == ""
    remember_deck_blob(first, path)
    remember_deck_blob(again, path)
    remember_deck_blob(shot, path)
    saved = json.loads(path.read_text(encoding="utf-8"))
    keys = [card["key"] for card in saved["cards"]]
    assert keys == ["morning", ""]
    assert base64.b64decode(saved["cards"][0]["blob"]) == again
    # No panel in this test: a new boot id with cards would try USB. Same boot must not.
    assert restore_deck_after_boot("", path) == 0
    saved["boot"] = "9"
    path.write_text(json.dumps(saved), encoding="utf-8")
    assert restore_deck_after_boot("9", path) == 0
    path.unlink()


def test_model_locks_once():
    link = PanelLink()
    assert b"model=FS-EK7" in link.feed(b"HELLO\n")
    assert link.feed(b"MODELSET FS-CT7\n") == b"OK\n"
    assert link.model == MODEL_COLOR
    assert link.feed(b"MODELSET FS-EK7\n") == b"ERR model locked\n"


if __name__ == "__main__":
    test_jpeg_roundtrip()
    test_ready_line_keeps_old_fields()
    test_eink_link_does_not_accept_color()
    test_one_bit_path_unchanged()
    test_stable_slot_replaces_same_command()
    test_deck_card_replaces_by_slot()
    test_deck_cache_replaces_slot_and_tracks_boot()
    test_model_locks_once()
    print("ok")
