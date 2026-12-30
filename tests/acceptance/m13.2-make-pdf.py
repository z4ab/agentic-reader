#!/usr/bin/env python3
"""Write the slow PDF of tests/acceptance/m13.2.sh, or print the text of a selection.

usage: m13.2-make-pdf.py OUT.pdf        write the slow PDF
       m13.2-make-pdf.py --text slow    its whole text, as the app copies it
       m13.2-make-pdf.py --text long    the same for tests/data/long.pdf (make_long_pdf.py)

The slow PDF has 100 US Letter pages with the words of long.pdf's pages ("Page N of 100"
and 25 lines). Every page also runs one shared form that saves and restores the graphics
state OPS times and draws nothing. Whoever reads the text of a page has to go through
that, so a page costs many times a page of long.pdf, and a window that loads a whole
selection itself stops for many seconds. Output is deterministic.

A selection from the first to the last word is every line of every page, joined by "\\n".
"""

import pathlib
import sys
import zlib

PAGES = {"slow": 100, "long": 520}
OPS = 400000
WIDTH, HEIGHT = 612, 792


def lines(which, n):
    return ["Page %d of %d" % (n, PAGES[which])] + [
        "Line %d of page %d. The quick brown fox jumps over the lazy dog." % (i + 1, n)
        for i in range(25)]


def text(which):
    return "\n".join(line for n in range(1, PAGES[which] + 1) for line in lines(which, n))


def stream(header, data):
    data = zlib.compress(data, 9)
    return (b"<< %s /Length %d /Filter /FlateDecode >>\nstream\n" % (header, len(data))
            + data + b"\nendstream")


def content(n):
    heading, *body = lines("slow", n)
    ops = ["BT /F1 48 Tf 72 700 Td (%s) Tj ET" % heading, "BT /F1 11 Tf 72 660 Td 14 TL"]
    ops += ["(%s) '" % line for line in body]
    ops += ["ET", "/P1 Do"]
    return "\n".join(ops).encode("ascii")


def build():
    # Objects: 1 catalog, 2 pages, 3 font, 4 form, then (page, content) pairs.
    page_ids = [5 + 2 * i for i in range(PAGES["slow"])]
    objs = [
        b"<< /Type /Catalog /Pages 2 0 R >>",
        ("<< /Type /Pages /Kids [%s] /Count %d >>"
         % (" ".join("%d 0 R" % p for p in page_ids), len(page_ids))).encode("ascii"),
        b"<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>",
        stream(b"/Type /XObject /Subtype /Form /BBox [0 0 %d %d]" % (WIDTH, HEIGHT),
               b"q Q\n" * OPS),
    ]
    for n, page_id in enumerate(page_ids, 1):
        objs.append(("<< /Type /Page /Parent 2 0 R /MediaBox [0 0 %d %d] /Resources "
                     "<< /Font << /F1 3 0 R >> /XObject << /P1 4 0 R >> >> /Contents %d 0 R >>"
                     % (WIDTH, HEIGHT, page_id + 1)).encode("ascii"))
        objs.append(stream(b"", content(n)))

    out = bytearray(b"%PDF-1.4\n%\xe2\xe3\xcf\xd3\n")
    offsets = []
    for i, obj in enumerate(objs, 1):
        offsets.append(len(out))
        out += b"%d 0 obj\n" % i + obj + b"\nendobj\n"
    xref = len(out)
    out += b"xref\n0 %d\n0000000000 65535 f \n" % (len(objs) + 1)
    for offset in offsets:
        out += b"%010d 00000 n \n" % offset
    out += b"trailer\n<< /Size %d /Root 1 0 R >>\nstartxref\n%d\n%%%%EOF\n" % (len(objs) + 1, xref)
    return bytes(out)


if __name__ == "__main__":
    if len(sys.argv) == 3 and sys.argv[1] == "--text":
        sys.stdout.write(text(sys.argv[2]))
    elif len(sys.argv) == 2 and not sys.argv[1].startswith("-"):
        pathlib.Path(sys.argv[1]).write_bytes(build())
    else:
        sys.exit(__doc__)
