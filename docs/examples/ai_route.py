"""Example Ask AI server for Matcha Reader (see docs/ai-protocol.md).

A FastMCP server that also serves the two plain HTTP routes the reader calls:

    GET  <base>/actions   the action menu
    POST <base>/run       one action; the reply says how to show the answer

Run it with:

    pip install fastmcp
    API_KEY=change-me python ai_route.py

and set the device's AI Server URL to http://<this host>:8000/reader with one header,
X-Api-Key: change-me.

call_llm() is a placeholder. Put your model call there.
"""

import os

from fastmcp import FastMCP
from starlette.requests import Request
from starlette.responses import JSONResponse

API_KEY = os.environ.get("API_KEY", "")
BASE = "/reader"

mcp = FastMCP("matcha-reader-ai")

# The menu. "context" picks the big fields the reader sends; see the protocol doc.
ACTIONS = [
    {"id": "explain", "name": "Explain this", "context": ["selection", "page"],
     "prompt": "Explain {selected_text} in the context of this page:\n\n{page_text}"},
    {"id": "summary", "name": "Summarise so far", "context": ["page", "previous_pages", "toc"]},
    {"id": "words", "name": "Quiz my words", "context": ["vocab"]},
    {"id": "time", "name": "Time left", "context": []},
]


def call_llm(prompt: str) -> str:
    """Placeholder: replace with a call to your model. Return Markdown-light text."""
    return f"# Placeholder answer\n\nThe model would answer this prompt:\n\n{prompt[:600]}"


def authorised(request: Request) -> bool:
    return not API_KEY or request.headers.get("x-api-key") == API_KEY


class _Blank(dict):
    """format_map() mapping that leaves unknown {names} empty instead of failing."""

    def __missing__(self, key):
        return ""


def fill(template: str, req: dict) -> str:
    fields = _Blank(req)
    fields.update({f"book_{k}": v for k, v in req.get("book", {}).items()})
    for key in ("highlights", "vocab", "previous_pages"):
        fields[key] = "\n".join(req.get(key, []))
    return template.format_map(fields)


@mcp.custom_route(f"{BASE}/actions", methods=["GET"])
async def actions(request: Request) -> JSONResponse:
    if not authorised(request):
        return JSONResponse({"error": "unauthorised"}, status_code=401)
    return JSONResponse({"actions": ACTIONS})


@mcp.custom_route(f"{BASE}/run", methods=["POST"])
async def run(request: Request) -> JSONResponse:
    if not authorised(request):
        return JSONResponse({"error": "unauthorised"}, status_code=401)
    req = await request.json()
    action = req.get("action", "")
    book = req.get("book", {})

    if action == "time":
        minutes = req.get("reading", {}).get("time_left_seconds", 0) // 60
        reply = {"title": "Time left", "display": "toast",
                 "text": f"About {minutes} min left in this book" if minutes else "Not enough reading yet"}
    elif action == "summary":
        prompt = (f"Summarise '{book.get('title')}' up to chapter '{book.get('chapter')}'.\n\n"
                  + "\n\n".join(reversed(req.get("previous_pages", []))) + "\n\n" + req.get("page_text", ""))
        reply = {"title": "Summary", "display": "fullscreen", "text": call_llm(prompt)}
    else:
        # Server actions carry their prompt here; a device action brings its own in "prompt".
        template = next((a.get("prompt", "") for a in ACTIONS if a["id"] == action), "") or req.get("prompt", "")
        prompt = fill(template, req) if template else req.get("page_text", "")
        reply = {"title": book.get("title", "Ask AI"), "display": "panel", "text": call_llm(prompt)}

    # Every reply refreshes the device's cached menu, so edits to ACTIONS show one use later.
    reply["actions"] = ACTIONS
    return JSONResponse(reply)


if __name__ == "__main__":
    mcp.run(transport="http", host="0.0.0.0", port=8000)
