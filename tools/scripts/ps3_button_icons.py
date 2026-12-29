#!/usr/bin/env python3
"""PlayStation button icons for the menus, from your own copy of the PS3 disc.

The PC version only has Xbox icons. The PS3 version has the same 18 pictures, in
the same size and format, so the port can show them when a PlayStation controller
is connected (shims/frontend/menu_patch.cpp). They are game data and don't belong
in the repository. The build runs this when DIRT2_PS3_DIR holds a disc copy.

Usage:
  ps3_button_icons.py <disc folder, with PS3_GAME in it> <output file>

Output: one record per icon, the PC texture's id (32 bytes, NUL padded) and its
image (DXT5, 32x32 then 16x16).
"""
import os
import struct
import sys

BUNDLE = "b_persistent.pssg"
CHUNK = 0x20000
IMAGE = 1024 + 256
ID_SIZE = 32
# PC icon -> PS3 icon
ICONS = {"a": "x", "b": "circle", "x": "square", "y": "triangle", "lb": "l1", "rb": "r1", "lt": "l2", "rt": "r2",
         "back": "select", "start": "start", "stick_l": "stick_l", "stick_r": "stick_r", "stick_l2": "stick_l3",
         "stick_r2": "stick_r3", "up": "up", "down": "down", "left": "left", "right": "right"}


def unpack(data, size):
    """LZSS: 4 KB window, a flag bit per literal (1) or 3-18 byte match (0)."""
    window, at, out, i = bytearray(4096), 4078, bytearray(), 0
    while i < len(data) and len(out) < size:
        flags = data[i]
        i += 1
        for bit in range(8):
            if i >= len(data) or len(out) >= size:
                break
            if flags >> bit & 1:
                copied = data[i:i + 1]
                i += 1
            else:
                start = data[i] | (data[i + 1] & 0xF0) << 4
                length = (data[i + 1] & 15) + 3
                i += 2
                copied = None
            for k in range(1 if copied else length):
                byte = copied[0] if copied else window[(start + k) & 4095]
                out.append(byte)
                window[at] = byte
                at = (at + 1) & 4095
    return bytes(out[:size])


def read_archive(path, wanted):
    """One file from a big-endian NeFS archive. Only its 128-byte header is scrambled."""
    with open(path, "rb") as f:
        head = f.read(0x1000000)
        word = lambda o: struct.unpack_from(">I", head, o)[0]
        if word(0) ^ word(0x30) != 0x5346654E:  # "NeFS", whose key is stored in place of a zero
            sys.exit(f"{path}: not the archive this script knows")
        key = word(0x1C)
        count, names = word(0x10) ^ key, 0x80 + (word(0x28) ^ key) - 1
        # Items: u64 offset, u32 flags, file index, first chunk, id. Files: u32 parent,
        # next, first child, name, size, id, id.
        items = {i[4]: i for i in struct.iter_unpack(">QIIII", head[0x80:0x80 + 24 * count])}
        files = list(struct.iter_unpack(">7I", head[0x80 + 24 * count:names]))
        name = lambda o: head[names + o:head.index(b"\0", names + o)].decode()
        # Chunks: u32 end of the packed chunk within the file, u32 flags and checksum.
        last = names + max(e[3] for e in files)
        chunks = head.index(b"\0", last) + 1 + 3 & ~3
        entry = next((e for e in files if name(e[3]) == wanted), None)
        if entry is None:
            sys.exit(f"{path}: no {wanted}")
        size, item, start, out = entry[4], items[entry[5]], 0, b""
        for k in range((size + CHUNK - 1) // CHUNK):
            end = word(chunks + 8 * (item[3] + k))
            f.seek(item[0] + start)
            part = unpack(f.read(end - start), min(CHUNK, size - len(out)))
            out, start = out + part, end
    if len(out) != size or out[:4] != b"PSSG":
        sys.exit(f"{path}: cannot unpack {wanted}")
    return out


def find_image(bundle, texture):
    """The image data of a texture: its id, then the next image node of the right size."""
    at = bundle.find(struct.pack(">I", len(texture)) + texture.encode())
    node = bundle.find(struct.pack(">II", 4 + IMAGE, 0), at)
    if at < 0 or node < 0 or node - at > 512:
        sys.exit(f"{BUNDLE}: no {texture}")
    return bundle[node + 8:node + 8 + IMAGE]


def flip(image, width):
    """Turns a DXT5 image upside down (the PS3 stores its pictures that way)."""
    row = width // 4 * 16
    out = bytearray()
    for y in range(len(image) // row - 1, -1, -1):
        for o in range(y * row, (y + 1) * row, 16):
            alpha = int.from_bytes(image[o + 2:o + 8], "little")
            rows = [alpha >> 12 * r & 0xFFF for r in range(4)]
            alpha = sum(v << 12 * (3 - r) for r, v in enumerate(rows))
            out += image[o:o + 2] + alpha.to_bytes(6, "little") + image[o + 8:o + 12] + image[o + 12:o + 16][::-1]
    return bytes(out)


def main():
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    source, target = sys.argv[1:]
    bundle = read_archive(os.path.join(source, "PS3_GAME", "USRDIR", "ps3_000.nfs"), BUNDLE)
    out = b""
    for pc, ps3 in ICONS.items():
        image = find_image(bundle, "controller_icons_ps_" + ps3)
        out += ("controller_icons_xbox_" + pc).encode().ljust(ID_SIZE, b"\0")
        out += flip(image[:1024], 32) + flip(image[1024:], 16)
    os.makedirs(os.path.dirname(os.path.abspath(target)), exist_ok=True)
    with open(target, "wb") as f:
        f.write(out)


if __name__ == "__main__":
    main()
