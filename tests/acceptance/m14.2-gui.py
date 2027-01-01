#!/usr/bin/env python3
"""Drives and checks the window for tests/acceptance/m14.2.sh, as `run` steps.

A failed check prints "m14.2-gui: FAIL ..." and adds the line to FIXTURE/failures. The
run goes on, so one run lists everything that is wrong. m14.2.sh fails when that file
is not empty.

  ref NAME PAGE      types PAGE into the page entry and keeps how the PDF then looks
  shows NAME         the PDF pane, the zoom and the page entry look exactly as in ref NAME
  prompt WORD ...    sends the prompt. Waits for the end of the reply (SLOW: for its start).
  links N            N links are in the chat view
  click K NAME       a click on link K, counted from the top, shows NAME. The chat view
                     does not change, and no browser opens.
  hold K NAME        the same with the button held for 0.4 s
  dead K [K ...]     a click on each of these links changes no pixel of the PDF pane
                     (without its scroll bars), the toolbar and the chat view, and opens
                     nothing
  web K URL          a click on link K opens URL in the browser, and changes no pixel
  pdf-keys NAME      PgDn moves the PDF away from NAME and does not scroll the chat: the
                     PDF has the focus
  no-pdf-keys        PgDn does not move the PDF
  top                scrolls the chat view to its top
  streaming          the SLOW reply still runs: 5 more lines come
  finish             lets SLOW end. It must end with `result` and no `interrupt`.
  saved PAGE         project.json gets this 1-based page as the last page of paper.pdf

How it sees links: wxHtmlWindow draws a link in blue (0,0,238) with an underline, and
nothing else in the chat view has that colour. So a link is a blue line of 10 px or more.
A link that wraps would count twice, so the fake's links are short.

How it knows the page: ref goes there with the page entry, which ends in the same
PdfView::goToPage and the same focus, so a jump has to give the same pixels, at the same
zoom. That also proves that the jump lands at the top of the page.

Geometry at the default 1400x900 window, as in m10.3.steps and m5.2.steps.
"""

import json
import pathlib
import subprocess
import sys
import time

FIX = pathlib.Path("/tmp/agentic-reader-m14.2")
LOG = FIX / "fake.log"
BROWSER = FIX / "browser.log"
TIMEOUT = 10

BAR = (0, 30, 480, 37)       # zoom, page entry and total, layout toggle
PDF = (226, 70, 734, 786)    # without its scroll bars, which GTK fades out after a jump
CHAT = (988, 108, 390, 620)  # inside the message view, without its scroll bar
PAGE_ENTRY = (320, 48)
INPUT = (1180, 800)
BLUE = b"\x00\x00\xee"

problems = 0


def fail(why):
    global problems
    problems += 1
    line = f"m14.2-gui: FAIL {' '.join(sys.argv[1:])}: {why}"
    print(line, file=sys.stderr)
    with open(FIX / "failures", "a", encoding="utf-8") as f:
        f.write(line + "\n")


def xdo(*args):
    subprocess.run(["xdotool", *map(str, args)], check=True)


def crop(raw, width, box):
    x, y, w, h = box
    return b"".join(raw[3 * (width * r + x):3 * (width * r + x + w)] for r in range(y, y + h))


def look(*boxes):
    """The RGB pixels of each box, all from one capture."""
    raw = subprocess.run(["import", "-window", "root", "-crop", "1400x900+0+0", "-depth", "8",
                          "rgb:-"], stdout=subprocess.PIPE, check=True).stdout
    assert len(raw) == 1400 * 900 * 3
    return [crop(raw, 1400, box) for box in boxes]


def steady(*boxes, quiet=0.6):
    """look(), once nothing changed for `quiet` seconds."""
    end = time.monotonic() + TIMEOUT
    last, since = look(*boxes), time.monotonic()
    while time.monotonic() < end:
        time.sleep(0.1)
        now = look(*boxes)
        if now != last:
            last, since = now, time.monotonic()
        elif time.monotonic() - since >= quiet:
            return now
    fail("the window does not come to rest")
    return last


