#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Regenerate the expected digests of host/tests/g726_test.c with the ITU-T STL codec.

Usage (from a shell with a C compiler): py -3 make_ref_digests.py <empty work dir outside the repo>
Downloads the STL G.726 and G.711 sources at a pinned commit, applies the G.726 Annex A linear
interface to the local copy, compiles g726_ref_digests.c against it (cl or cc) and runs it.
The STL files stay in the work directory: their licence is not the one of this repository.
"""
import hashlib
import pathlib
import shutil
import subprocess
import sys
import urllib.request

COMMIT = "cbacae95828179f1238967608e1b91cd515a0261"
BASE = f"https://raw.githubusercontent.com/openitu/STL/{COMMIT}/src/"
SOURCES = {
    "g726/g726.c": None,
    "g726/g726.h": None,
    "g711/g711.c": None,
    "g711/g711.h": None,
}


def patch_annex_a(text):
    """Add law 'L': uniform 14-bit interface of G.726 Annex A."""
    edits = [
        ("G726_expand (&s, law, &sl);",
         "if (*law == 'L') sl = (short) ((s >> 2) & 16383); else G726_expand (&s, law, &sl);"),
        ("out_buf[j] = sd;",
         "if (*law == 'L') { int so = sr; if (so > 8191) so = 8191; if (so < -8192) so = -8192;"
         " out_buf[j] = (short) (so * 4); } else out_buf[j] = sd;"),
    ]
    for old, new in edits:
        if text.count(old) != 1:
            sys.exit(f"patch anchor not found exactly once: {old}")
        text = text.replace(old, new)
    return text


def main():
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    work = pathlib.Path(sys.argv[1]).resolve()
    work.mkdir(parents=True, exist_ok=True)
    here = pathlib.Path(__file__).resolve().parent
    for name in SOURCES:
        with urllib.request.urlopen(BASE + name, timeout=60) as response:
            data = response.read()
        print(f"{hashlib.sha256(data).hexdigest()}  {name}")
        (work / pathlib.PurePosixPath(name).name).write_bytes(data)
    codec = work / "g726.c"
    codec.write_text(patch_annex_a(codec.read_text(encoding="latin-1")), encoding="latin-1")
    for name in ("g726_ref_digests.c", "g726_ref_inputs.h"):
        shutil.copy(here / name, work / name)
    if shutil.which("cl"):
        build = ["cl", "/nologo", "/O2", "/Fe:ref.exe", "g726_ref_digests.c", "g726.c", "g711.c"]
    else:
        build = ["cc", "-O2", "-o", "ref.exe", "g726_ref_digests.c", "g726.c", "g711.c"]
    subprocess.run(build, cwd=work, check=True)
    subprocess.run([str(work / "ref.exe")], cwd=work, check=True)


if __name__ == "__main__":
    main()
