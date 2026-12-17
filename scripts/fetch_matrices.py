"""Download / verify the SuiteSparse matrix set used by spmv_bench (E23).

Reproduces data/upstream/suitesparse/ from the URLs and SHA-256 recorded in
docs/data-provenance.md.  Existing tarballs are verified, not re-downloaded;
extraction only happens after the checksum matches.

Usage:
  python scripts/fetch_matrices.py            # download missing + verify all
  python scripts/fetch_matrices.py --verify-only
"""
import hashlib
import pathlib
import sys
import tarfile
import urllib.request

HERE = pathlib.Path(__file__).resolve().parent
DEST = HERE.parent.parent / "data" / "upstream" / "suitesparse"

# group, name, tarball SHA-256 (docs/data-provenance.md, 2026-12-16)
MATRICES = [
    ("HB", "bcsstk14", "c991b4801adde149520d18969cf57dc2ed4c1ded7b147f6631f6c9edb2ec84ba"),
    ("HB", "bcsstk16", "576aa9aabde8d766824bc21524284884b2110bd3a384d8f5a95df06a6c60cd3a"),
    ("HB", "bcsstk17", "70657d5cab62f2947e861842013aff43e380bd37205701978016e30412d054e6"),
    ("HB", "bcsstk18", "ebd14190b838f623f7a3ab9c73ff88badc9f9c084b8f12862891929a7bbb8fc8"),
    ("HB", "lock1074", "0ffb182cd8e6aea7401583f5e895fee871e20358076fbe64b698759e9e30f79f"),
    ("Pothen", "barth5", "298a14c5f310fcf6cbcb85eed49701257e9f7d46d4a89e24a4650e9c5a9726a3"),
    ("SNAP", "ca-CondMat", "58069f38f95f7fefbc8948342be144cdc0eb018fb2acf585fe96832b56a16d61"),
    ("SNAP", "web-Stanford", "82558eb3a63146f7c2625e7858ad3bc860e112e77bbad728cd104e7e9bd06815"),
    ("Norris", "torso1", "983dd757ab32cd67928bf4c603c0836fd2ab5eda87c9762c19885561cf50157b"),
]


def sha256(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def main():
    verify_only = "--verify-only" in sys.argv
    DEST.mkdir(parents=True, exist_ok=True)
    bad = 0
    for group, name, want in MATRICES:
        tar = DEST / f"{name}.tar.gz"
        mtx = DEST / name / name / f"{name}.mtx"
        if not tar.exists():
            if verify_only:
                print(f"{name}: MISSING tarball")
                bad += 1
                continue
            url = f"https://sparse.tamu.edu/MM/{group}/{name}.tar.gz"
            print(f"{name}: downloading {url}")
            urllib.request.urlretrieve(url, tar)
        got = sha256(tar)
        if got != want:
            print(f"{name}: SHA MISMATCH got={got}")
            bad += 1
            continue
        if not mtx.exists():
            if verify_only:
                print(f"{name}: sha ok, mtx MISSING")
                bad += 1
                continue
            with tarfile.open(tar, "r:gz") as t:
                t.extractall(DEST)
        print(f"{name}: sha ok, mtx={'ok' if mtx.exists() else 'MISSING'}")
        if not mtx.exists():
            bad += 1
    print("FAIL" if bad else "ALL OK")
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())