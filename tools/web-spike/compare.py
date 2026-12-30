#!/usr/bin/env python3
"""Compares two captures: compare.py A.png B.png DIFF.png (differences x8)."""
import sys

import numpy as np
from PIL import Image

a, b = (np.asarray(Image.open(p).convert("RGB"), dtype=int) for p in sys.argv[1:3])
if a.shape != b.shape:
    sys.exit(f"sizes differ: {a.shape} {b.shape}")
d = np.abs(a - b).max(axis=2)
print(f"mean {d.mean():.3f}  max {d.max()}  over 2: {(d > 2).mean():.3%}  over 8: {(d > 8).mean():.3%}  over 32: {(d > 32).mean():.3%}")
Image.fromarray(np.clip(d * 8, 0, 255).astype("uint8")).save(sys.argv[3])
