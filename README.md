# pocket-dect

A receive-only DECT 6.0 (US, 1920-1930 MHz) identity scanner for a bare ESP32-S3, for the owner's own base and
handsets. It finds bursts, checks the A-field R-CRC and reports each base's identity (RFPI), slot and carrier number.

The long-term aim is off-the-shelf cordless handsets registering to a
pocket-dial SIP PBX with the S3 as the base station. Nothing here
does that, and nothing here transmits.

**State: the receive chain works on a PC against simulated signals. The firmware has never been compiled with
ESP-IDF and has never run on a board. It is not known whether the ESP32-S3 can hear this band at all.**

## Proven, on a PC only

Built with MSVC, against signals from a generator that was written from the ETSI specifications without reading the
receiver (`host/synth/`):

- Five unsynchronised bases, one per carrier, each found with the right RFPI, slot, carrier number and frame position,
  also with the receiver's crystal off by +20 ppm (not told) and -40 ppm (told).
- Noise alone gives no base.
- A single base: 89 % of packets decoded at Eb/N0 12 dB, 99.7 % at 14 dB ([`docs/RESULTS.md`](docs/RESULTS.md)).
- The mask on raw-sample export keeps nothing from the voice field of a packet that did not decode, in simulation
  with no other packet on the air at the same time.
- The command-line decoder reads captured I/Q files, including the firmware's text export converted by
  `tools/iq_plot.py`.
- G.726 at 32 kbit/s matches the ITU-T test sequences (for later voice work; the scanner does not use it).

## Not proven

- Anything on hardware: reception at 1.9 GHz through a 2.4 GHz front end, the analog filter, images, clipping,
  capture timing, console, flash settings.
- That the firmware compiles. CI builds it with ESP-IDF 6.1.1; that workflow has not run yet.
- The CRC against a transmitter. No R-CRC taken off the air was available.
- Processing time. The estimate is about 108 ms per 2.88 ms capture, **over the 100 ms limit** set in
  [`docs/ARCHITECTURE.md`](docs/ARCHITECTURE.md). Stack and memory use are unmeasured.
- Sensitivity on the air. The simulation has no filter, multipath or interference, so real figures will be worse.

Known weak spot: a message carrying a base's slot and carrier number has no identity in it. It is matched by its
carrier and its place in the frame, so with a crystal error of 40 ppm or more (uncorrected) it can be missed. No
simulated row gave it to the wrong base, but two bases sharing a carrier could still be confused. Identities are
still right.

## Can it do two-way voice?

**Not established; do not plan on it.** A prototype over a short or shielded link is plausible on paper. A legal,
sellable US product on a bare S3 module is not a realistic target. The open questions are radio ones that paper cannot
settle: power, sensitivity and emissions at 1.9 GHz, listening continuously enough for call setup and for the FCC's
listen-before-talk rule, and whether a shop handset will register.

- Evidence and gates: [`docs/ARCHITECTURE.md`](docs/ARCHITECTURE.md) sections 2 and 11.
- Analysis with sources: [`docs/research/transmit-feasibility.md`](docs/research/transmit-feasibility.md) and
  [`docs/research/voice-stack.md`](docs/research/voice-stack.md).

For pocket-dial today, a certified DECT base that speaks SIP is the practical route.

## Run the tests

Windows, from Git Bash at the repo root (Visual Studio 2022 Build Tools, CMake, Ninja):

    cmd //c "tools\\hosttest.cmd build-host"

Linux (gcc, CMake; this is what CI does, and it has not run yet):

    cmake -S host -B build-host && cmake --build build-host && ctest --test-dir build-host --output-on-failure

The G.726 conformance part needs the ITU-T test sequences, which are not in the repo. Without them it says it did not
run. To fetch them (checked by SHA-256) and require them:

    python3 components/g726/reference/fetch_itu_vectors.py      # Windows: py -3
    G726_REQUIRE_ITU=1 ctest --test-dir build-host

Decode a capture, and regenerate the simulated results:

    build-host/dect_decode capture.iq
    build-host/dect_sweep > docs/RESULTS.md

## Firmware

    git submodule update --init
    idf.py -C firmware/dect_scan set-target esp32s3 build       # ESP-IDF 6.1.1

Commands and limits are in [`firmware/dect_scan/README.md`](firmware/dect_scan/README.md). The first things to try on
a board, in order, are gates B0 to B2 of the architecture: `selftest`, `envelope` next to the base, then `scan`. Run
`scan` even if `envelope` shows nothing: `envelope` needs more signal.

## Layout

| Path | Contents |
|---|---|
| `components/` | portable C: `dect_phy` (demodulator), `dect_mac` (A field, tracker), `dect_sched` (capture timing, mask), `g726` |
| `firmware/dect_scan/` | the ESP32-S3 application |
| `host/` | signal generator, tests, end-to-end simulation, decoder and sweep tool |
| `tools/` | export-to-I/Q converter, Windows test script |
| `docs/` | architecture, research notes, simulated results |
| `third_party/NoModem/` | pinned submodule; only its `esp_sdr` radio driver is linked |

## Limits

- **Receive only.** The firmware build fails if one of the transmit entry points listed in
  `firmware/dect_scan/no_tx.cmake` is linked. The list is by name, so it covers only what is on it.
  That is not the same as "never radiates": Espressif's closed PHY library is linked, including a function that forces
  the transmitter on, and its calibration may emit RF.
- **No voice.** Only the sync and A fields are used; the voice (B) field is never decoded. Of the A field only identity
  and system information are shown. A raw-sample export of a decoded packet runs two symbols into the B field, and
  packets on other carriers at the same moment are inside the same window.
- **No attacks.** No cipher, key recovery or pairing attacks, here or planned.
- **Your own equipment.** Receiving and recording radio signals is regulated; use this on your own base and handsets.
  Transmitting in this band needs compliance this project does not have. Nothing here is legal advice.

## Licence

GPL-3.0-or-later ([`LICENSE`](LICENSE)). The firmware links `esp_sdr` from
[NoModem](https://github.com/jonathanmuller/NoModem) (GPL-3.0-or-later, based on
[ESPARGOS esp-sdr](https://github.com/ESPARGOS/esp-sdr)) and tables from esp-sdr. The rest of NoModem is AGPL and is
not linked. `esp_sdr` calls an OS layer named `sdr_os`, which is AGPL in NoModem. The one here is rewritten under the GPL
to the same interface, but its author had read the original, so it is not a clean-room implementation. A built image also contains ESP-IDF and Espressif's binary PHY library; whether such an image may be
distributed under the GPL has not been assessed. The ITU-T test sequences are downloaded, not redistributed.
