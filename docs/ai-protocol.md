# Ask AI protocol

Ask AI sends what you are reading to a server you run, and shows the server's answer. The reader
holds no model, no API key of its own, and no prompt logic: the server decides what each action
does. An example server is in [examples/ai_route.py](examples/ai_route.py).

## Setup on the device

Open the device's web page (File Transfer), go to **Settings**, and fill in the **AI** card:

- **Server URL**: the base, for example `https://example.com/reader`. It must start with
  `http://` or `https://`. The reader calls `<base>/actions` and `<base>/run`. Changing it
  deletes the cached server actions.
- **Headers**: up to 8 name/value pairs (more are dropped) sent with every request to the base
  URL's origin (an API key, `CF-Access-Client-Id` and `CF-Access-Client-Secret` for Cloudflare
  Access, ...). They never go to another host. Values are write-only: the page shows
  "(unchanged)" for a saved value and never reads it back. They are stored obfuscated, not
  encrypted, in `/.crosspoint/ai.json` on the SD card, which the file manager and plugins cannot
  read or write.
- **Actions on this device**: optional actions with a name, a prompt and the context to send.
  They are listed first in the Ask AI menu, before the server's actions (see below).

The settings are also available as `GET`/`POST /api/ai` (see
[webserver-endpoints.md](webserver-endpoints.md)).

## Where Ask AI appears

- Reader menu → **Ask AI** (EPUB books).
- The selection bar → **Ask AI** (touch devices): the selected text goes as `selected_text`.
- Reader menu → **Ask AI about Selection** (any EPUB, meant for button devices): select with the
  buttons; **Done** sends the selection as `selected_text`.

## The action menu

The menu opens at once, without the network. It lists:

1. the actions written on the device's web page, then
2. the server's actions, from the cache `/.crosspoint/ai_actions.json`, then
3. **Refresh actions**, which fetches `GET <base>/actions` now.

The cache is filled in two ways:

- On the very first use, when there is no cache yet, the reader fetches `GET <base>/actions`
  before showing the menu (this one time only).
- Every `POST <base>/run` reply may carry an `actions` array. When it does, the reader replaces
  the cache with it. So a change on the server shows up in the menu one use later, with no extra
  wait.

### `GET <base>/actions`

```json
{
  "actions": [
    {"id": "explain", "name": "Explain", "context": ["selection", "page"]},
    {"id": "recap", "name": "Recap so far", "context": ["page", "previous_pages", "highlights", "toc"]}
  ]
}
```

| Field | Meaning |
|---|---|
| `id` | Sent back as `action`. Optional; defaults to `name`. |
| `name` | The menu label. Entries without a name are skipped. |
| `prompt` | Optional text sent back as `prompt`. Cut to 1 KB. |
| `context` | The context groups to send (below). Missing means `["selection", "page"]`; `[]` sends none. |

Other fields are ignored, so a server may add its own (the example server adds `title` and
`display` and keeps its prompts to itself).

At most 24 server actions are kept.

### How device actions combine with server actions

Both kinds are listed; nothing is merged or overridden. A device action is sent with
`action` = its name and `prompt` = the prompt typed on the web page, cut to 1 KB (1024 bytes of
UTF-8, about 340 CJK characters; the web page also stops at 1024 characters). The reader
does not fill in placeholders: a prompt like `Explain {selected_text} simply` reaches the server
as written, and the server substitutes what it wants from the request. The example server
replaces the placeholders listed in its `PLACEHOLDERS` (`{selected_text}`, `{title}`, ...) with
the matching request fields. When a request carries a non-empty `prompt`, the example server
uses it even if `action` matches one of its own ids, so a device action named like a server
action still runs its own prompt.

## `POST <base>/run`

The request body is JSON, `Content-Type: application/json`, plus the configured headers and a
`User-Agent` (some CDNs, such as Cloudflare, refuse requests without one).

