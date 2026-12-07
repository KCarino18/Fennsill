"""Turn a Claude HTML or SVG Artifact into the panel's 800x480 1-bit frame.

The Chromium render is local-only: no network, no file URLs, fixed viewport,
and a hard timeout. External schemes are refused before the browser starts.
"""

from __future__ import annotations

import os
import re
import struct
import zlib
from pathlib import Path

WIDTH = 800
HEIGHT = 480
PAGE_MAX_W = 1600
PAGE_MAX_H = 2880
PAGE_PIXELS = WIDTH * PAGE_MAX_H
JPEG_FILE_MAX = 512 * 1024
ROW_BYTES = WIDTH // 8
FRAME_BYTES = ROW_BYTES * HEIGHT
THRESHOLD = 128
MAX_ARTIFACT_CHARS = 512_000
RENDER_TIMEOUT_MS = 8_000
NAV_TIMEOUT_MS = 5_000
MAX_PNG_BYTES = 8_000_000

CSP = (
    "default-src 'none'; "
    "img-src data:; "
    "style-src 'unsafe-inline'; "
    "font-src data:; "
    "script-src 'none'; "
    "connect-src 'none'; "
    "frame-src 'none'; "
    "object-src 'none'; "
    "media-src 'none'; "
    "worker-src 'none'; "
    "base-uri 'none'; "
    "form-action 'none'"
)

SHELL = """<!DOCTYPE html>
<html>
<head>
<meta charset="utf-8">
<meta http-equiv="Content-Security-Policy" content="{csp}">
<style>
  html, body {{
    margin: 0;
    padding: 0;
    width: {width}px;
    height: {height}px;
    overflow: hidden;
    background: #ffffff;
  }}
  body {{
    box-sizing: border-box;
  }}
  #root {{
    width: {width}px;
    height: {height}px;
    overflow: hidden;
    background: #ffffff;
  }}
  #root > svg {{
    display: block;
    width: {width}px;
    height: {height}px;
  }}
</style>
{extra_styles}
</head>
<body>
<div id="root">{body}</div>
</body>
</html>
"""

_STYLE_RE = re.compile(r"<style\b[^>]*>.*?</style>", re.IGNORECASE | re.DOTALL)


def _size_ok(text, label):
    if not isinstance(text, str):
        raise ValueError(f"{label} must be a string.")
    if len(text) > MAX_ARTIFACT_CHARS:
        raise ValueError(f"{label} is too large.")
    return text


def _extract_styles(doc: str) -> str:
    """Keep author CSS when a full HTML document is reduced to a body fragment."""
    return "\n".join(m.group(0) for m in _STYLE_RE.finditer(doc))


def normalize_page_size(width=None, height=None):
    """800x480 unless a touch push explicitly asks for a larger page."""
    if width is None and height is None:
        return WIDTH, HEIGHT
    if width is None:
        width = WIDTH
    if height is None:
        height = HEIGHT
    if isinstance(width, bool) or isinstance(height, bool) or not isinstance(width, int) or not isinstance(height, int):
        raise ValueError("width and height must be integers.")
    if width % 8 or height % 8:
        raise ValueError("width and height must be multiples of 8.")
    if width < WIDTH or width > PAGE_MAX_W or height < HEIGHT or height > PAGE_MAX_H:
        raise ValueError("width must be 800 to 1600 and height 480 to 2880.")
    if width * height > PAGE_PIXELS:
        raise ValueError("Page is too large. Stay within 800 by 2880 pixels.")
    return width, height


