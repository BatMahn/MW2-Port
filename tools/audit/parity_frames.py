"""Compare fixed idle captures. Requires Pillow and NumPy. See DOS_PARITY.md."""
import csv
import sys
from pathlib import Path

import numpy as np
from PIL import Image


def frame(path, port=False):
    with Image.open(path) as im:
        im = im.convert("RGB")
        if not im.getbbox():
            return None
        if port:
            small = im.resize((320, 200), Image.Resampling.NEAREST)
            if im.size != (640, 480) or small.resize(im.size, Image.Resampling.NEAREST).tobytes() != im.tobytes():
                raise ValueError(f"Lossy downsampling at {path}")
            im = small
        if im.size != (320, 200):
            raise ValueError(f"Unexpected resolution at {path}")
        return np.asarray(im)


def same(a, b):
    return (a == b).all(axis=-1)


def compare(root, scene):
    dos = [[frame(root / "dosframes" / f"{scene}{r}" / f"{t}.png")
            for t in (14, 16, 18)] for r in (1, 2)]
    port = [frame(root / "fullframes" / scene / f"{t}.png", True) for t in (8, 10, 12)]
    if any(p is None for p in port):
        raise ValueError(f"Black port frame in {scene}")
    row = {"scene": scene}
    for i, frames in enumerate(dos, 1):
        if frames[1] is not None:
            row[f"matching_{i}"] = int(same(frames[1], port[1]).sum())
    if all(d[1] is not None for d in dos):
        row["dos_repeat"] = int(same(dos[0][1], dos[1][1]).sum())
    if all(f is not None for frames in dos for f in frames):
        stable = np.logical_and.reduce([same(dos[0][1], f) for frames in dos for f in frames] +
                                       [same(port[1], f) for f in port])
        row["stable"] = int(stable.sum())
        row["stable_matching"] = int((stable & same(dos[0][1], port[1])).sum())
    return row


if __name__ == "__main__":
    root = Path(sys.argv[1])
    scenes = (root / "scene-list").read_text().split()
    if len(set(scenes)) != 59 or len(scenes) != 59:
        raise ValueError("Expected 59 unique scenes")
    rows = [compare(root, scene) for scene in sorted(scenes)]
    writer = csv.DictWriter(sys.stdout, ["scene", "matching_1", "matching_2", "dos_repeat",
                                         "stable", "stable_matching"], lineterminator="\n")
    writer.writeheader()
    writer.writerows(rows)
