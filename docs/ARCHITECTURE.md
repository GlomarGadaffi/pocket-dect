# pocket-dect architecture

Written 2026-12-24. Nothing described here has run on a board and no firmware has been compiled. Gates G0 to G2 of
section 10 pass on the host (MSVC); simulated sweeps are in [`RESULTS.md`](RESULTS.md).

Labels: **[sourced]** read in the cited text or code, **[calc]** arithmetic, **[sim]** the throwaway simulation of
section 5.4, **[estimate]** a guess to be measured, **[claimed]** a third party's report.

Research notes with fuller citations: [`research/phy-mac-spec.md`](research/phy-mac-spec.md),
[`research/radio-limits.md`](research/radio-limits.md), [`research/voice-stack.md`](research/voice-stack.md),
[`research/transmit-feasibility.md`](research/transmit-feasibility.md). Where they disagree with this file, this file
is the later reading.

`NoModem/` below means `third_party/NoModem/` (commit `9d2c0de`).

## 1. Goal and scope

**This repo delivers a receive-only DECT 6.0 identity scanner** for the owner's own base and handsets on a bare
ESP32-S3: find bursts, check the R-CRC, report the base identity (RFPI) and its broadcast system information.

The long-term aim (handsets registering to a pocket-dial SIP PBX with the S3 as base) is **not** a deliverable of
this repo's current plan. It is a separate decision behind the gates of section 11.

Limits that every module follows:

- Firmware links no transmit code (checked at build time). Host code may generate bursts.
- Only the S field and the A field are used. The B field is never decoded. A raw-sample export of a decoded packet
  runs two symbols past a63 (margin for the filters: with one symbol less, the masked copy of a weak packet no longer
  decoded in simulation), and packets that overlap in time on different carriers cannot be separated (section 8).
- Of the A-field tails only NT (identity) and QT (system information) are kept.
- No cipher attacks, key recovery or pairing attacks.
- GPL-3.0-or-later. From upstream only `esp_sdr` and `third_party/esp-sdr` are linked.

## 2. Is two-way voice feasible?

**Not established. Do not plan on it.** A lab prototype over a short or shielded link is plausible; a legal,
sellable US product on a bare S3 module is not a realistic target.

