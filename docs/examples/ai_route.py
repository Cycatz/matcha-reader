"""Example Ask AI server for Matcha Reader (see docs/ai-protocol.md).

A FastMCP server that also serves the two plain HTTP routes the reader calls:

    GET  <base>/actions   the action menu
    POST <base>/run       one action; the reply says how to show the answer

Run it with:

    pip install fastmcp
    API_KEY=change-me python ai_route.py

and set the device's AI Server URL to http://<this host>:8000/reader with one header,
X-Api-Key: change-me. The server refuses to start without API_KEY.

The device sends the key in a header, so use HTTPS (for example behind a reverse proxy or a
tunnel) or keep the server on your LAN.

call_llm() is a placeholder. Put your model call there.
"""

import os
import sys

from fastmcp import FastMCP
from starlette.requests import Request
from starlette.responses import JSONResponse

API_KEY = os.environ.get("API_KEY", "")
if not API_KEY:
    sys.exit("Set API_KEY: without it anyone who can reach this server can use your model.")
BASE = "/reader"

mcp = FastMCP("matcha-reader-ai")

# The system prompt for every action. It may use the same {placeholders} as the prompts.
# The Chinese rule in the first bullet is an example: edit it for the variety you read.
SYSTEM = (
    "You are a reading companion on a small black-and-white e-ink screen.\n"
    "\n"
    "Rules for every answer:\n"
    "- Answer in the language of the book. If the book is Chinese, write Traditional Chinese with Taiwan usage (台灣用語), not Simplified Chinese and not mainland terms.\n"
    "- Be short: the screen shows about 120 English words or 200 Chinese characters per page. Stay under the limit given in the task.\n"
    "- No preamble, no restating the question, no closing offer. Start with the answer.\n"
    "- Formatting: only blank lines between paragraphs, '# ' for one heading, '- ' for bullets, and **bold** for at most a few key words. No tables, no code, no links, no emoji.\n"
    "- Use only the text you were given and general knowledge. Never reveal what happens later in the book. If you know this book, still say nothing beyond the reader's current position ({progress}% through, chapter '{chapter}').\n"
    "- If the selection or page is missing or too short to answer, say so in one sentence."
)

# The menu. "send" is the context groups the reader sends (the protocol's "context");
# "display" is how the reader shows the answer. Prompts stay on the server.
ACTIONS = [
    {
        "id": "explain", "title": "Explain", "display": "panel",
        "send": ["selection", "page"],
        "prompt": (
            "Book: '{title}' by {author}.\n"
            "The reader selected this passage:\n"
            "\n"
            "{selected_text}\n"
            "\n"
            "The page around it:\n"
            "\n"
            "{page_text}\n"
            "\n"
            "Explain what the selected passage means here: the plain meaning first, then anything a reader could miss (an allusion, irony, an idiom, a shift in tone, why it matters to the argument or story). Under 100 words."
        ),
    },
    {
        "id": "word", "title": "Word or phrase", "display": "panel",
        "send": ["selection", "page"],
        "prompt": (
            "Book language: {lang}.\n"
            "Word or phrase: {selected_text}\n"
            "Sentence context:\n"
            "\n"
            "{page_text}\n"
            "\n"
            "Give:\n"
            "- its meaning in THIS sentence (not every sense)\n"
            "- for Chinese: pronunciation in 注音 and pinyin; for Japanese: kana reading; for English: a short IPA\n"
            "- the nuance or register (formal, literary, slang, old-fashioned)\n"
            "- one short natural example sentence of your own\n"
            "Under 80 words."
        ),
    },
    {
        "id": "recap", "title": "Recap so far", "display": "fullscreen",
        "send": ["page", "previous_pages", "highlights", "toc"],
        "prompt": (
            "Book: '{title}' by {author}, chapter '{chapter}', {progress}% read.\n"
            "Recent pages (nearest first):\n"
            "\n"
            "{previous_pages}\n"
            "\n"
            "Current page:\n"
            "\n"
            "{page_text}\n"
            "\n"
            "The reader's highlights:\n"
            "\n"
            "{highlights}\n"
            "\n"
            "Help the reader pick the book back up after a break. Write:\n"
            "# Where you are\n"
            "Two or three sentences.\n"
            "# Key points so far\n"
            "3 to 5 bullets (for fiction: people and events; for non-fiction: the claims and the evidence).\n"
            "# Keep in mind\n"
            "One open question or thread to watch, with no spoilers.\n"
            "Under 200 words."
        ),
    },
    {
        "id": "who", "title": "Who or what is this?", "display": "panel",
        "send": ["selection", "page", "previous_pages"],
        "prompt": (
            "Book: '{title}' by {author}, {progress}% read.\n"
            "The reader selected a name or term: {selected_text}\n"
            "What they have read near it:\n"
            "\n"
            "{previous_pages}\n"
            "\n"
            "{page_text}\n"
            "\n"
            "Say who or what this is, using only what the book has shown up to this point (for a real person, place or event, you may add brief general background). No spoilers. Under 80 words."
        ),
    },
    {
        "id": "translate", "title": "Translate", "display": "panel",
        "send": ["selection", "page"],
        "prompt": (
            "Translate this passage. If it is Chinese or Japanese, translate into natural English. Otherwise translate into Traditional Chinese with Taiwan usage. Keep the tone and register. Then add at most two short notes on anything that does not carry over (a pun, an idiom, a cultural reference).\n"
            "\n"
            "Passage:\n"
            "\n"
            "{selected_text}\n"
            "\n"
            "Context (do not translate):\n"
            "\n"
            "{page_text}"
        ),
    },
    {
        "id": "think", "title": "Think about it", "display": "panel",
        "send": ["page", "highlights"],
        "prompt": (
            "Book: '{title}' by {author}, chapter '{chapter}'.\n"
            "Current page:\n"
            "\n"
            "{page_text}\n"
            "\n"
            "The reader's highlights:\n"
            "\n"
            "{highlights}\n"
            "\n"
            "Ask the reader two sharp questions about this page that a good book club would ask: one about what the author is doing, one that connects it to the reader's own life or the world. Then, in one sentence, name the strongest objection a careful reader might raise. Under 90 words."
        ),
    },
    {
        "id": "save", "title": "Save to notes", "display": "toast",
        "send": ["selection"],
        "prompt": (
            "Write a one-line note (under 25 words) that captures why this passage from '{title}' is worth remembering:\n"
            "\n"
            "{selected_text}"
        ),
    },
]