def events():
    if not LOG.exists():
        return []
    return [json.loads(line) for line in LOG.read_text("utf-8").split("\n")[:-1]]


def fakes(what):
    return [e for e in events() if e.get("fake") == what]


def until(done):
    end = time.monotonic() + TIMEOUT
    while time.monotonic() < end:
        if done():
            return True
        time.sleep(0.05)
    return False


def opened():
    return BROWSER.read_text("utf-8").split("\n")[:-1] if BROWSER.exists() else []


def find_links():
    """The (x, y) to click for each link, from the top."""
    x0, y0, w, h = CHAT
    chat = look(CHAT)[0]
    found = []
    above = []
    for r in range(h):
        row = chat[3 * w * r:3 * w * (r + 1)]
        runs, at = [], 0
        while (at := row.find(BLUE * 10, at)) >= 0:
            if at % 3:
                at += 1
                continue
            stop = at
            while row[stop:stop + 3] == BLUE:
                stop += 3
            if runs and at // 3 - runs[-1][1] <= 6:
                runs[-1][1] = stop // 3
            else:
                runs.append([at // 3, stop // 3])
            at = stop
        for a, b in runs:
            # An underline can be more than one pixel high.
            if not any(a < d and c < b for c, d in above):
                found.append((x0 + (a + b) // 2, y0 + r - 5))
        above = runs
    return found


def link(k):
    end = time.monotonic() + 2
    while True:
        found = find_links()
        if k < len(found):
            return found[k]
        if time.monotonic() > end:
            fail(f"there is no link {k}, only {len(found)}")
            return None
        time.sleep(0.1)


def press(at, hold=0.0):
    xdo("mousemove", *at)
    time.sleep(0.05)
    xdo("mousedown", 1)
    time.sleep(hold)
    xdo("mouseup", 1)


def ref_file(name):
    return FIX / f"ref-{name}.rgb"


def check_shows(name):
    want = ref_file(name).read_bytes()
    if until(lambda: b"".join(look(BAR, PDF)) == want):
        return
    now = b"".join(look(BAR, PDF))
    same = [f.stem[4:] for f in FIX.glob("ref-*.rgb") if f.read_bytes() == now]
    fail(f"the PDF pane and the toolbar are not as in {name}"
         + (f", but as in {same[0]}" if same else ""))


def cmd_ref(name, page):
    xdo("mousemove", *PAGE_ENTRY, "click", 1)
    xdo("key", "ctrl+a")
    xdo("type", "--delay", 20, page)
    xdo("key", "Return")
    # The page is on screen when it has its text.
    bar, pdf = steady(BAR, PDF, quiet=0.8)
    if min(pdf) > 100:
        fail("STEPS the page has no text")
    for other in FIX.glob("ref-*.rgb"):
        if other != ref_file(name) and other.read_bytes() == bar + pdf:
            fail(f"STEPS the page looks as in {other.stem[4:]}")
    ref_file(name).write_bytes(bar + pdf)


def cmd_prompt(*words):
    slow = words[0] == "SLOW"
    kind = "delta" if slow else "ended"
    old = len(fakes(kind))
    xdo("mousemove", *INPUT, "click", 1)
    xdo("type", "--delay", 15, " ".join(words))
    xdo("key", "Return")
    if not until(lambda: len(fakes(kind)) > old):
        fail("STEPS the fake got no prompt")
    if not slow:
        steady(CHAT)


def cmd_links(count):
    if not until(lambda: len(find_links()) == int(count)):
        fail(f"there are {len(find_links())} links")


def cmd_click(k, name, hold=0.0):
    at = link(int(k))
    if not at:
        return
    chat, web = look(CHAT), opened()
    press(at, hold)
    check_shows(name)
    if look(CHAT) != chat:
        fail("the chat view changed")
    if opened() != web:
        fail(f"a browser opened {opened()[len(web):]}")


def cmd_dead(*ks):
    for k in ks:
        at = link(int(k))
        if not at:
            continue
        before, web = look(BAR, PDF, CHAT), opened()
        press(at)
        time.sleep(0.3)
        for what, a, b in zip(("toolbar", "PDF pane", "chat view"), before, look(BAR, PDF, CHAT)):
            if a != b:
                fail(f"link {k} changed the {what}")
        if opened() != web:
            fail(f"link {k} opened {opened()[len(web):]}")


def cmd_web(k, url):
    at = link(int(k))
    if not at:
        return
    before, web = look(BAR, PDF, CHAT), opened()
    press(at)
    if not until(lambda: opened() != web) or opened() != web + [url]:
        fail(f"opened {opened()[len(web):]}")
    if look(BAR, PDF, CHAT) != before:
        fail("the window changed")


def cmd_pdf_keys(name):
    want = ref_file(name).read_bytes()
    bar, pdf, *chat = look(BAR, PDF, CHAT)
    if bar + pdf != want:
        fail(f"STEPS the PDF does not show {name}")
        return
    xdo("key", "Next")
    if not until(lambda: b"".join(look(BAR, PDF)) != want):
        fail("PgDn did not move the PDF")
    if look(CHAT) != chat:
        fail("PgDn scrolled the chat")


def cmd_no_pdf_keys():
    before = look(BAR, PDF)
    xdo("key", "Next")
    time.sleep(0.5)
    if look(BAR, PDF) != before:
        fail("PgDn moved the PDF")


def cmd_top():
    xdo("mousemove", CHAT[0] + 200, CHAT[1] + 300, "click", "--repeat", 40, "--delay", 10, 4)
    # A streaming reply grows below, so the view rests.
    steady(CHAT, quiet=0.4)


def cmd_streaming():
    old = len(fakes("delta"))
    if not until(lambda: len(fakes("delta")) >= old + 5) or fakes("ended")[-1:] == \
            [{"fake": "ended", "word": "SLOW", "how": "interrupted"}]:
        fail("the reply stopped")


def cmd_finish():
    (FIX / "finish").touch()
    if not until(lambda: any(e["word"] == "SLOW" for e in fakes("ended"))):
        fail("the reply did not end")
    how = [e["how"] for e in fakes("ended") if e["word"] == "SLOW"]
    if how != ["result"] or any(e.get("type") == "interrupt" for e in events()):
        fail(f"the reply ended with {how}, or the app sent an interrupt")
    # Not only sent: the app kept the whole reply.
    lines = [json.loads(line) for f in (FIX / "proj/.reader").rglob("*.jsonl")
             for line in f.read_text("utf-8").splitlines()]
    texts = [m["text"] for m in lines if m.get("role") == "assistant" and not m.get("incomplete")]
    n = len(fakes("delta"))
    if not any(t.startswith("Start with") and f"\nLine {n}.\n" in t and t.endswith("The end, p. 9.")
               for t in texts):
        fail("the saved reply is not whole")


def cmd_saved(page):
    def last():
        try:
            data = json.loads((FIX / "proj/.reader/project.json").read_text("utf-8"))
            return data["files"]["paper.pdf"]["last_page"] + 1
        except (OSError, ValueError, KeyError):
            return None
    if not until(lambda: last() == int(page)):
        fail(f"project.json has page {last()}")


COMMANDS = {
    "ref": cmd_ref, "shows": check_shows, "prompt": cmd_prompt, "links": cmd_links,
    "click": cmd_click, "hold": lambda k, name: cmd_click(k, name, 0.4), "dead": cmd_dead,
    "web": cmd_web, "pdf-keys": cmd_pdf_keys, "no-pdf-keys": cmd_no_pdf_keys, "top": cmd_top,
    "streaming": cmd_streaming, "finish": cmd_finish, "saved": cmd_saved,
}

if __name__ == "__main__":
    COMMANDS[sys.argv[1]](*sys.argv[2:])
    if not problems:
        print(f"m14.2-gui: ok {' '.join(sys.argv[1:])}", file=sys.stderr)
