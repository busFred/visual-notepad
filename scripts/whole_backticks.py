#!/usr/bin/env python3
"""Changes the bundled Inconsolata so that backticks that stand together keep
their shape:

    python3 scripts/whole_backticks.py resources/fonts/Inconsolata-*.ttf

The font takes a character before or after an accent for one too, and swaps in
the flat, higher shape that accents have over capitals: the fences of a code
block look cut off at the top. (Turning the font feature off, "ccmp", is no way
out: it holds for the fonts behind this one too, and emoji fonts join families
and flags with it.) A single backtick, all other characters and all widths are
as they were. Run again after taking a newer Inconsolata; a font that has been
changed stays as it is. Standard library only.
"""
import struct
import sys


def u16(data, at):
    return struct.unpack_from(">H", data, at)[0]


def u32(data, at):
    return struct.unpack_from(">I", data, at)[0]


def tables(data):
    return {bytes(data[at:at + 4]).decode("ascii"): (at, u32(data, at + 8), u32(data, at + 12))
            for at in range(12, 12 + 16 * u16(data, 4), 16)}


def glyph(data, character):
    """The glyph of a character, by the format 4 character map."""
    cmap = tables(data)["cmap"][1]
    for i in range(u16(data, cmap + 2)):
        sub = cmap + u32(data, cmap + 4 + 8 * i + 4)
        if u16(data, sub) != 4:
            continue
        count = u16(data, sub + 6) // 2
        for k in range(count):
            start = u16(data, sub + 16 + 2 * count + 2 * k)
            if start <= character <= u16(data, sub + 14 + 2 * k):
                delta = u16(data, sub + 16 + 4 * count + 2 * k)
                at = sub + 16 + 6 * count + 2 * k
                offset = u16(data, at)
                return (character + delta) & 0xFFFF if offset == 0 else u16(data, at + offset + 2 * (character - start))
    raise ValueError("no glyph for U+%04X" % character)


def covered(data, at):
    if u16(data, at) == 1:
        return [u16(data, at + 4 + 2 * i) for i in range(u16(data, at + 2))]
    return [g for i in range(u16(data, at + 2)) for g in range(u16(data, at + 4 + 6 * i), u16(data, at + 6 + 6 * i) + 1)]


def substitutions(data, gsub, wanted):
    """Where the single substitutions that `ccmp` makes of a glyph are written."""
    features = gsub + u16(data, gsub + 6)
    lookups = gsub + u16(data, gsub + 8)
    lookup = lambda index: lookups + u16(data, lookups + 2 + 2 * index)
    subtables = lambda at: [at + u16(data, at + 6 + 2 * i) for i in range(u16(data, at + 4))]
    called = set()
    for i in range(u16(data, features)):
        if data[features + 2 + 6 * i:features + 6 + 6 * i] != b"ccmp":
            continue
        feature = features + u16(data, features + 6 + 6 * i)
        for k in range(u16(data, feature + 2)):
            at = lookup(u16(data, feature + 4 + 2 * k))
            if u16(data, at) != 6:
                continue
            for sub in subtables(at):
                if u16(data, sub) != 3:
                    raise ValueError("a chained context of another format than 3")
                end = sub + 2
                for _ in range(3):  # Before, itself, after.
                    end += 2 + 2 * u16(data, end)
                called.update(u16(data, end + 4 + 4 * r) for r in range(u16(data, end)))
    for index in sorted(called):
        at = lookup(index)
        if u16(data, at) != 1:
            continue
        for sub in subtables(at):
            glyphs = covered(data, sub + u16(data, sub + 2))
            if wanted in glyphs:
                if u16(data, sub) != 2:
                    raise ValueError("a substitution of another format than 2")
                yield sub + 6 + 2 * glyphs.index(wanted)


def checksum(data):
    data = bytes(data) + b"\0" * (-len(data) % 4)
    return sum(struct.unpack(">%dI" % (len(data) // 4), data)) & 0xFFFFFFFF


def change(path):
    with open(path, "rb") as file:
        data = bytearray(file.read())
    record, gsub, length = tables(data)["GSUB"]
    backtick = glyph(data, 0x60)
    places = [at for at in substitutions(data, gsub, backtick) if u16(data, at) != backtick]
    if not places:
        return 0
    for at in places:
        struct.pack_into(">H", data, at, backtick)
    struct.pack_into(">I", data, record + 4, checksum(data[gsub:gsub + length]))
    head = tables(data)["head"][1]
    struct.pack_into(">I", data, head + 8, 0)
    struct.pack_into(">I", data, head + 8, (0xB1B0AFBA - checksum(data)) & 0xFFFFFFFF)
    with open(path, "wb") as file:
        file.write(data)
    return len(places)


if __name__ == "__main__":
    for name in sys.argv[1:]:
        print("%s: %d places changed" % (name, change(name)))