PLACEHOLDERS = ("title", "author", "lang", "chapter", "progress", "selected_text", "page_text",
                "previous_pages", "highlights", "toc")


def call_llm(system: str, prompt: str) -> str:
    """Placeholder: replace with a call to your model. Return Markdown-light text."""
    return f"# Placeholder answer\n\nThe model would answer this prompt:\n\n{prompt[:600]}"


def authorised(request: Request) -> bool:
    return request.headers.get("x-api-key") == API_KEY


def fields(req: dict) -> dict:
    """The placeholder values from a /run request. Missing fields become empty."""
    book = req.get("book", {})
    progress = book.get("progress")
    values = {
        "title": book.get("title", ""),
        "author": book.get("author", ""),
        "lang": book.get("lang", ""),
        "chapter": book.get("chapter", ""),
        "progress": round(progress * 100) if isinstance(progress, (int, float)) else "",
        "selected_text": req.get("selected_text", ""),
        "page_text": req.get("page_text", ""),
        "previous_pages": "\n\n".join(req.get("previous_pages", [])),
        "highlights": "\n".join(f"- {h}" for h in req.get("highlights", [])),
        "toc": "\n".join(book.get("toc", [])),
    }
    return {k: values.get(k, "") for k in PLACEHOLDERS}


def fill(template: str, values: dict) -> str:
    for key, value in values.items():
        template = template.replace("{" + key + "}", str(value))
    return template


def menu() -> list:
    return [{"id": a["id"], "name": a["title"], "title": a["title"], "display": a["display"], "context": a["send"]}
            for a in ACTIONS]


@mcp.custom_route(f"{BASE}/actions", methods=["GET"])
async def actions(request: Request) -> JSONResponse:
    if not authorised(request):
        return JSONResponse({"error": "unauthorised"}, status_code=401)
    return JSONResponse({"actions": menu()})


@mcp.custom_route(f"{BASE}/run", methods=["POST"])
async def run(request: Request) -> JSONResponse:
    if not authorised(request):
        return JSONResponse({"error": "unauthorised"}, status_code=401)
    req = await request.json()
    values = fields(req)
    action = next((a for a in ACTIONS if a["id"] == req.get("action")), None)
    if action:
        title, display, template = action["title"], action["display"], action["prompt"]
    else:
        title, display, template = req.get("action") or "Ask AI", "panel", ""
    # A device action's prompt arrives in "prompt" as typed on the web page (cut to 1 KB). It wins even
    # when the device action has the same name as one of ACTIONS.
    if req.get("prompt"):
        template = req["prompt"]
    prompt = fill(template, values) if template else values["page_text"]
    reply = {"title": title, "display": display, "text": call_llm(fill(SYSTEM, values), prompt)}
    # Every reply refreshes the device's cached menu, so edits to ACTIONS show one use later.
    reply["actions"] = menu()
    return JSONResponse(reply)


if __name__ == "__main__":
    mcp.run(transport="http", host="0.0.0.0", port=8000)
