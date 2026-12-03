#!/usr/bin/env python3
"""Builds docs/manual/Stokbrot_Engine_Manual.pdf from docs/manual/manual.html (Task 13.10).

Steps:
  1. --dump-reference of stok_player gives every cvar and component; they fill the <!--CVARS--> and <!--COMPONENTS--> placeholders.
  2. A table of contents is built from the h1/h2 headings (the numbers are in the titles); it fills <!--TOC-->.
  3. Headless Edge prints the page twice: the first print tells (from the PDF named destinations) which page each heading is on,
     the second print has those page numbers in the table of contents.
No dependency beyond Python and Edge.

  python tools/make_manual.py [--player PATH] [--out PDF] [--html-only]
"""
import argparse
import html
import json
import os
import re
import subprocess
import sys
import tempfile
import zlib
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
MANUAL = ROOT / "docs" / "manual" / "manual.html"
EDGE_CANDIDATES = [
    r"C:\Program Files (x86)\Microsoft\Edge\Application\msedge.exe",
    r"C:\Program Files\Microsoft\Edge\Application\msedge.exe",
]


def find_player():
    for preset in ("dev", "release", "debug"):
        p = ROOT / "build" / preset / "bin" / "stok_player.exe"
        if p.exists():
            return p
    return None


def dump_reference(player, project):
    """Runs the player's --dump-reference and returns the parsed JSON."""
    with tempfile.TemporaryDirectory() as tmp:
        out = Path(tmp) / "reference.json"
        cmd = [str(player), "--headless", "--frames", "1", "--user-dir", str(Path(tmp) / "user"), "--dump-reference", str(out)]
        if project:
            cmd += ["--project", str(project)]
        r = subprocess.run(cmd, capture_output=True, text=True, timeout=120)
        if not out.exists():
            raise SystemExit("--dump-reference produced nothing (exit %d)\n%s%s" % (r.returncode, r.stdout, r.stderr))
        return json.loads(out.read_text(encoding="utf-8"))


def esc(s):
    return html.escape(str(s), quote=False)


def cvar_section(ref):
    groups = {}
    for c in ref["cvars"]:
        groups.setdefault(c["name"].split(".")[0], []).append(c)
    out = []
    for g in sorted(groups):
        out.append('<h3 id="cvar-%s">%s.*</h3>' % (g, g))
        out.append('<table class="ref"><tr><th>Name</th><th>Type</th><th>Default</th><th>Description</th></tr>')
        for c in sorted(groups[g], key=lambda x: x["name"]):
            flags = []
            if c.get("saved"):
                flags.append("saved")
            if c.get("readOnly"):
                flags.append("read-only")
            desc = esc(c.get("description", ""))
            if flags:
                desc += " <i>(%s)</i>" % ", ".join(flags)
            out.append("<tr><td><code>%s</code></td><td>%s</td><td><code>%s</code></td><td>%s</td></tr>"
                       % (esc(c["name"]), esc(c["type"]), esc(c["default"]), desc))
        out.append("</table>")
    return "\n".join(out)


def component_section(ref):
    out = []
    for comp in ref["components"]:
        kind = " (tag)" if comp.get("tag") else ""
        out.append('<h3 id="comp-%s"><code>%s</code>%s</h3>' % (comp["name"], comp["name"], kind))
        if comp.get("fields"):
            out.append('<table class="ref"><tr><th>Field</th><th>Type</th><th>Meaning</th></tr>')
            for f in comp["fields"]:
                out.append("<tr><td><code>%s</code></td><td>%s</td><td>%s</td></tr>" % (esc(f["name"]), esc(f["type"]), esc(f.get("tooltip", ""))))
            out.append("</table>")
    return "\n".join(out)


def number_headings(text):
    """Collects the h1/h2 headings that have an id (the numbers are written in the source): returns (text, [(level, id, title)])."""
    entries = []
    for m in re.finditer(r"<h([12])([^>]*)>(.*?)</h\1>", text, flags=re.S):
        idm = re.search(r'id="([^"]+)"', m.group(2))
        if idm:
            entries.append((int(m.group(1)), idm.group(1), re.sub(r"<[^>]+>", "", m.group(3))))
    return text, entries


def toc_html(entries, pages):
    items = []
    for level, hid, title in entries:
        num = pages.get(hid, "")
        items.append('<li class="l%d"><span class="t"><a href="#%s">%s</a></span><span class="d"></span><span class="n">%s</span></li>'
                     % (level, hid, esc(html.unescape(title)), num))
    return '<div class="toc"><h1>Contents</h1><ul>\n%s\n</ul></div>' % "\n".join(items)