```json
{
  "action": "explain",
  "prompt": "",
  "selected_text": "which",
  "page_text": "Every book is a journey, but this one ...",
  "highlights": ["..."],
  "vocab": ["猫 (ねこ)", "..."],
  "previous_pages": ["text of the page before", "the one before that"],
  "truncated": ["previous_pages"],
  "book": {
    "title": "The Wisdom of Insecurity", "author": "Alan W. Watts", "lang": "en-US",
    "publisher": "Knopf Doubleday Publishing Group", "file": "/Books/wisdom.epub",
    "chapter": "Introduction", "chapter_index": 7, "page": 17, "total_pages": 466, "progress": 0.036,
    "toc": ["Contents", "Introduction", "..."]
  },
  "reading": {
    "book_seconds": 0, "book_sessions": 0, "book_pages_turned": 0, "seconds_per_page": 0,
    "time_left_seconds": 0, "total_seconds": 45240, "total_pages_turned": 1300, "total_sessions": 42,
    "books_finished": 3
  },
  "device": {
    "time": "2026-12-06T22:32:08", "battery": 100, "ui_lang": "EN", "font": "Noto Serif",
    "font_size": 14, "firmware": "2.0.0"
  }
}
```

**Small fields always go:** `action`, `prompt`, `book` (without `toc`), `reading` and `device`.

- `book.page` / `book.total_pages` are book-wide when the reader knows the book's page count,
  otherwise counted over the chapters laid out so far, as in the reader menu header.
  `book.progress` is 0 to 1. `book.publisher` is the OPF's `dc:publisher`, or empty.
- `reading` is the reading statistics the Dashboard shows: this book, then all books.
- `device.time` is local time, or `null` when the clock was never set.

**Big fields** are sent only for the context groups the action asks for, and share a budget of
6144 bytes of text, filled in this order:

| Group | Field | Content |
|---|---|---|
| `selection` | `selected_text` | The selection, when Ask AI was opened on one. |
| `page` | `page_text` | The text of the page on screen. |
| `highlights` | `highlights` | Clippings saved in this book, newest first. |
| `vocab` | `vocab` | Words saved with sentence mining in the book's language, newest first, as `word (reading)`. |
| `previous_pages` | `previous_pages` | Earlier pages of the current chapter, nearest first, up to 12. |
| `toc` | `book.toc` | Chapter titles. |

When the budget runs out, a plain-text field is cut at a character boundary, and a list stops
before the first entry that does not fit (only a list's first entry is cut). Each cut field is
named in `truncated`, which is left out when nothing was cut. A requested group with nothing in
it is sent empty (`""` is left out, a list is `[]`).

## The reply

```json
{"title": "Explain", "text": "# What is going on\n\nThis page sets the **scene**.", "display": "panel"}
```

| Field | Meaning |
|---|---|
| `title` | Heading of the panel or the full screen. |
| `text` | The answer, in light markup (below). |
| `display` | `panel` (default), `fullscreen`, `toast` or `image`. |
| `url` | For `image`: the picture to show. |
| `actions` | Optional. Replaces the cached action list (same shape as `GET /actions`). |

The reply may be at most 8 KB; the reader stops reading a larger one and shows "The AI server
sent a reply the reader cannot read". A status other than 200 shows "The AI server did not answer
(code)", and its body is not read.

- **panel**: the floating panel over the page, the same as Translate and the dictionary. Long text
  is split into pages: Left / Right, the page buttons or a swipe.
- **fullscreen**: the whole screen, title on top, paged the same way.
- **toast**: a short popup over the page for 3 seconds (`text`, or `title` when `text` is
  empty), cut to one line. Any button closes it sooner.
- **image**: the reader downloads `url` and shows it full screen until Back. Send an
  uncompressed BMP (1, 2, 4, 8, 24 or 32 bit); it is drawn scaled to the screen, which is 480x800
  on the X4 (rotate it for landscape). A file that is not a BMP shows a blank screen until Back.
  A relative `url` is resolved against the base: `img.bmp` becomes `<base>/img.bmp`, `/img.bmp`
  keeps only the base's scheme and host. The configured headers go with the download only when
  the image is on the base URL's origin (same scheme, host and port).

### Light markup

| Write | Shows |
|---|---|
| a blank line | a new paragraph |
| `# Heading` (any number of `#`) | a bold line |
| `- item` | a bullet with a hanging indent |
| `**bold**` | bold |

A single line break inside a paragraph is a space, as in Markdown. Nothing else is interpreted.

## Network and memory

Ask AI uses the same Wi-Fi steps as Translate: it joins the last network you used, or opens the
Wi-Fi list. HTTPS is not verified against a certificate store (the TLS stack has none), the same as
Translate and KOReader sync. When the memory is too fragmented for TLS, the reader restarts once
on a clean heap with the request saved, and sends it then. Leaving Ask AI after using the network
restarts the reader into the same page, as Translate does.
