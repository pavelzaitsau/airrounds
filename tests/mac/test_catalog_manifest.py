# SPDX-License-Identifier: GPL-3.0-only
"""Check flipper/manifest.yml against the Flipper Apps Catalog rules.

The catalog bundler (tools/bundle.py in flipper-application-catalog) rejects a
manifest whose description or changelog uses Markdown outside a small subset,
and the reviewers reject screenshots that are not qFlipper captures. Both
failures surface only after a pull request to the catalog, so this test
reproduces them in `make check`. It uses the standard library only.
"""
from pathlib import Path
import re
import struct
import unittest
import zlib

ROOT = Path(__file__).resolve().parents[2]
APP = ROOT / "flipper"
MANIFEST = APP / "manifest.yml"

# qFlipper's screenshot button saves the 128x64 screen at 4x, orange on black.
SCREENSHOT_SIZE = (512, 256)
SCREENSHOT_COLOURS = {(254, 138, 44), (0, 0, 0)}

# Each entry mirrors one element that markdown_filter.py in the catalog turns
# into "Markdown element '<name>' is not allowed". Autolinks such as
# <https://example.com> and [text](url) links stay allowed.
INLINE_RULES = (
    ("Backtick", re.compile(r"`")),
    ("Image_link", re.compile(r"!\[")),
    ("Automail", re.compile(r"<[^<>@\s]+@[^<>\s]+>")),
    ("Html", re.compile(r"<(?!https?://)[A-Za-z/!?][^>]*>")),
    ("Entity", re.compile(r"&(#\d+|#x[0-9A-Fa-f]+|[A-Za-z][A-Za-z0-9]*);")),
    ("Short_reference", re.compile(r"(?<!!)\[[^\]\n]+\](?![(\[:])")),
)
LINE_RULES = (
    ("Header Depth", re.compile(r"^ {0,3}#{3,}(\s|$)")),
    ("Quote", re.compile(r"^ {0,3}>")),
    ("Horizontal Line", re.compile(r"^ {0,3}([-*_])( *\1){2,} *$")),
    ("Reference", re.compile(r"^ {0,3}\[[^\]]+\]:")),
)
LIST_ITEM = re.compile(r"^ {0,3}([-*+]|\d+\.) ")


def manifest_text():
    return MANIFEST.read_text()


def manifest_scalar(key):
    match = re.search(rf"^\s*{key}:\s*\"?([^\"\n]*)\"?\s*$", manifest_text(), re.M)
    return match.group(1) if match else None


def manifest_block(key):
    """Return the body of a `key: |` block, with its indentation removed."""
    lines = manifest_text().splitlines()
    start = lines.index(f"{key}: |") + 1
    body = []
    for line in lines[start:]:
        if line and not line.startswith("  "):
            break
        body.append(line[2:])
    return "\n".join(body).strip("\n")


def manifest_list(key):
    lines = manifest_text().splitlines()
    start = lines.index(f"{key}:") + 1
    items = []
    for line in lines[start:]:
        match = re.match(r"^\s+- (.+)$", line)
        if not match:
            break
        items.append(match.group(1).strip())
    return items


def description_text():
    value = manifest_scalar("description")
    if value and value.startswith("@"):
        return (APP / value[1:]).read_text()
    return manifest_block("description")


def markdown_violations(text):
    """List the catalog-rejected elements in text, as (line number, element)."""
    found = []
    previous = ""
    in_list = False
    for number, line in enumerate(text.splitlines(), start=1):
        for name, pattern in LINE_RULES:
            if pattern.search(line):
                found.append((number, name))
        if re.match(r"^ {0,3}(=+|-+) *$", line) and previous.strip() and not LIST_ITEM.match(
                previous):
            found.append((number, "Setext Header"))
        if LIST_ITEM.match(line):
            in_list = True
        elif line.strip() and not line.startswith(" "):
            in_list = False
        if (line.startswith("    ") or line.startswith("\t")) and not previous.strip() \
                and not in_list:
            found.append((number, "Code Block"))
        for name, pattern in INLINE_RULES:
            if pattern.search(line):
                found.append((number, name))
        previous = line
    return found


