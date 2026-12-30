#!/usr/bin/env python3
"""Checks after each run of tests/acceptance/m13.1.sh.

usage: m13.1-check.py run1|run2|run3 FIXTURE SHOTS

FIXTURE is /tmp/agentic-reader-m13.1 (layout in m13.1.sh). The fake's log must hold
exactly the events below, so each shot was taken in the state its comment names. The
notice must not be in a saved chat.

SHOTS holds the run's screenshots. In each the gap between the message view and the row
below it (the chip or the banner) is measured: about 5 px without the notice, about 17 px
more per line of text. A row of pixels that has one colour over the right part of the pane
and is not background belongs to a control, any other row to the gap. So the check needs
the layout of m13.1.steps but no font or colour. Prints every problem and exits 1 when there is any.
Pass: "m13.1-check: run<N> ok".
"""

import json
import pathlib
import subprocess
import sys

START, MISSING, FOUND = ["start"], ["pdf_tools", False], ["pdf_tools", True]


def prompt(text):
    return ["prompt", text]


WANT = {
    "run1": [
        START, MISSING, prompt("OKAY first"), prompt("OKAY second"),
        FOUND, prompt("OKAY installed"),
        MISSING, prompt("OKAY removed"), prompt("EXIT now"),
        START, MISSING, prompt("FIXEXIT now"),
        START, MISSING, prompt("OKAY removed again"),
        START, MISSING, prompt("AUTH now"),
    ],
    "run2": [START, MISSING, START, MISSING, prompt("OKAY set up")],
    "run3": [
        START, MISSING, FOUND, prompt("LONG answer"), MISSING, prompt("OKAY removed"),
        START, MISSING, prompt("SLOWEXIT now"), START, MISSING,
    ],
}

# The height of the gap in px, at least for a notice of 2, 3 or 5 lines, and at most
# without one.
LINES2, LINES3, LINES5, HIDDEN = 35, 50, 80, 12
GAPS = {
    "run1": {
        "missing-at-start": LINES3, "prompt-still-answered": LINES3, "after-chat-switch": LINES3,
        "narrow-pane": LINES5, "wide-pane": LINES2, "after-project-switch": LINES3,
        "gone-after-install": HIDDEN, "back-after-removal": LINES3, "shown-by-the-next-sidecar": LINES3,
        "hidden-by-sidecar-exit": HIDDEN, "shown-before-settings": LINES3,
        "hidden-by-settings-restart": HIDDEN, "hidden-by-key-banner": HIDDEN, "back-after-banner": LINES3,
    },
    "run2": {"hidden-by-setup-banner": HIDDEN, "shown-after-setup": LINES2},
    "run3": {
        "newest-after-hide": HIDDEN, "newest-after-show": LINES3, "newest-after-restart": LINES3,
        "scrolled-up": LINES3, "scroll-position-kept": LINES3,
    },
}
LEFT, RIGHT, MARGIN = 1260, 1385, 1397  # x of the measured part, and of plain background
CHIP, BANNER = 758, 800  # y inside the row below the notice


def gap(shot, inside):
    """The px between the message view and the control at height `inside`."""
    size = f"{MARGIN - LEFT + 1}x{inside + 1}"
    data = subprocess.run(
        ["convert", str(shot), "-crop", f"{size}+{LEFT}+0", "+repage", "-depth", "8", "rgb:-"],
        check=True, capture_output=True,
    ).stdout
    width = 3 * (MARGIN - LEFT + 1)
    background = data[inside * width + width - 3 : inside * width + width]

    def is_control(y):
        row = data[y * width : y * width + 3 * (RIGHT - LEFT + 1)]
        return row == row[:3] * (RIGHT - LEFT + 1) and row[:3] != background

    y = inside
    for wanted in (True, False):  # up to the control's top edge, then past it
        while y > 0 and is_control(y) != wanted:
            y -= 1
    bottom = y
    while y > 0 and not is_control(y):
        y -= 1
    return bottom - y


def main():
    if len(sys.argv) != 4 or sys.argv[1] not in WANT:
        sys.exit(__doc__)
    name, fixture = sys.argv[1], pathlib.Path(sys.argv[2])
    problems = []

    log = fixture / f"fake-{name}.log"
    got = [json.loads(line) for line in log.read_text().splitlines()] if log.exists() else []
    if got != WANT[name]:
        problems.append(f"the fake's log is\n    {got}\n  expected\n    {WANT[name]}")

    chats = [*fixture.glob("proj/.reader/chats/*.jsonl"), *fixture.glob("other/.reader/chats/*.jsonl")]
    if not chats:
        problems.append("no chat was saved")
    problems += [f"{path} has the notice" for path in chats if "pdftoppm" in path.read_text()]

    for shot, limit in GAPS[name].items():
        files = list(pathlib.Path(sys.argv[3]).glob(f"*-{shot}.png"))
        if len(files) != 1:
            problems.append(f"{len(files)} shots named {shot}")
            continue
        height = gap(files[0], BANNER if shot.endswith("-banner") and limit == HIDDEN else CHIP)
        if limit == HIDDEN and height > limit:
            problems.append(f"{shot}: {height} px between the view and the row below, so the notice shows")
        if limit != HIDDEN and height < limit:
            problems.append(f"{shot}: {height} px between the view and the chip, the notice needs {limit}")

    for problem in problems:
        print("m13.1-check: FAIL " + problem, file=sys.stderr)
    if problems:
        sys.exit(1)
    print(f"m13.1-check: {name} ok")


if __name__ == "__main__":
    main()