# ---------------------------------------------------------------- PDF page lookup
def pdf_objects(data):
    """Returns {objnum: bytes of the object body}, expanding object streams."""
    objs = {}
    for m in re.finditer(rb"(\d+) 0 obj(.*?)endobj", data, re.S):
        objs[int(m.group(1))] = m.group(2)
    # object streams
    for num, body in list(objs.items()):
        if b"/Type /ObjStm" in body or b"/Type/ObjStm" in body:
            s = re.search(rb"stream\r?\n(.*?)\r?\nendstream", body, re.S)
            if not s:
                continue
            try:
                raw = zlib.decompress(s.group(1))
            except Exception:
                continue
            n = int(re.search(rb"/N (\d+)", body).group(1))
            first = int(re.search(rb"/First (\d+)", body).group(1))
            head = raw[:first].split()
            for i in range(n):
                onum = int(head[2 * i])
                off = int(head[2 * i + 1])
                end = int(head[2 * i + 3]) if i + 1 < n else len(raw) - first
                objs.setdefault(onum, raw[first + off:first + end])
    return objs


def pdf_heading_pages(path, ids):
    """Maps heading id -> 1-based page using the named destinations of the PDF."""
    data = Path(path).read_bytes()
    objs = pdf_objects(data)
    # page order: walk /Pages tree
    root = None
    for num, body in objs.items():
        if re.search(rb"/Type\s*/Catalog", body):
            root = body
            break
    pages_ref = int(re.search(rb"/Pages (\d+) 0 R", root).group(1))
    order = []

    def walk(num):
        body = objs[num]
        if re.search(rb"/Type\s*/Pages", body):
            kids = re.search(rb"/Kids\s*\[(.*?)\]", body, re.S).group(1)
            for k in re.findall(rb"(\d+) 0 R", kids):
                walk(int(k))
        else:
            order.append(num)

    walk(pages_ref)
    page_of = {num: i + 1 for i, num in enumerate(order)}
    result = {}
    # named destinations: "/id [pageobj 0 R /XYZ ...]" entries of the catalog's /Dests dictionary
    for body in objs.values():
        for m in re.finditer(rb"/([A-Za-z0-9_.:-]+)\s*\[\s*(\d+) 0 R\s*/XYZ", body):
            name = m.group(1).decode("latin-1")
            if name in ids and int(m.group(2)) in page_of:
                result.setdefault(name, page_of[int(m.group(2))])
    return result, len(order)


def print_pdf(edge, html_path, pdf_path):
    if pdf_path.exists():
        pdf_path.unlink()
    with tempfile.TemporaryDirectory() as prof:
        cmd = [edge, "--headless=new", "--disable-gpu", "--no-pdf-header-footer", "--user-data-dir=" + prof,
               "--print-to-pdf=" + str(pdf_path), html_path.as_uri()]
        subprocess.run(cmd, capture_output=True, timeout=300)
    if not pdf_path.exists() or pdf_path.stat().st_size < 1000:
        raise SystemExit("Edge did not write the PDF")


def build_html(player, project):
    text = MANUAL.read_text(encoding="utf-8")
    ref = dump_reference(player, project)
    text = text.replace("<!--CVARS-->", cvar_section(ref)).replace("<!--COMPONENTS-->", component_section(ref))
    text, entries = number_headings(text)
    return text, entries


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--player")
    ap.add_argument("--project", help="project whose game components are included in the reference")
    ap.add_argument("--out", default=str(ROOT / "docs" / "manual" / "Stokbrot_Engine_Manual.pdf"))
    ap.add_argument("--html-only", action="store_true")
    a = ap.parse_args()

    player = Path(a.player) if a.player else find_player()
    if not player:
        sys.exit("no stok_player.exe found: build a preset or pass --player")
    edge = next((e for e in EDGE_CANDIDATES if os.path.exists(e)), None)
    if not edge and not a.html_only:
        sys.exit("Microsoft Edge not found")

    body, entries = build_html(player, a.project)
    work = ROOT / "build" / "manual"
    work.mkdir(parents=True, exist_ok=True)
    html_path = work / "manual_print.html"

    def write(pages):
        html_path.write_text(body.replace("<!--TOC-->", toc_html(entries, pages)), encoding="utf-8")

    write({})
    if a.html_only:
        print("wrote", html_path)
        return
    out = Path(a.out)
    out.parent.mkdir(parents=True, exist_ok=True)
    first = work / "pass1.pdf"
    print_pdf(edge, html_path, first)
    ids = {e[1] for e in entries}
    pages, count = pdf_heading_pages(first, ids)
    missing = ids - set(pages)
    if missing:
        print("warning: no page found for", sorted(missing)[:5], "...")
    write({k: str(v) for k, v in pages.items()})
    print_pdf(edge, html_path, out)
    pages2, count2 = pdf_heading_pages(out, ids)
    changed = [k for k in ids if pages.get(k) != pages2.get(k)]
    if changed:  # the table of contents may have moved a heading: print once more with the new numbers
        write({k: str(v) for k, v in pages2.items()})
        print_pdf(edge, html_path, out)
    print("wrote %s (%d pages, %d headings with page numbers)" % (out, count2, len(pages2)))


if __name__ == "__main__":
    main()