def wrap_page(html=None, svg=None, width=WIDTH, height=HEIGHT):
    has_html = isinstance(html, str) and html.strip()
    has_svg = isinstance(svg, str) and svg.strip()
    if has_html and has_svg:
        raise ValueError("Send either an HTML Artifact or an SVG Artifact.")
    if has_html:
        body = _size_ok(html.strip(), "html")
        extra_styles = ""
        # Always wrap so the CSP shell owns the page. Full documents are treated as a body fragment.
        if body.lower().startswith("<!doctype") or body.lower().startswith("<html"):
            # Head <style> must travel with the body — otherwise Playwright paints
            # an unstyled left-stacked text dump inside the 800x480 clip.
            extra_styles = _extract_styles(body)
            lower = body.lower()
            start = lower.find("<body")
            if start >= 0:
                start = lower.find(">", start) + 1
                end = lower.rfind("</body>")
                if start > 0 and end > start:
                    body = body[start:end]
            # Author CSS often layouts on `body`; #root would otherwise trap children.
            if extra_styles:
                extra_styles += "\n<style>#root{display:contents}</style>"
        return SHELL.format(
            csp=CSP, width=width, height=height, body=body, extra_styles=extra_styles
        )
    if has_svg:
        body = _size_ok(svg.strip(), "svg")
        if not body.lower().startswith("<svg"):
            body = f'<svg xmlns="http://www.w3.org/2000/svg" width="{width}" height="{height}">{body}</svg>'
        return SHELL.format(
            csp=CSP, width=width, height=height, body=body, extra_styles=""
        )
    raise ValueError("Pass the Claude Artifact as html or svg.")


def _paeth(a, b, c):
    p = a + b - c
    pa = abs(p - a)
    pb = abs(p - b)
    pc = abs(p - c)
    if pa <= pb and pa <= pc:
        return a
    if pb <= pc:
        return b
    return c


