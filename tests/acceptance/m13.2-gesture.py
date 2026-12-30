#!/usr/bin/env python3
"""Mouse and key gestures with their checks for tests/acceptance/m13.2.sh.

Runs on the Xvfb display as a `run` step. A gesture is one command because the steps of
shot.sh are 0.3 s apart, and "at once" has to be faster than the pages load.

usage: gesture drag KIND [THEN...]  select all of the open document: copy the word "Page"
                                    (so the clipboard holds a known old text), hold the
                                    button on that word, press End, wait until the last
                                    page shows, move to its last word, release. Then do
                                    each THEN at once:
                                      copy          Ctrl+C
                                      click-away    click on empty page space
                                      copy-word     double-click the last word, Ctrl+C
                                      chip-x        click the x on the context chip
                                      send:TEXT     type TEXT ("_" is a space) in the chat
                                                    input, Return
                                      ask:TEXT      Ctrl+Shift+A, then type TEXT, Return
                                      drop:PATH     drop the file or folder on the PDF
                                    KIND is long or slow (m13.2-make-pdf.py).
       gesture copied KIND          the clipboard must go from "Page" straight to the text
                                    of the whole selection. Any other text fails.
       gesture responsive           the window must have answered all through the last
                                    `drag slow copy` (see below). After `copied slow`.
       gesture keeps WORD           the clipboard must hold WORD, now and until long after
                                    the pages of the last drag are loaded. After
                                    `responsive`, which knows how long that takes.
       gesture prompt N KIND TEXT   the fake sidecar got N prompts, and the last one is
                                    TEXT with the whole text of KIND as its selection
                                    ("none": no selection).

How `responsive` proves that the window does not freeze: from before the button goes down
until the copy arrives, m13.2-x11 pings the window every 10 ms (_NET_WM_PING). GTK
answers from its event loop, so while the UI thread is busy there is no answer. The
longest wait for an answer must be under a quarter of LOAD, the time from the first
motion on the last page to the finished copy. A window that loads the pages itself is
silent for all of LOAD. Both numbers come from the same seconds on the same machine, so a
loaded machine stretches both and the check holds. slow.pdf makes LOAD many seconds; under
MIN_LOAD the check would mean little, so it fails instead.
"""

import importlib.util
import json
import os
import pathlib
import signal
import subprocess
import sys
import time

FIX = pathlib.Path("/tmp/agentic-reader-m13.2")
X11 = str(FIX / "m13.2-x11")
PINGS = FIX / "pings.txt"
STATE = FIX / "drag.json"
MIN_LOAD = 2.0
TIMEOUT = 180

# Window coordinates at 1400x900, fit width (119%). See m13.2.steps.
FIRST_WORD = (390, 174)  # "Page" of the heading, first page at the top
LAST_WORD = (697, 491)   # "dog." of line 25, last page at the bottom
AWAY = (600, 850)        # below the text of the last page
CHIP_X = (1380, 757)
INPUT = (1180, 800)

spec = importlib.util.spec_from_file_location(
    "make_pdf", pathlib.Path(__file__).with_name("m13.2-make-pdf.py"))
make_pdf = importlib.util.module_from_spec(spec)
spec.loader.exec_module(make_pdf)


def fail(why):
    sys.exit(f"gesture {' '.join(sys.argv[1:])}: FAIL {why}")


def ok(what):
    print(f"gesture {' '.join(sys.argv[1:])}: ok, {what}", file=sys.stderr)


def xdo(*args):
    subprocess.run(["xdotool", *map(str, args)], check=True)


def clipboard():
    """The clipboard text, None without an owner or an answer."""
    got = subprocess.run([X11, "clip"], stdout=subprocess.PIPE)
    return got.stdout.decode("utf-8", "replace") if got.returncode == 0 else None


def brief(text):
    if text is None or len(text) < 60:
        return repr(text)
    pages = sum(1 for line in text.split("\n") if line.startswith("Line 1 of page "))
    return f"{len(text)} chars with line 1 of {pages} pages, {text[:20]!r}...{text[-20:]!r}"


