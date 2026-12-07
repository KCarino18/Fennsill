"""Shared MCP tool copy + schemas for local and cloud servers.

One source of truth for descriptions so Claude / GPT / Grok / Cursor / Gemini
see the same call patterns.
"""

from __future__ import annotations

CLOUD_INSTRUCTIONS = (
    "Fennsill pushes pages to the buyer's panel. Call list_panels and read model. "
    "FS-EK7 (and a missing model) is the black-and-white e-ink panel: 800x480, hold_sec, "
    "later pushes wait their turn. Ignore slot, width, and height. "
    "FS-CT7 is the color touch panel: at most 5 tabs. Pass slot as the command name: "
    "letters, digits, and hyphens only, at most 32 characters. "
    "The same command, including a scheduled run, reuses that slot and replaces the tab. "
    "A different command uses a different slot and adds a tab until 5 are full. "
    "If you omit slot, the title becomes the key, and a title that changes on each run "
    "adds another tab. "
    "hold_sec is ignored, and the buyer swipes. Leave width and height unset unless the "
    "user explicitly asks for a scrollable or larger page. Then set height above 480 "
    "(multiple of 8, at most 2880), leave width at 800 unless they asked to scroll "
    "sideways, and write the HTML or SVG at that same height so the page scrolls down. "
    "A long list is still one tab at 800x480 unless they asked for that. "
    "Workflow: (1) Call list_panels and copy device_id and model. "
    "(2) For graphs/charts from data points, call push_chart with title, labels, and values — "
    "do not hand-write HTML for simple charts. On FS-CT7 pass slot (the command name) and "
    "explanations[] aligned with labels. "
    "(3) For custom dashboards/layouts, call push_artifact with self-contained html (or svg). "
    "Default is one 800x480 tab. "
    "(4) Only tell the user the screen updated when delivered=true. "
    "If delivered=false, report the error or call get_push_status with job_id. "
    "Offline at enqueue time is OK — the local Agent still delivers over USB. "
    "Never create a web Artifact preview as a substitute. Never send Wi-Fi credentials."
)

LOCAL_INSTRUCTIONS = (
    "Fennsill pushes pages to the USB panel. Call list_panels and read model. "
    "FS-EK7 is black-and-white e-ink with hold_sec. Ignore slot, width, and height. "
    "FS-CT7 is the color touch panel: at most 5 tabs. Pass slot as the command name: "
    "letters, digits, and hyphens only, at most 32 characters. "
    "The same command, including a scheduled run, reuses that slot and replaces the tab. "
    "A different command uses a different slot and adds a tab until 5 are full. "
    "If you omit slot, the title becomes the key, and a title that changes on each run "
    "adds another tab. "
    "hold_sec is ignored, and the buyer swipes. Leave width and height unset unless the "
    "user explicitly asks for a scrollable or larger page. Then set height above 480 "
    "(multiple of 8, at most 2880), leave width at 800 unless they asked to scroll "
    "sideways, and write the HTML or SVG at that same height so the page scrolls down. "
    "A long list is still one tab at 800x480 unless they asked for that. "
    "Workflow: (1) Call list_panels. "
    "(2) For graphs/charts from data points, call push_chart with title, labels, and values — "
    "do not hand-write HTML for simple charts. On FS-CT7 pass slot (the command name). "
    "(3) For custom dashboards/layouts, call push_artifact with self-contained html (or svg). "
    "Default is one 800x480 tab. "
    "(4) Confirm delivery from the tool result (delivered or pushed). "
    "Never create a web Artifact preview as a substitute for pushing to the panel."
)

LIST_PANELS_CLOUD = (
    "Call this first. Lists panels linked to this MCP account. Each row has device_id and "
    "model. model FS-EK7 is black-and-white e-ink. model FS-CT7 is the color touch panel. "
    "A missing model is FS-EK7. Pass device_id to push tools and follow that row's model. "
    "If panels is empty, the buyer must link the panel on mcp.fennsill.com with the same "
    "account. If linked but never heartbeated, they must paste a device key into Fennsill "
    "Desk and keep the Agent service running."
)

LIST_PANELS_LOCAL = (
    "Call this first. Lists the Fennsill panel plugged in over USB and returns its model. "
    "FS-EK7 is black-and-white e-ink. FS-CT7 is the color touch panel."
)