def png_size_and_colours(path):
    """Return ((width, height), set of RGB colours) for an 8-bit RGB or RGBA PNG."""
    data = path.read_bytes()
    if data[:8] != b"\x89PNG\r\n\x1a\n":
        raise AssertionError(f"{path.name} is not a PNG file")
    offset = 8
    idat = b""
    width = height = colour_type = 0
    while offset < len(data):
        (length,) = struct.unpack(">I", data[offset:offset + 4])
        kind = data[offset + 4:offset + 8]
        chunk = data[offset + 8:offset + 8 + length]
        offset += 12 + length
        if kind == b"IHDR":
            width, height, depth, colour_type, _, _, interlace = struct.unpack(">IIBBBBB", chunk)
            if depth != 8 or colour_type not in (2, 6) or interlace:
                raise AssertionError(f"{path.name} is not an 8-bit RGB PNG from qFlipper")
        elif kind == b"IDAT":
            idat += chunk
    channels = 3 if colour_type == 2 else 4
    raw = zlib.decompress(idat)
    stride = width * channels
    previous = bytearray(stride)
    colours = set()
    position = 0
    for _ in range(height):
        kind = raw[position]
        row = bytearray(raw[position + 1:position + 1 + stride])
        position += 1 + stride
        for x in range(stride):
            left = row[x - channels] if x >= channels else 0
            up = previous[x]
            corner = previous[x - channels] if x >= channels else 0
            if kind == 1:
                row[x] = (row[x] + left) & 0xFF
            elif kind == 2:
                row[x] = (row[x] + up) & 0xFF
            elif kind == 3:
                row[x] = (row[x] + (left + up) // 2) & 0xFF
            elif kind == 4:
                estimate = left + up - corner
                pick = min((abs(estimate - left), 0, left), (abs(estimate - up), 1, up),
                           (abs(estimate - corner), 2, corner))[2]
                row[x] = (row[x] + pick) & 0xFF
        for x in range(0, stride, channels):
            colours.add(tuple(row[x:x + 3]))
        previous = row
    return (width, height), colours


class CatalogMarkdownTest(unittest.TestCase):
    def test_description_uses_only_catalog_markdown(self):
        self.assertEqual(markdown_violations(description_text()), [])

    def test_changelog_uses_only_catalog_markdown(self):
        self.assertEqual(markdown_violations(manifest_block("changelog")), [])

    def test_checker_rejects_what_the_catalog_rejects(self):
        cases = {
            "Copy `airrounds.bin` first.": "Backtick",
            "### Deep heading": "Header Depth",
            "> quoted": "Quote",
            "![Board](board.png)": "Image_link",
            "Line<br>break": "Html",
            "Fish &amp; chips": "Entity",
            "See [the board] below.": "Short_reference",
            "Text\n\n    indented code": "Code Block",
            "Title\n=====": "Setext Header",
            "---": "Horizontal Line",
        }
        for text, element in cases.items():
            with self.subTest(element=element):
                self.assertIn(element, [name for _, name in markdown_violations(text)])

    def test_checker_allows_what_the_catalog_allows(self):
        text = ("## Heading\n\n- **Bold** item with a [link](#heading)\n  continued\n\n"
                "<https://github.com/pavelzaitsau/airrounds>")
        self.assertEqual(markdown_violations(text), [])


class CatalogManifestTest(unittest.TestCase):
    def test_short_description_comes_from_application_fam(self):
        # A short_description that drifts from fap_description is a review finding; the
        # bundler fills the field from application.fam when the manifest leaves it out.
        self.assertIsNone(manifest_scalar("short_description"))

    def test_commit_sha_is_a_full_hash(self):
        self.assertRegex(manifest_scalar("commit_sha") or "", r"^[0-9a-f]{40}$")

    def test_screenshots_are_qflipper_captures(self):
        screenshots = manifest_list("screenshots")
        self.assertTrue(screenshots, "manifest.yml lists no screenshots")
        for name in screenshots:
            with self.subTest(screenshot=name):
                size, colours = png_size_and_colours(APP / name)
                self.assertEqual(size, SCREENSHOT_SIZE)
                self.assertLessEqual(colours, SCREENSHOT_COLOURS)


if __name__ == "__main__":
    unittest.main()
