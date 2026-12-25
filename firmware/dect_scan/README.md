# dect_scan

Receive-only DECT 6.0 identity scanner for a bare ESP32-S3, for the owner's own base and handsets.

**State: builds with ESP-IDF 6.1.1 in CI, never run on a board.** The portable parts are tested on the host
(`tools\hosttest.cmd`). Stack size and memory use are unmeasured. Processing time is estimated at about 108 ms per
capture, over the 100 ms limit of `docs/ARCHITECTURE.md` gate B0: measure it with `selftest` and `stats`.

Set the board's crystal correction with `xtal set <ppb>` before relying on slot numbers: identities are found with a
large error, but slot information can then be missing (`docs/RESULTS.md`).

Build (ESP-IDF 6.1.1, submodules checked out):

    idf.py -C firmware/dect_scan set-target esp32s3 build

The console is the S3's native USB port (USB-Serial-JTAG). Boards that only bring out a UART bridge are not
supported.

| Command | Does |
|---|---|
| `selftest` | decodes an embedded packet without starting the radio and prints cycle counts |
| `scan [s]` | sweeps the whole 10 ms frame and lists the bases heard |
| `watch [s]` | follows the first base heard and prints each packet; needs a `scan` first |
| `envelope [spans]` | where the energy is in the frame: power only. It needs more signal than `scan`, so an empty result does not mean nothing can be decoded |
| `export` | one capture as masked raw I/Q, for `tools/iq_plot.py` and `host/tools/dect_decode` |
| `xtal [set <ppb> \| clear]` | crystal correction, kept in NVS |
| `gain <-1..82>`, `lpf <-1..63>` | radio settings (gain is a table index, not dB; -1 is automatic) |
| `stats` | counters, heap, unused stack |

The radio starts at the first command that needs it.

**"No transmit code linked" is not "never radiates".** The build fails if one of the transmit entry points
listed in `no_tx.cmake` is linked, but the closed PHY library stays, including `force_txon_mode`, and its calibration
may emit RF.

**What `export` can contain.** Raw samples leave the board only through `dect_mask_read()`. A decoded packet
keeps its preamble, S and A fields and two symbols after them. Energy that did not decode keeps 1280 samples
(80 us) from where it rose above the noise floor, which ends before the B field and drops the last few A-field
bits. Packets that overlap in time on different carriers cannot be separated.

From upstream only `third_party/NoModem/components/common/esp_sdr` (and the headers it takes from
`third_party/esp-sdr`) is linked. `components/sdr_os` here replaces upstream's AGPL layer of the same name.
