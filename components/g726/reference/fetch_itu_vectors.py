#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Download the ITU-T G.726 test sequences used by host/tests/g726_test.c.

Usage: py -3 fetch_itu_vectors.py [directory]     (default: host/tests/data/g726_itu)

The sequences are those of G.726 Appendix II as published by ITU-T in its Software Tool Library
repository (github.com/openitu/STL, src/g726/test_data). Their licence is not the one of this
repository, so they are not committed: the directory gets a .gitignore that ignores everything.
Every file is checked against a pinned SHA-256.
"""
import hashlib
import pathlib
import sys
import urllib.request

COMMIT = "cbacae95828179f1238967608e1b91cd515a0261"
BASE = f"https://raw.githubusercontent.com/openitu/STL/{COMMIT}/src/g726/test_data/"
FILES = {
    "i32": "b6455feecb8337d7a5414cc52481d9a4c0a4d84a49d0d4eea629d2250098df83",
    "nrm.m": "61461243c3487b7099ebd38b1d36082127074ccd5af4ebf8d80d05c2268bbc54",
    "ovr.m": "929cc7e3c922b2b456096d676c55b9c8b94150fc92c438e6c0e38e9985eb18f8",
    "ri32fm.o": "d03ad0a83e8cdd1d4120640a7f4e074fcd847c0c8c28110c9afc875e790cefb1",
    "rn32fa.i": "325c9c2824a2cfa566f1a8c7cc7799d5f6e16c7148f7965bc1a264700a873267",
    "rn32fm.i": "173793404161273001ad887b2bf29df5ceca974e50f6b38997715a8be6843769",
    "rn32fm.o": "a07f91c4aa847e18c06a56ed9fbf7b0e8f38b326bfc691979098c12b2c6638d1",
    "rn32fx.o": "189d0a94e97148890593345e363b1b6472bb2c11be36ef9883a8a7c20a0a1d83",
    "rv32fa.i": "68f6e7e57c9e2db8438426f1e39e4e6ce2a3b2eadad3a9988282856740c81cd8",
    "rv32fm.i": "cff0ea4873331ef4adb30e0045c28b0504e9f4963febcd360574a8cdde290753",
    "rv32fm.o": "a74fc28006756029d2e746ea4baf920fdebd7e64dfc57a67d339aab216516a5d",
    "rv32fx.o": "72ba99dd09bb4fbd1a860aea037af86c832d97c077c1e69e2cae02d70662bfd1",
}


def main():
    if len(sys.argv) > 2:
        sys.exit(__doc__)
    root = pathlib.Path(__file__).resolve().parents[3]
    out = pathlib.Path(sys.argv[1]) if len(sys.argv) == 2 else root / "host" / "tests" / "data" / "g726_itu"
    out.mkdir(parents=True, exist_ok=True)
    (out / ".gitignore").write_text("*\n", encoding="ascii")
    for name, want in FILES.items():
        with urllib.request.urlopen(BASE + name, timeout=60) as response:
            data = response.read()
        got = hashlib.sha256(data).hexdigest()
        if got != want:
            sys.exit(f"{name}: SHA-256 {got}, expected {want}")
        (out / name).write_bytes(data)
        print(f"{name}: {len(data)} bytes, SHA-256 ok")


if __name__ == "__main__":
    main()