def _unfilter(raw, width, height, channels):
    stride = width * channels
    expected = (stride + 1) * height
    if len(raw) < expected:
        raise ValueError("Artifact PNG pixels do not match the page size.")
    out = bytearray(stride * height)
    prev = bytearray(stride)
    offset = 0
    for y in range(height):
        filter_type = raw[offset]
        offset += 1
        row = bytearray(raw[offset : offset + stride])
        offset += stride
        if filter_type == 0:
            pass
        elif filter_type == 1:
            for i in range(stride):
                left = row[i - channels] if i >= channels else 0
                row[i] = (row[i] + left) & 255
        elif filter_type == 2:
            for i in range(stride):
                row[i] = (row[i] + prev[i]) & 255
        elif filter_type == 3:
            for i in range(stride):
                left = row[i - channels] if i >= channels else 0
                row[i] = (row[i] + ((left + prev[i]) // 2)) & 255
        elif filter_type == 4:
            for i in range(stride):
                left = row[i - channels] if i >= channels else 0
                up = prev[i]
                up_left = prev[i - channels] if i >= channels else 0
                row[i] = (row[i] + _paeth(left, up, up_left)) & 255
        else:
            raise ValueError(f"Unsupported PNG filter {filter_type}.")
        out[y * stride : (y + 1) * stride] = row
        prev = row
    return out


def png_to_frame(png_bytes):
    if not isinstance(png_bytes, (bytes, bytearray)):
        raise ValueError("Artifact render was not a PNG.")
    if len(png_bytes) > MAX_PNG_BYTES:
        raise ValueError("Artifact render is too large.")
    if not png_bytes.startswith(b"\x89PNG\r\n\x1a\n"):
        raise ValueError("Artifact render was not a PNG.")
    offset = 8
    width = height = None
    bit_depth = color_type = None
    idat = bytearray()
    while offset + 8 <= len(png_bytes):
        length = struct.unpack(">I", png_bytes[offset : offset + 4])[0]
        if length > MAX_PNG_BYTES or offset + 12 + length > len(png_bytes):
            raise ValueError("Artifact PNG is damaged.")
        tag = png_bytes[offset + 4 : offset + 8]
        data = png_bytes[offset + 8 : offset + 8 + length]
        offset += 12 + length
        if tag == b"IHDR":
            width, height, bit_depth, color_type, *_ = struct.unpack(">IIBBBBB", data)
        elif tag == b"IDAT":
            idat.extend(data)
            if len(idat) > MAX_PNG_BYTES:
                raise ValueError("Artifact render is too large.")
        elif tag == b"IEND":
            break
    if width != WIDTH or height != HEIGHT:
        raise ValueError(f"Artifact must render at {WIDTH}x{HEIGHT}, got {width}x{height}.")
    if bit_depth != 8 or color_type not in (0, 2, 6):
        raise ValueError("Artifact render must be 8-bit grayscale or RGB.")
    channels = {0: 1, 2: 3, 6: 4}[color_type]
    try:
        decoder = zlib.decompressobj()
        inflated = decoder.decompress(bytes(idat), WIDTH * HEIGHT * 4 + HEIGHT)
        if decoder.unconsumed_tail:
            raise ValueError("Artifact PNG is damaged.")
        pixels = _unfilter(inflated, width, height, channels)
    except zlib.error as exc:
        raise ValueError("Artifact PNG is damaged.") from exc
    frame = bytearray([0xFF]) * FRAME_BYTES
    for y in range(HEIGHT):
        base = y * WIDTH * channels
        for x in range(WIDTH):
            at = base + x * channels
            if channels == 1:
                gray = pixels[at]
            else:
                gray = (pixels[at] * 30 + pixels[at + 1] * 59 + pixels[at + 2] * 11) // 100
            if gray < THRESHOLD:
                frame[y * ROW_BYTES + (x >> 3)] &= ~(0x80 >> (x & 7))
    return bytes(frame)


def _browser_root() -> Path | None:
    """Resolve connector/browsers under the install root (not a pinned revision)."""
    env_root = os.environ.get("FENNSILL_ROOT")
    candidates = []
    if env_root:
        candidates.append(Path(env_root) / "connector" / "browsers")
    candidates.append(Path(__file__).resolve().parents[1] / "connector" / "browsers")
    local = os.environ.get("LOCALAPPDATA")
    if local:
        candidates.append(Path(local) / "FennsillApp" / "connector" / "browsers")
    for path in candidates:
        if path.is_dir():
            return path
    return None


def _find_browser_exe(browsers: Path) -> Path | None:
    """Prefer headless shell, else full chrome.exe (any Playwright revision)."""
    for name in ("chrome-headless-shell.exe", "chrome.exe"):
        matches = sorted(browsers.rglob(name))
        if matches:
            return matches[0]
    return None


def _install_browsers(browsers: Path) -> None:
    """Download Chromium into the Fennsill browsers folder (no manual PowerShell)."""
    import subprocess
    import sys

    browsers.mkdir(parents=True, exist_ok=True)
    env = os.environ.copy()
    env["PLAYWRIGHT_BROWSERS_PATH"] = str(browsers)
    for browser in ("chromium", "chromium-headless-shell"):
        subprocess.run(
            [sys.executable, "-m", "playwright", "install", browser],
            env=env,
            check=False,
            timeout=900,
        )


def _allow_request(route):
    url = route.request.url
    if url.startswith("data:") or url.startswith("about:"):
        route.continue_()
        return
    route.abort()


def _shot_png(page_html, image_type="png", width=WIDTH, height=HEIGHT):
    try:
        from playwright.sync_api import sync_playwright
    except ImportError as exc:
        raise RuntimeError(
            "Install Playwright on this computer: pip install playwright && python -m playwright install chromium"
        ) from exc

    browsers = _browser_root()
    exe: Path | None = None
    if browsers:
        # Always prefer the Fennsill-bundled Chromium (ChatGPT MCP often
        # starts without PLAYWRIGHT_BROWSERS_PATH and then hangs/times out).
        os.environ["PLAYWRIGHT_BROWSERS_PATH"] = str(browsers)
        exe = _find_browser_exe(browsers)
        if exe is None:
            _install_browsers(browsers)
            exe = _find_browser_exe(browsers)
        if exe is None:
            raise RuntimeError(
                f"Fennsill Chromium missing under {browsers}. "
                "Run FennsillSetup.exe as Admin (needs internet)."
            )

    launch_kwargs = {
        "headless": True,
        "chromium_sandbox": True,
        "timeout": 15_000,
        "args": [
            "--disable-extensions",
            "--disable-translations",
            "--disable-sync",
            "--no-first-run",
            "--disable-background-networking",
            "--disable-client-side-phishing-detection",
            "--disable-component-update",
            "--disable-default-apps",
            "--disable-domain-reliability",
            "--disable-features=Translate,BackForwardCache",
            "--disable-hang-monitor",
            "--disable-popup-blocking",
            "--disable-prompt-on-repost",
            "--metrics-recording-only",
            "--safebrowsing-disable-auto-update",
        ],
    }
    if exe is not None:
        launch_kwargs["executable_path"] = str(exe)

    with sync_playwright() as playwright:
        browser = playwright.chromium.launch(**launch_kwargs)
        try:
            context = browser.new_context(
                viewport={"width": width, "height": height},
                device_scale_factor=1,
                java_script_enabled=False,
                bypass_csp=False,
                accept_downloads=False,
                offline=True,
                service_workers="block",
                permissions=[],
            )
            page = context.new_page()
            page.set_default_timeout(RENDER_TIMEOUT_MS)
            page.set_default_navigation_timeout(NAV_TIMEOUT_MS)
            page.route("**/*", _allow_request)
            page.on("dialog", lambda dialog: dialog.dismiss())
            page.set_content(page_html, wait_until="domcontentloaded", timeout=NAV_TIMEOUT_MS)
            shot_kwargs = {"type": image_type, "full_page": False, "timeout": RENDER_TIMEOUT_MS}
            if image_type == "jpeg":
                shot_kwargs["quality"] = 80
            png = page.screenshot(**shot_kwargs)
            context.close()
            return png
        finally:
            browser.close()


def artifact_to_frame(html=None, svg=None, screenshot=_shot_png):
    page_html = wrap_page(html=html, svg=svg)
    return png_to_frame(screenshot(page_html))


def _baseline_jpeg(blob, width, height):
    """Baseline 4:4:4 JPEG at the requested page size, at most 512KB."""
    import io

    from PIL import Image

    image = Image.open(io.BytesIO(blob))
    if image.size != (width, height):
        raise ValueError(
            f"Color page rendered at {image.size[0]}x{image.size[1]}, expected {width}x{height}."
        )
    if image.mode != "RGB":
        image = image.convert("RGB")
    for quality in (85, 75, 65, 55):
        out = io.BytesIO()
        image.save(
            out,
            format="JPEG",
            quality=quality,
            subsampling=0,
            progressive=False,
            optimize=True,
        )
        data = out.getvalue()
        if data.startswith(b"\xff\xd8") and len(data) <= JPEG_FILE_MAX:
            return data
    raise ValueError("Color page JPEG is larger than 512KB.")


def artifact_to_jpeg(html=None, svg=None, width=None, height=None):
    """Color-panel page. The e-ink path keeps artifact_to_frame."""
    page_w, page_h = normalize_page_size(width, height)
    page_html = wrap_page(html=html, svg=svg, width=page_w, height=page_h)
    blob = _shot_png(page_html, image_type="jpeg", width=page_w, height=page_h)
    if not blob or not blob.startswith(b"\xff\xd8"):
        raise ValueError("Color page did not render to a JPEG.")
    return _baseline_jpeg(blob, page_w, page_h)


def write_preview(frame, path):
    from render import write_png

    write_png(frame, path)


if __name__ == "__main__":
    sample = """
    <div style="font-family:sans-serif;padding:24px">
      <h1 style="margin:0 0 16px">Today</h1>
      <p style="font-size:28px;margin:8px 0">Dentist at 3</p>
      <p style="font-size:28px;margin:8px 0">Buy milk</p>
    </div>
    """
    frame = artifact_to_frame(html=sample)
    out = Path(__file__).with_name("artifact_preview.png")
    write_preview(frame, out)
    print(out)