| Evidence | For or against |
|---|---|
| [ESP-DECT](https://github.com/ESP-DECT/esp-dect) says it registers a GAP handset to a bare S3 and carries G.726 calls both ways [claimed; README read 2026-12-24] | for |
| The same README: one handset model (Gigaset A415), EU band, US band "never transmitted", no encryption, one handset, some incoming SIP audio broken, 5 to 10 m at the lowest gain. Not reproduced or audited here. AGPL-3.0 | limits the above |
| One duplex slot pair is 5 ms apart; upstream reports a 200 to 250 us turnaround (`NoModem/components/tower/enb/m4/enb_m4.c:29`) [claimed] | for |
| Whether US handsets register to a non-vendor base: unknown | open |
| 47 CFR 15.323(c)(1) asks for 10 ms of monitoring before transmitting; NoModem's gapless capture is 2.88 ms. Upstream ESP-SDR has a ring capture that is not integrated here | open |
| Emission mask, output power and sensitivity at 1.9 GHz: unmeasured | open |
| The radio cannot run Wi-Fi at the same time, so the PBX link needs wired Ethernet or a second chip | cost |
| Certification is required before marketing (47 CFR 15.305) | against a product |

For pocket-dial today, a certified DECT base that speaks SIP is the practical route [estimate].

## 3. Contradictions and gaps resolved

1. **Frame-rate stability, 50 or 10 ppm.** Both are in 15.323(e): 50 ppm for one duplex link per carrier, 10 ppm
   when a device multiplexes several links on a carrier. A DECT base is the second case. [sourced:
   [eCFR 2026-12-18](https://www.ecfr.gov/current/title-47/chapter-I/subchapter-A/part-15/subpart-D/section-15.323)]
2. **Carrier stability.** 15.323(f) is stability "over 1 hour or the interval between channel access monitoring",
   not absolute accuracy. [sourced: same]
3. **US carriers.** The phy-mac note had them from implementation source only. ETSI TS 102 497 V1.2.1 clause 5.1
   lists 1921.536, 1923.264, 1924.992, 1926.720 and 1928.448 MHz. [sourced:
   [TS 102 497](https://www.etsi.org/deliver/etsi_ts/102400_102499/102497/01.02.01_60/ts_102497v010201p.pdf)]
4. **I/Q order.** NoModem says Q is the low field, checked against a known carrier
   (`NoModem/components/common/esp_sdr/include/esp_sdr/esp_sdr_rx.h:85`); ESP-SDR's description says the opposite.
   We follow the code we link. Its LTE decoder reports cells at 1862.5 MHz (`NoModem/README.md:189`), which a
   mirrored spectrum would not allow [inference]. Still verified on the bench (gate B2).
5. **What an inverted spectrum does.** Besides inverting the bits (so a base looks like a handset) it mirrors the
   carriers about the LO: index 0 and 3 swap, 1 and 2 swap, 4 disappears [calc]. The tracker counts the bit
   signature (`inverted_spectrum`).
6. **Energy detection before channelising** (radio-limits section 6) is dropped. Detection on the 16 MHz capture
   sees about 9.7 dB more noise than one 1.728 MHz channel [calc]. Capture-then-process leaves time to channelise
   every sample.
7. **Coverage** only needs the S and A fields (96 symbols, 83 us), not a whole P32 packet (368 us), because the B
   field is never used.
8. **Licence.** `esp_sdr` requires `sdr_os` (`NoModem/components/common/esp_sdr/CMakeLists.txt:5`), which is
   AGPL. We link our own GPL `sdr_os`, holding what `esp_sdr` calls. The names and signatures are dictated by
   `esp_sdr` and so are the same as upstream's. A first version followed upstream's header closely and was
   rewritten; whoever rewrote it had read upstream's files, so it is not a clean-room implementation.
   `board_xtal`, `scan.c`, `lab_shell.c` and `apps/` are not linked either.
9. **Continuous capture.** NoModem's API stops at 46080 samples. ESP-SDR's ring capture exists upstream (GPL) and
   is not used by the scanner.

## 4. Frequency and time plan

LO at 1924.128 MHz, 16 MS/s complex. `esp_sdr_set_freq(1924)` with `esp_sdr_fofs_khz = 128` (a private global,
`NoModem/components/common/esp_sdr/src/esp_sdr.c:29`, which upstream apps also declare `extern`).

| Index | Carrier number | MHz | Offset from LO (kHz) | Mirror image lands on |
|---|---|---|---|---|
| 0 | 23 | 1921.536 | -2592 | index 3 |
| 1 | 24 | 1923.264 | -864 | index 2 |
| 2 | 25 | 1924.992 | +864 | index 1 |
| 3 | 26 | 1926.720 | +2592 | index 0 |
| 4 | 27 | 1928.448 | +4320 | no carrier |

No carrier sits on the DC offset. At 864 kHz from it, though, the channel filters reject DC (LO leakage) by only
about 10 dB [calc, from `components/dect_phy/gen_tables.py`], so `dect_phy` subtracts each capture's mean of I and Q
before mixing, and the energy windows of the export mask take block power about that mean. Signals near 1940.128 MHz (US PCS downlink) fold onto the centre in the 16 MS/s
mode; the analog filter's rejection there is unmeasured.

## 5. Budgets

### 5.1 Coverage [calc]

- Frame 160000 samples, slot 6666 2/3, symbol 13.889, S+A 1333.
- Captures of 46080 samples start at 0, 2.5, 5.0 or 7.5 ms (40000-sample steps) into a frame.
- With 64 samples of margin at each end, one capture holds every packet whose p0 falls in a 44619-sample window.
  Four windows 40000 apart cover the frame with 4619 samples (289 us) to spare.
- The next capture starts (k + 1/4) frames after the previous one. 4k+1 is odd, so with steady k each phase sees all
  16 frames of a multiframe. With the processing time of 5.2, k = 12: a sweep of four takes 490 ms and all 64
  phase/frame pairs take 7.8 s. So the QT message (frame 8 only) from a base that stays on its slot is expected within
  8 s; NT comes much sooner.

### 5.2 CPU per capture [estimate, to be measured at B0]

A count of the operations in `components/dect_phy/src/dect_phy.c` times assumed costs per operation in plain C, for
46080 samples and five carriers:

| Work | Cycles |
|---|---|
| Mix | 4.6 M |
| Decimate | 1.8 M |
| Resampling filter | 9.6 M |
| Discriminator | 5.3 M |
| Sync search | 4.6 M |
| Total | 26.0 M, about 108 ms at 240 MHz |

The total leaves out the one pass that takes the capture's mean: at an assumed 8 cycles a sample, about 2 ms more.

Gate: at most 100 ms per span on the board, else process fewer carriers per capture. **The estimate is over the
gate.** The options are SIMD for the filter, fewer carriers per capture, or a longer gate (the scheduler accepts any
processing time; it only sweeps more slowly).

### 5.3 Memory

| Item | Bytes | Note |
|---|---|---|
| Radio dump banks `0x3FCB0000..0x3FCE0000` | 196608 | reserved by `esp_sdr.c:24` [sourced] |
| Room below the banks for IRAM code, data, bss | about 163840 | assumes data RAM starts at `0x3FC88000`; the linker assert in `radio_guard.ld` decides |
| `dect_phy_t` | 24576 | static |
| `dect_tracker_t` | 4096 | static |
| Burst list (64), mask windows (64), export line buffer | about 6200 | static |

Ours is about 35 KB of static RAM. The capture is processed in place in the banks; there is no second copy.
No heap use after init. Stack sizes are set from measured high-water marks.

### 5.4 Sensitivity and link

[sim] A pure-Python model (not in the repo): 4 samples per symbol, GFSK BT 0.5, deviation 288 kHz, white noise,
17-tap windowed-sinc low-pass (600 to 800 kHz), frequency discriminator, perfect symbol timing, offset taken from
the known S field. Share of packets with S and A correct:

| Eb/N0 (dB) | 12 | 14 | 16 to 17 |
|---|---|---|---|
| offset 0 to 100 kHz | 0.83 to 0.86 | 0.96 to 0.99 | 0.999 to 1.000 |
| offset 150 kHz | | 0.97 | 0.999 |

The model is optimistic (perfect timing, floating point), so the host gate sits 3 dB higher: at least 90 % at
17 dB and 99 % at 20 dB.

| Link [calc] | |
|---|---|
| Noise in one symbol-rate bandwidth | -174 + 60.6 = -113.4 dBm |
| Sensitivity at Eb/N0 17 dB, noise figure 10 / 20 dB | -86 / -76 dBm (noise figure unknown) |
| Free-space loss at 3 m, 1924 MHz | 47.7 dB |
| Base at an assumed +20 dBm peak, 3 m, 0 dBi | about -28 dBm |

That leaves tens of dB even with a 2.4 GHz antenna badly matched at 1.9 GHz. Reception close to the base is likely;
clipping at short range is the more probable first problem, hence an adjustable fixed gain.

### 5.5 Frequency error [calc]

S3 crystal 10 ppm is 19 kHz; a base at ETSI's limit is 50 kHz. Together 70 kHz; design and test for 100 kHz. Symbol
clock error over 96 symbols is negligible. A DECT base is too loose a reference to calibrate the S3 from: report the
offset, never store it automatically.

## 6. Data flow

```
            firmware (core 1, one task)                                     host
 dect_sched --at_cycles--> esp_sdr span capture (banks, up to 5 segments)    dect_synth --> words
                                |  dect_capture_t                                |
                                v                                                v
                           dect_phy_process  -->  dect_burst_t[]  <---------- same code
                                |                      |
        dect_mask_windows <-----+                      |  + dect_sched_time(t0, start_sample)
                |                                      v
          dect_mask_read                          dect_obs_t[] --> dect_tracker_add --> dect_base_t[]
                |                                                   (dect_mac_parse inside)
          serial export --> tools/iq_plot.py --> .iq file --> host/tools/dect_decode
```

One task owns radio, processing and console, so there is no shared mutable state. Span words are read after the
capture has ended and are overwritten by the next capture.

## 7. Modules

Headers are frozen interfaces. A change goes through whoever integrates, not through one side alone.

| Module | Header(s) | Implementation and tests (owner) | May depend on |
|---|---|---|---|
| dect_common | `components/dect_common/include/dect_common.h` | header only (frozen) | nothing |
| dect_synth | `host/synth/include/dect_synth.h` | `host/synth/src/`, `host/tests/dect_synth_test.c` | dect_common, libm |
| dect_phy | `components/dect_phy/include/dect_phy.h` | `components/dect_phy/src/`, `host/tests/dect_phy_test.c`, `host/tests/dect_e2e_test.c` | dect_common |
| dect_mac | `components/dect_mac/include/{dect_mac,dect_tracker}.h` | `components/dect_mac/src/`, `host/tests/dect_mac_test.c` | dect_common |
| g726 | `components/g726/include/g726.h` | `components/g726/src/`, `host/tests/g726_test.c` | nothing |
| dect_sched | `components/dect_sched/include/{dect_sched,dect_mask}.h` | `components/dect_sched/src/`, `host/tests/dect_sched_test.c` | dect_common, `dect_burst_t` |
| firmware | | `firmware/dect_scan/`, every `components/*/CMakeLists.txt` (ESP-IDF), `tools/iq_plot.py`, `host/tools/dect_decode.c` (dect_scan_fw) | all of the above except dect_synth |

Contract points that the headers state and the tests enforce:

- **Units.** Time in 16 MS/s ticks; frequency in Hz; power in input LSB squared; A field as 8 bytes, a0 first in
  bit 7.
- **Buffers.** Caller-provided. Callees keep no pointer after returning.
- **Errors.** `dect_status_t`; nothing is written on a bad argument; `DECT_E_FULL` leaves the first results.
- **Independence.** dect_synth is written from the specification without reading the receiver. Protocol constants
  are deliberately absent from `dect_common.h`, so each side states them itself.
- Project headers are included with quotes (`#include "dect_phy.h"`): the host build finds link dependencies that
  way.

### 7.1 Host build

`host/CMakeLists.txt` globs modules, tests and tools; nobody edits it to add one. Run
`cmd //c "tools\\hosttest.cmd build-<label>"` from Git Bash. While modules are half written, set
`DECT_ONLY=dect_mac` (or several, comma separated) so only those tests and the libraries they include are built.
Test data goes in `host/tests/data/` (`DECT_TESTDATA_DIR`). Tests are plain programs: exit 0 is a pass.

The code must build with MSVC (`/W4 /WX`) and GCC (`-Wall -Wextra -Werror`). Only MSVC is available locally.

`dect_e2e_test.c` and the sweep tool `host/tools/dect_sweep.c` share the simulation in `host/tests/e2e_sim.h`.
Besides G2 the test runs five bases on five carriers (also with a crystal off by +20 and -40 ppm), noise alone, the
export mask over simulated captures, and `dect_decode` over the resulting files.

## 8. Firmware contract

ESP-IDF 6.1.1, target esp32s3, built only in GitHub Actions. Radio settings start from those upstream calibrated
against (`NoModem/components/modem/lte_netif/sdkconfig.lte`): 240 MHz, 1 kHz tick, full RF calibration,
`CONFIG_ESP_PHY_ENABLE_CERT_TEST`, PLL tracking disabled, USB-Serial-JTAG console.

- `EXTRA_COMPONENT_DIRS` names `NoModem/components/common/esp_sdr` alone (not `components/common`) and the repo's
  `components/`.
- **`sdr_os`** (in `firmware/dect_scan/components/sdr_os/`, header `sdr_os.h`) must provide what the four `esp_sdr`
  sources use, including the transmit file they compile: `sdr_mutex_t`, `SDR_MUTEX_DEFINE`, `sdr_mutex_lock`,
  `sdr_mutex_unlock`, `sdr_cycles32`, `sdr_cycles64` (64-bit, per core), `sdr_cycles_per_sec`, `sdr_us_to_cycles`,
  `sdr_cycles_to_us`, `sdr_wait_cycle`, `sdr_busy_wait_us`, `sdr_uptime_ms`, `sdr_irq_state_t`, `sdr_irq_mask`,
  `sdr_irq_restore`, `SDR_NOINLINE`, `SDR_LOGE`, `SDR_LOGI`, and the macros `BIT`, `GENMASK`, `FIELD_GET`,
  `FIELD_PREP`, `MIN`, `MAX`, `ARRAY_SIZE`, `ALWAYS_INLINE`, `IRAM_ATTR`.
- **Start:** `esp_sdr_set_freq_corr_ppb(stored)`, set `esp_sdr_fofs_khz = 128`, `esp_sdr_init()`,
  `esp_sdr_set_freq(1924)`, filter code 48, fixed gain 40. Check every return.
- **Crystal:** our own NVS code using upstream's namespace `board` and key `xtal_ppb`
  (`NoModem/components/common/board_xtal/include/board_xtal.h:2`), so a value measured by upstream's `cell_scan`
  is picked up. Write flash only while the radio is idle.
- **Console:** `selftest`, `scan [seconds]`, `watch`, `envelope`, `export`, `xtal [set <ppb> | clear]`,
  `gain <n>`, `lpf <code>`, `stats`. `selftest` runs phy and mac on an embedded synthetic burst (A field
  `6E 00 4E B4 BD 50 8A 9E`, made by a script that does not use the receiver) in low-level pseudo-random noise,
  because `dect_phy` takes a shortcut on exact zero samples, and prints cycle counts.
- **Export** is text, so that dropped bytes are visible:
  `DECTIQ1 rate=16000000 lo_hz=1924128000 count=<n>`, then lines `D <first sample> <up to 16 words as 8 hex digits>`
  (all-zero lines may be omitted), then `END crc32=<CRC-32 of all count words, little-endian>`. Words come only
  from `dect_mask_read`. `tools/iq_plot.py` (standard library only) checks the CRC and writes the `.iq` file of
  `dect_common.h`.
- **What the mask keeps.** For a packet with a good R-CRC, `[p0 - 240, p0 + 1361)`: preamble, S, A and two symbols.
  For energy that did not decode, 1280 samples from the block where it rose above twice the quietest block, which
  ends before symbol 96. It works on the wideband signal, so another carrier's B field that is on the air at the
  same moment is inside the window.
- **Span length.** `esp_sdr_rx_capture_span_at` returns the count asked for plus however late the last bank switch
  was (read from `esp_sdr_rx_span.c`, not observed). `main/capture_clip.h` cuts it to 46080.
- **No transmit:** a post-link check in the style of `NoModem/apps/cell_scan/no_tx.cmake`. It fails on any symbol
  starting `esp_sdr_tx_`, `esp_sdr_dac_`, `force_tx_gain`, `esp_wifi_80211_tx`, `esp_wifi_start` or
  `esp_bt_controller_`, on the RF certification transmit functions that `CONFIG_ESP_PHY_ENABLE_CERT_TEST` links
  (`esp_phy_wifi_tx`, `esp_phy_wifi_tx_tone`, `esp_phy_ble_tx`, `esp_phy_bt_tx_tone`, `esp_phy_tx_contin_en`,
  `bt_tx_tone`, `tx_contin_en`;
  [`esp_phy_cert_test.h`](https://github.com/espressif/esp-idf/blob/v6.1.1/components/esp_phy/include/esp_phy_cert_test.h)),
  on librftest's own transmit functions, which firmware code can call without those wrappers (`wifiscwout`,
  `wifitxout`, `wifitxout_func`, `esp_tx_func`, `esp_tx_func_org`, `WifiTxStart`, `tx_a_frame`, `tx_data_frame`,
  `test_tx_frame`, `trig_tx_frame`, `tx_cont_cfg`, `force_txtone`, `force_ble_tx_gain`, `test_txtone_pwr`,
  `get_rx_tone_pwr`; read with `nm` from the esp32s3 `librftest.a` of ESP-IDF 6.0.2, the 6.1.1 library not read),
  and also fails if `esp_sdr_rx_capture_span_at` is absent (so an empty symbol list cannot
  pass). It is a list of names, tested on the host against made-up symbol lists (`host/tests/check_no_tx.cmake`).
  Whether a vendor object drags in `force_tx_gain` is unknown until the first link.
- **What the gate does not prove.** `force_txon_mode` stays linked, and the closed PHY's calibration may emit RF.
  "No transmit code linked" is not "never radiates"; the README must say so.

## 9. Test strategy

Expected values come from the specification, from bytes captured from a real base
(`research/phy-mac-spec.md` section 11), or from an independent implementation. Never from the code under test.

| Test | Passes when |
|---|---|
| synth | S field bits are `0xAAAAE98A` (base), `0x55551675` (handset); header `6E`, tail `00 4E B4 BD 50` gives CRC `8A 9E`; packet length 420 (+4 Z, +16 preamble); the spectrum of a rendered packet is centred on each carrier's literal offset; deviation on a run of equal bits within 259 to 403 kHz; measured noise sigma within 5 %; words stay in range; same absolute sample renders identically from two windows |
| mac | the vectors of section 11; complemented codeword fails; RFPI `00 4E B4 BD 50` is class A, EMC `0x04EB`, FPN `0x097AA`, RPN 0; QT `8E 0A 03 FF 02 07` gives SN 10, CN 2, PSCN 7; 10^6 random A fields: no fault, CRC passes between 1 and 60 times; CT, MT, PT tails come back zero; TA 010 with BA not 111 is an identity tail, from a base only (EN 300 175-3 table 7.1) |
| tracker | confirm needs 2; duplicate across carriers keeps the stronger; QT before and after its NT associates; a QT never goes to a base last heard on another carrier; full table behaves as stated; 10^6 random observations stay in bounds |
| phy | gates P1 to P9 below, using its own minimal modulator so it does not wait for synth |
| sched | every packet position (steps of 16 samples over a frame) lies in a capture window; for k = 1..20 all 64 phase/frame pairs within 64 captures; 10 ppm correction moves a start by 24 cycles per frame; time conversion round trips |
| mask | every sample outside the stated windows is zero; a capture starting mid-packet opens no window there; noise only gives no window; a long steady carrier gives at most one; an undecoded packet keeps nothing from 1333 samples after its first sample. Envelope: DC (40, -40) with a packet of amplitude 20, 30 or 40 gives one run; noise with DC gives none |
| g726 | ITU-T test sequences if they can be obtained legally, else bit comparison against an independent implementation's output, labelled as such; G.711 anchors `0xFF`=0, `0x80`=32124, `0x00`=-32124 |

Phy gates (amplitude 100 LSB, noise from `sigma = a * sqrt(13.889 / (2 * 10^(EbN0/10)))`, random timing phase):

| Gate | Condition | Pass |
|---|---|---|
| P1 | 17 dB, offsets within 100 kHz, clock within 35 ppm | at least 90 % of 500 packets with all 64 A bits right |
| P2 | 20 dB, same | at least 99 % |
| P3 | noise only, 50 spans, sigma 40 | no CRC-good packet, at most 5 reports |
| P4 | amplitude 700 (clipped), no noise | at least 99 % |
| P5 | neighbouring carriers at once, equal; then one 15 dB stronger, 20 dB Eb/N0 on the weak one | both decoded; weak at least 90 % |
| P6 | 20 dB, DC (40, -40), I/Q error 1 dB and 5 degrees | at least 99 % |
| P7 | 20 dB | start within 8 samples, offset within 20 kHz, power within 2 dB |
| P8 | the same capture split into 5 segments | identical results |
| P9 | packet with p0 at least 64 samples in, A field ending at least 64 before the end | reported |
| DC | 20 dB, DC (40, -40), amplitude 40 and 20, carriers 1 and 2 | at least 99 % |
| Images | I/Q error up to 3 dB and 10 degrees, or clipping (amplitude 900 and 2000); then I and Q exchanged | `inverted_spectrum` 0; with I and Q exchanged, at least 99 of 100 counted |

A test that fails a gate reports the measured number. A gate is not loosened without saying so here.

## 10. Roadmap

| Stage | What | Pass | Fail means |
|---|---|---|---|
| G0 | synth | synth test row above | fix before anything relies on it |
| G1 | phy, mac, tracker, sched, mask, g726 | their rows and P1 to P9 | fix the module |
| G2 | end to end on the host (`dect_e2e_test.c`): synth renders a base (NT every frame on slot 2, carrier index 3; QT static with SN 2, CN 26 in frame 8 of 16) and a handset on slot 14, at 20 dB; 64 captures taken at `dect_sched` times; phy, then tracker | exactly one base, confirmed, RFPI `00 4E B4 BD 50`, static info SN 2 CN 26, anchor within 16 ticks of truth | receive chain not proven |
| F1 | firmware in CI | builds on IDF 6.1.1, no_tx check and `radio_guard.ld` asserts pass | not flashable |
| B0 | on the board, radio untouched: `selftest` | RFPI printed; under 100 ms per span equivalent | optimise or cut carriers |
| B1 | base close, eco mode off, a handset call up: `envelope` | bursts repeating every 10 ms that vanish when the base is unplugged, at some gain and filter setting | go on to B2 all the same: an empty `envelope` alone decides nothing. **No-go for the project** (the S3 does not hear this band) only if `scan` also finds no CRC-good packet at any gain and filter setting |
| B2 | `scan` | the same RFPI, CRC good, at least twice in 10 s, gone when the base is unplugged; CN equals 23 + carrier index; `inverted_spectrum` = 0 | export masked I/Q and debug on the host; if inverted, swap I and Q in the phy input |
| B3 | range | RFPI within 10 s at 5 m through one wall | usable only at short range: say so in the README |
| B4 | crystal and temperature | offset stays within 100 kHz from cold to warm | add calibration |

B1 to B4 are receive only and need the owner and hardware; no agent touches a board.

`envelope` needs more signal than `scan`, because it detects power over the whole 16 MHz: a block (10 us) must reach
4 times the quietest one, both measured about the capture's mean so that LO leakage does not count. Simulated (one
base packet of amplitude 100 per capture, white noise, 100 captures per step, a scratch harness that is not in the
repository): it showed the packet in 0 of 100 captures at 13 dB Eb/N0, 45 at 14 dB and 100 at 15 dB, while the
demodulator read it in 61 at 10 dB and 96 at 13 dB. Real noise and interference on the board are unknown.

## 11. Gates before any voice work (outside this repo's current plan)

Each needs the owner's decision, and a failure stops the work.

| Gate | Question |
|---|---|
| V1 | Which handsets, and what do they require to register? Owner accepts or rejects implementing DSAA from public descriptions |
| V2 | Can the S3 receive continuously enough to meet 15.323(c) monitoring and to hear call setup? |
| V3 | Cabled and shielded only: power, spectrum, spurious emissions, timing jitter |
| V4 | Legal route: home-built (15.23, rules still apply) or certification |

## 12. Not verified

- Anything on hardware: reception at 1920-1930 MHz, filter, images, timing, CPU cycles, memory map.
- Any R-CRC from the air (the public sample capture stores zeros there).
- What a US base broadcasts for RF band, carrier number and carrier availability.
- Behaviour of consumer eco modes. Bench tests turn them off.
- That the span's segments are laid out as `esp_sdr_rx_span.c` reads (the engine's write position restarting near
  zero is what keeps them to five).
- ESP-DECT's claims.
- That the linker drops all transmit code from our image.