PUSH_CHART = (
    "Push a chart from structured data. Read model from list_panels first. "
    "FS-EK7: 800x480 black/white, optional hold_sec (max 21600) before the next "
    "queued push. Ignore slot. FS-CT7: at most 5 tabs, one 800x480 screen. "
    "Pass slot as the command name: letters, digits, and hyphens only, at most 32 "
    "characters. The same command, including a scheduled run, "
    "reuses that slot and replaces the tab. A different command uses a different "
    "slot and adds a tab until 5 are full. If you omit slot, the title becomes the "
    "key, and a title that changes on each run adds another tab. Optional explanations[] "
    "is the same length as labels; a tap on a point shows the label, value, and note. "
    "hold_sec is ignored on FS-CT7. Do not promise a timed page change on a touch panel. "
    "Required: title, labels[], values[] (same length). "
    "Optional chart_type: auto|bar|line|hbar|table (default auto)."
)

PUSH_ARTIFACT = (
    "Push a custom page. Default is one 800x480 tab. Leave width and height unset unless "
    "the user explicitly asks for a scrollable or larger page. Then set height above 480 "
    "(multiple of 8, at most 2880), leave width at 800 unless they asked to scroll "
    "sideways, and write the HTML or SVG at that same height so the page scrolls down. "
    "A long list is still one tab at 800x480 unless they asked for that. Width is 800 to "
    "1600, height is 480 to 2880, both multiples of 8, and width times height stays within "
    "800 by 2880. FS-EK7 renders it black and white, honors hold_sec, ignores width "
    "and height, and always fits one screen. FS-CT7 renders it in color as one tab "
    "and ignores hold_sec. Pass slot as the command name: letters, digits, and hyphens "
    "only, at most 32 characters. The same command, including "
    "a scheduled run, reuses that slot and replaces the tab. A different command uses "
    "a different slot and adds a tab until 5 are full. If you omit slot, the title "
    "becomes the key, and a title that changes on each run adds another tab. "
    "A live feed is keyed by its kind, and "
    "each refresh replaces that tab and stays one screen. "
    "Point callouts are for push_chart, not this tool. "
    "Use only for custom dashboards/layouts — for simple graphs from data points, "
    "prefer push_chart. No external URLs; inline CSS only. "
    "Prefer html over svg for dashboards. Optional hold_sec on FS-EK7 only "
    "(max 21600). Only report success when delivered=true (cloud) or the tool confirms "
    "the panel refresh. If status is queued/claimed, it is waiting in the panel queue."
)

GET_PUSH_STATUS = (
    "Check whether a push reached the panel. Call after delivered=false or when you need "
    "to re-check. Pass job_id from the last push, or pass device_id alone to see recent jobs."
)

START_LIVE = (
    "Start a recurring live feed on the panel (keeps updating without the user pasting). "
    "Use for ongoing feeds like NFL scores — not for one-shot charts (use push_chart). "
    "kind must be nfl_scores. Each refresh replaces that feed's tab and stays one screen. "
    "Default interval_sec is 300."
)

STOP_LIVE = (
    "Stop a live feed previously started with start_live_update. "
    "Omit kind to stop all live feeds on that panel."
)

SET_WIFI = "Send home Wi-Fi name and password to the panel over USB (local only)."

DEVICE_ID_PROP = {
    "type": "string",
    "pattern": "^FS[0-9A-F]{12}$",
    "description": "Panel id from list_panels (example: FSA1B2C3D4E5F6).",
}

CHART_INPUT_PROPERTIES = {
    "title": {
        "type": "string",
        "maxLength": 80,
        "description": "Chart headline shown on the panel.",
    },
    "labels": {
        "type": "array",
        "minItems": 1,
        "maxItems": 24,
        "items": {"type": "string", "maxLength": 40},
        "description": "Category labels, same order/length as values.",
    },
    "values": {
        "type": "array",
        "minItems": 1,
        "maxItems": 24,
        "items": {"type": "number"},
        "description": "Numeric series, same order/length as labels.",
    },
    "chart_type": {
        "type": "string",
        "enum": ["auto", "bar", "line", "hbar", "table"],
        "default": "auto",
        "description": "Layout. Use auto if unsure.",
    },
    "unit": {
        "type": "string",
        "maxLength": 16,
        "description": "Optional unit suffix (e.g. %, $, pts).",
    },
    "subtitle": {
        "type": "string",
        "maxLength": 120,
        "description": "Optional secondary line under the title.",
    },
    "hold_sec": {
        "type": "integer",
        "minimum": 0,
        "maximum": 21600,
        "description": "FS-EK7 only. Seconds to keep this page before the next queued push (default 0). Ignored on FS-CT7.",
    },
    "slot": {
        "type": "string",
        "maxLength": 32,
        "description": (
            "FS-CT7 command name. Letters, digits, and hyphens only, at most 32 characters. "
            "The same command, including a scheduled run, reuses this slot and replaces "
            "that tab. A different command uses a different slot and adds a tab until 5 "
            "are full. If you omit it, the title becomes the key, and a title that "
            "changes on each run adds another tab. Ignored on FS-EK7."
        ),
    },
    "explanations": {
        "type": "array",
        "maxItems": 24,
        "items": {"type": "string", "maxLength": 96},
        "description": "FS-CT7 notes, same length and order as labels. Empty string means no note.",
    },
}