def wait_ink(x, y):
    """Waits until something dark shows around the point: the page is rendered, and its
    text came with the image."""
    tool = ["import"] if subprocess.run(["which", "import"], stdout=subprocess.DEVNULL).returncode == 0 \
        else ["magick", "import"]
    end = time.monotonic() + 60
    while time.monotonic() < end:
        raw = subprocess.run([*tool, "-window", "root", "-crop", f"40x12+{x - 20}+{y - 6}",
                              "-depth", "8", "gray:-"], stdout=subprocess.PIPE).stdout
        if raw and min(raw) < 100:
            return
        time.sleep(0.2)
    fail(f"no text shows at {x},{y}")


def settle():
    """Waits until the window handled the release. The view holds the mouse until then, so
    a click on the chat pane would go to the PDF."""
    asked = time.monotonic()
    end = asked + TIMEOUT
    while time.monotonic() < end:
        lines = PINGS.read_text().split("\n")[:-1]
        if len(lines) > 1 and float(lines[-1].split()[0]) > asked:
            time.sleep(0.1)
            return
        time.sleep(0.02)
    fail("the window does not answer pings after the drag")


def drag(kind, then):
    x, y = FIRST_WORD
    wait_ink(x, y)
    xdo("mousemove", x, y, "click", "--repeat", 2, "--delay", 80, 1)
    time.sleep(0.5)
    xdo("key", "ctrl+c")
    end = time.monotonic() + 30
    while clipboard() != "Page":
        if time.monotonic() > end:
            fail(f"double-click on the heading and Ctrl+C gave {brief(clipboard())}, not 'Page'")
        time.sleep(0.2)
    time.sleep(1)  # a press now is not a triple-click

    window = subprocess.run(["xdotool", "search", "--onlyvisible", "--name", "Agentic Reader"],
                            stdout=subprocess.PIPE, text=True).stdout.split()[0]
    with PINGS.open("w") as out:
        pinger = subprocess.Popen([X11, "ping", window], stdout=out, start_new_session=True)
    time.sleep(0.5)
    if len(PINGS.read_text().splitlines()) < 3:
        fail("the window does not answer pings")

    xdo("mousedown", 1)
    xdo("key", "End")
    time.sleep(1)
    wait_ink(*LAST_WORD)
    time.sleep(0.5)
    x, y = LAST_WORD
    start = time.monotonic()
    xdo("mousemove", x - 60, y - 20, "mousemove", x, y, "mouseup", 1)
    for action in then:
        name, _, value = action.partition(":")
        value = value.replace("_", " ")
        if name == "copy":
            xdo("key", "ctrl+c")
        elif name == "click-away":
            xdo("mousemove", *AWAY, "click", 1)
        elif name == "copy-word":
            xdo("mousemove", x, y, "click", "--repeat", 2, "--delay", 80, 1, "key", "ctrl+c")
        elif name == "chip-x":
            settle()
            xdo("mousemove", *CHIP_X, "click", 1)
        elif name == "send":
            settle()
            xdo("mousemove", *INPUT, "click", 1, "type", "--delay", 5, value)
            xdo("key", "Return")
        elif name == "ask":
            xdo("key", "ctrl+shift+a")
            xdo("type", "--delay", 5, value)
            xdo("key", "Return")
        elif name == "drop":
            subprocess.run([str(FIX / "xdnd-drop"), "600", "470", value], check=True)
        else:
            fail(f"unknown action {action}")
    load = json.loads(STATE.read_text()).get("load") if STATE.exists() else None
    STATE.write_text(json.dumps({"start": start, "pinger": pinger.pid, "load": load}))


def stop_pings():
    state = json.loads(STATE.read_text())
    try:
        os.kill(state["pinger"], signal.SIGTERM)
    except ProcessLookupError:
        return
    # It is not our child: wait until the last answer is in.
    end = time.monotonic() + 130
    while time.monotonic() < end:
        try:
            stat = pathlib.Path(f"/proc/{state['pinger']}/stat").read_text()
        except OSError:
            return
        if stat.rsplit(")", 1)[1].split()[0] == "Z":
            return
        time.sleep(0.05)


