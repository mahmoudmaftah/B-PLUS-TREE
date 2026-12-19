"""Convert SIFT-1M to the flat files read by filtered_search.

Download http://ann-benchmarks.com/sift-128-euclidean.hdf5 first, then run
    python bench/prepare_sift.py sift-128-euclidean.hdf5 OUTPUT_DIR
Needs h5py and numpy.
"""
import pathlib
import sys

import h5py
import numpy as np

if len(sys.argv) != 3:
    sys.exit(__doc__)
out = pathlib.Path(sys.argv[2])
out.mkdir(parents=True, exist_ok=True)
with h5py.File(sys.argv[1], "r") as f:
    for source, target in (("train", "base.bin"), ("test", "query.bin")):
        data = np.asarray(f[source], dtype="<f4")
        with open(out / target, "wb") as g:
            np.array(data.shape, dtype="<i4").tofile(g)
            data.tofile(g)
        print(target, data.shape)