def local_tools_catalog() -> dict:
    """Frozen local stdio catalog (includes set_wifi; no cloud-only tools)."""
    return {
        "version": "1.4.0",
        "note": "Frozen tools. The buyer talks to their AI. The AI calls these tools.",
        "tools": [
            {
                "name": "list_panels",
                "description": LIST_PANELS_LOCAL,
                "inputSchema": {
                    "type": "object",
                    "properties": {},
                    "additionalProperties": False,
                },
            },
            {
                "name": "push_chart",
                "description": PUSH_CHART + " On local USB, device_id is optional.",
                "inputSchema": {
                    "type": "object",
                    "properties": {
                        **CHART_INPUT_PROPERTIES,
                    },
                    "required": ["title", "labels", "values"],
                    "additionalProperties": False,
                },
            },
            {
                "name": "push_artifact",
                "description": PUSH_ARTIFACT,
                "inputSchema": {
                    "type": "object",
                    "properties": {
                        "html": {
                            "type": "string",
                            "maxLength": 512000,
                            "description": (
                                "Self-contained HTML, inline CSS, no external URLs. "
                                "FS-EK7 is black and white and one 800x480 screen. "
                                "FS-CT7 is color, and the canvas matches the size you request. "
                                "Default canvas is 800x480. Set the canvas height above 480 "
                                "only when the user asked for a scrollable or larger page."
                            ),
                        },
                        "svg": {
                            "type": "string",
                            "maxLength": 512000,
                            "description": (
                                "Self-contained SVG, no external URLs. Same canvas rules as html. "
                                "FS-EK7 is black and white and one 800x480 screen. "
                                "FS-CT7 is color, and the canvas matches the size you request."
                            ),
                        },
                        "hold_sec": {
                            "type": "integer",
                            "minimum": 0,
                            "maximum": 21600,
                            "description": (
                                "Seconds to keep this page on the panel before the next "
                                "queued push (default 0). Ignored on FS-CT7."
                            ),
                        },
                        "width": {
                            "type": "integer",
                            "minimum": 800,
                            "maximum": 1600,
                            "description": (
                                "FS-CT7 page width. Omit it unless the user asked to scroll "
                                "sideways. Default 800. Multiple of 8, at most 1600. "
                                "Ignored on FS-EK7."
                            ),
                        },
                        "height": {
                            "type": "integer",
                            "minimum": 480,
                            "maximum": 2880,
                            "description": (
                                "FS-CT7 page height. Omit it unless the user explicitly asked "
                                "for a scrollable or larger page. Then set it above 480, a "
                                "multiple of 8, at most 2880, and write the HTML or SVG at "
                                "that same height. Ignored on FS-EK7."
                            ),
                        },
                        "slot": {
                            "type": "string",
                            "maxLength": 32,
                            "description": CHART_INPUT_PROPERTIES["slot"]["description"],
                        },
                        "title": {
                            "type": "string",
                            "maxLength": 80,
                            "description": (
                                "Page title shown on the panel. On FS-CT7 the tab key is "
                                "slot, not this title."
                            ),
                        },
                    },
                    "additionalProperties": False,
                },
            },
            {
                "name": "start_live_update",
                "description": START_LIVE,
                "inputSchema": {
                    "type": "object",
                    "properties": {
                        "kind": {
                            "type": "string",
                            "enum": ["nfl_scores"],
                            "description": "Which live feed to run.",
                        },
                        "interval_sec": {
                            "type": "integer",
                            "minimum": 60,
                            "maximum": 3600,
                            "description": "Seconds between refreshes (default 300).",
                        },
                        "title": {"type": "string", "maxLength": 80},
                    },
                    "required": ["kind"],
                    "additionalProperties": False,
                },
            },
            {
                "name": "stop_live_update",
                "description": STOP_LIVE,
                "inputSchema": {
                    "type": "object",
                    "properties": {
                        "kind": {
                            "type": "string",
                            "enum": ["nfl_scores"],
                            "description": "Feed to stop. Omit to stop all.",
                        }
                    },
                    "additionalProperties": False,
                },
            },
            {
                "name": "set_wifi",
                "description": SET_WIFI,
                "inputSchema": {
                    "type": "object",
                    "properties": {
                        "ssid": {
                            "type": "string",
                            "maxLength": 32,
                            "description": "Wi-Fi network name.",
                        },
                        "password": {
                            "type": "string",
                            "maxLength": 63,
                            "description": "Wi-Fi password.",
                        },
                    },
                    "required": ["ssid", "password"],
                    "additionalProperties": False,
                },
            },
        ],
    }
