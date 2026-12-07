"""Flash the color firmware only onto the Waveshare panel.

Refuses the Fennsill e-ink board (MAC 44:B1:76:B0:83:E8). Uploads only when
the USB MAC is 14:C1:9F:C1:ED:20, then waits for READY panel=color.
"""

import subprocess
import sys
import time
from pathlib import Path

TARGET = "14:c1:9f:c1:ed:20"
REFUSE = "44:b1:76:b0:83:e8"
ROOT = Path(__file__).resolve().parent
BIN = ROOT / ".pio" / "build" / "waveshare7" / "firmware.bin"
BOOT = ROOT / ".pio" / "build" / "waveshare7" / "bootloader.bin"
PARTS = ROOT / ".pio" / "build" / "waveshare7" / "partitions.bin"
APP0_CANDIDATES = (
    ROOT / ".pio" / "build" / "waveshare7" / "boot_app0.bin",
    Path.home()
    / ".platformio"
    / "packages"
    / "framework-arduinoespressif32@3.20014.231204"
    / "tools"
    / "partitions"
    / "boot_app0.bin",
)


def com_ports():
    import serial.tools.list_ports

    return [port.device for port in serial.tools.list_ports.comports()]


def esptool_base():
    return [sys.executable, "-m", "esptool", "--chip", "esp32s3"]


def read_mac(port):
    try:
        out = subprocess.run(
            esptool_base() + ["--port", port, "read_mac"],
            capture_output=True,
            text=True,
            timeout=20,
        )
    except (subprocess.TimeoutExpired, OSError):
        return ""
    text = (out.stdout or "") + (out.stderr or "")
    for line in text.splitlines():
        if "MAC:" in line:
            return line.split("MAC:", 1)[1].strip().lower()
    return ""


def flash_size(port):
    try:
        out = subprocess.run(
            esptool_base() + ["--port", port, "flash_id"],
            capture_output=True,
            text=True,
            timeout=20,
        )
    except (subprocess.TimeoutExpired, OSError):
        return "8MB"
    text = (out.stdout or "") + (out.stderr or "")
    for line in text.splitlines():
        if "Detected flash size" in line:
            size = line.split(":", 1)[1].strip().upper().replace(" ", "")
            if size in ("8MB", "16MB"):
                return size
    return "8MB"


def boot_app0():
    for path in APP0_CANDIDATES:
        if path.exists():
            return path
    return None


def upload(port, size):
    app0 = boot_app0()
    if app0 is None:
        print("missing boot_app0.bin")
        return False
    cmd = esptool_base() + [
        "--port",
        port,
        "--baud",
        "921600",
        "write_flash",
        "-z",
        "--flash_mode",
        "dio",
        "--flash_freq",
        "80m",
        "--flash_size",
        size,
        "0x0",
        str(BOOT),
        "0x8000",
        str(PARTS),
        "0xe000",
        str(app0),
        "0x10000",
        str(BIN),
    ]
    return subprocess.call(cmd) == 0


def wait_ready(port):
    import serial

    time.sleep(2)
    try:
        link = serial.Serial(port, 115200, timeout=0.3)
    except serial.SerialException as exc:
        print(f"serial open failed: {exc}")
        return False
    link.write(b"HELLO\n")
    deadline = time.time() + 12
    buf = b""
    while time.time() < deadline:
        buf += link.read(256)
        if b"panel=color" in buf and b"id=FS14C19FC1ED20" in buf and b"touch=1" in buf:
            print(buf.decode("ascii", "replace").strip())
            link.close()
            return True
    print(buf.decode("ascii", "replace").strip())
    link.close()
    return False


def main():
    if not BIN.exists():
        print(f"missing {BIN}")
        return 1
    ports = com_ports()
    if not ports:
        print("no COM port")
        return 1
    chosen = None
    for port in ports:
        mac = read_mac(port)
        print(f"{port} mac={mac or 'none'}")
        if mac == REFUSE:
            print(f"refuse {port}: Fennsill e-ink panel")
            continue
        if mac == TARGET:
            chosen = port
            break
    if not chosen:
        print(f"Waveshare MAC {TARGET} is not on USB")
        return 1
    size = flash_size(chosen)
    print(f"flash {chosen} size={size}")
    if not upload(chosen, size):
        print("upload failed")
        return 1
    if not wait_ready(chosen):
        print("READY panel=color was not seen")
        return 1
    print("flashed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