def copied(kind):
    want = make_pdf.text(kind)
    state = json.loads(STATE.read_text())
    end = time.monotonic() + TIMEOUT
    while True:
        got = clipboard()
        if got == want:
            break
        if got not in ("Page", None):
            fail(f"the clipboard holds {brief(got)}, expected {brief(want)}")
        if time.monotonic() > end:
            fail(f"after {TIMEOUT} s the clipboard still holds {brief(got)}, expected {brief(want)}")
        time.sleep(0.1)
    state["copied"] = time.monotonic()
    STATE.write_text(json.dumps(state))
    stop_pings()
    time.sleep(1)
    if clipboard() != want:
        fail(f"the clipboard changed afterwards to {brief(clipboard())}")
    ok(f"{brief(want)} after {state['copied'] - state['start']:.2f} s, "
       f"longest wait for an answer {longest(state):.2f} s")


def longest(state):
    pings = [tuple(map(float, line.split())) for line in PINGS.read_text().splitlines()]
    during = [took for sent, took in pings
              if sent + took >= state["start"] and sent <= state["copied"]]
    if not during:
        fail("no ping was answered during the drag")
    return max(during)


def responsive():
    state = json.loads(STATE.read_text())
    load = state["copied"] - state["start"]
    worst = longest(state)
    if load < MIN_LOAD:
        fail(f"the selection loaded in {load:.2f} s, too fast to judge. Raise OPS in m13.2-make-pdf.py")
    if worst >= load / 4:
        fail(f"the window froze: no answer for {worst:.2f} s of the {load:.2f} s "
             f"the selection took to load (limit {load / 4:.2f} s)")
    state["load"] = load
    STATE.write_text(json.dumps(state))
    ok(f"the window answered within {worst:.2f} s all through the {load:.2f} s load")


def keeps(word):
    stop_pings()
    load = json.loads(STATE.read_text())["load"]
    end = time.monotonic() + 1.5 * load + 2
    # The new copy itself may take a moment.
    settle = time.monotonic() + 10
    while (got := clipboard()) != word and got in ("Page", None) and time.monotonic() < settle:
        time.sleep(0.1)
    while True:
        got = clipboard()
        if got is not None and got != word:
            fail(f"the clipboard holds {brief(got)}, expected {word!r}")
        if time.monotonic() > end:
            break
        time.sleep(0.2)
    if got != word:
        fail("the clipboard has no text")
    ok(f"still {word!r}")


def prompt(n, kind, typed):
    stop_pings()
    log = FIX / "prompts.log"
    end = time.monotonic() + 60
    while True:
        # A long prompt may be half written.
        lines = [s for s in log.read_text(encoding="utf-8").split("\n")[:-1] if s]
        if len(lines) >= n or time.monotonic() > end:
            break
        time.sleep(0.2)
    if len(lines) != n:
        fail(f"the sidecar got {len(lines)} prompts")
    msg = json.loads(lines[-1])
    if msg["text"].split("\n")[-1] != typed.replace("_", " "):
        fail(f"the prompt is {msg['text']!r}")
    got = (msg.get("context") or {}).get("selection")
    want = None if kind == "none" else make_pdf.text(kind)
    if got != want:
        fail(f"the prompt carries the selection {brief(got)}, expected {brief(want)}")
    ok(f"selection {brief(got)}")


if __name__ == "__main__":
    command, *args = sys.argv[1:] or [""]
    if command == "drag" and args and args[0] in make_pdf.PAGES:
        drag(args[0], args[1:])
    elif command == "copied" and len(args) == 1:
        copied(args[0])
    elif command == "responsive" and not args:
        responsive()
    elif command == "keeps" and len(args) == 1:
        keeps(args[0])
    elif command == "prompt" and len(args) == 3:
        prompt(int(args[0]), args[1], args[2])
    else:
        sys.exit(__doc__)
