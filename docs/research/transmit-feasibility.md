# Can a bare ESP32-S3 be a DECT 6.0 base station? Transmit feasibility (paper analysis)

Written 2026-12-24. Nothing here was run on a board: no transmission, no capture, no bench
measurement. This is not legal advice and it does not authorise transmitting.

## How to read the evidence labels

- **[reg]** text of 47 CFR, retrieved from the eCFR API, issue date 2026-12-01.
- **[ETSI]** a published ETSI standard (versions under Sources).
- **[code]** read in the pinned upstream, `third_party/NoModem` at `9d2c0de`. A comment there
  that reports a figure is upstream's claim; it was not re-measured.
- **[calc]** arithmetic done for this note.
- **[assumed]** an estimate or interpretation with no source. Treat it as open.

Paths below are under `third_party/NoModem/`. `sdr/` means `components/common/esp_sdr/`.

## Summary

Two-way voice for one handset: **unknown, leaning marginal**. The digital timing looks workable.
The open gates are analog RF at 1.9 GHz (power, sensitivity, emissions), continuous listening for
call setup, and whether a shop-bought handset will register. None can be settled on paper.
Transmitting over the air also has a legal gate that this project has not passed.

| Item | Verdict |
|---|---|
| RX to TX turnaround, one duplex slot pair 5 ms apart | feasible (unmeasured here) |
| TX and RX in adjacent slots (several bearers) | infeasible with the current driver calls |
| Burst timing jitter (under 1 us) | feasible (unmeasured at the antenna) |
| Retuning between the five US carriers | feasible |
| Frequency accuracy (10 ppm or better) | marginal |
| GFSK synthesis on the 40 MS/s DAC | feasible |
| Transmit spectrum and spurious emissions | unknown; marginal at best without an external filter |
| Transmit power at 1.9 GHz | unknown |
| Receive sensitivity at 1.9 GHz | unknown |
| Listen-before-talk measurement | marginal |
| Listening for handset-initiated setup | marginal |
| Bank and static memory | marginal |
| CPU with voice for one handset | feasible (estimate only) |
| SPI Ethernet sharing the chip | feasible, with rules |
| Off-the-shelf handset registration | unknown |
| Legal to sell or ship as a kit without certification | infeasible |

## What DECT and the FCC ask of the timing

- 10 ms frame, 24 slots, 1.152 Msymbol/s; the base normally sends in slots 0-11 and the handset in
  12-23; slot k pairs with k+12, 5 ms later [ETSI 300 175-2 cl. 4.2.1].
- A telephony packet (P32) is 420 or 424 symbols, 368 us, in a 416.7 us slot [ETSI cl. 4.4.2, calc].
- US carriers: 1921.536, 1923.264, 1924.992, 1926.720, 1928.448 MHz [ETSI Annex F, RF band 00001,
  c = 23 to 27].
- Base packet jitter under +/-1 us against its own reference timer, +/-0.1 us within a packet
  [ETSI cl. 4.2.3]. A handset transmits within +/-2 us of the timing it took from the base [cl. 4.2.4].
- Transmit power rises and falls within 10 us, and idle output is under 20 nW from 27 us after a
  packet [ETSI cl. 5.2].
- At 240 MHz a frame is 2,400,000 CPU cycles and a slot exactly 100,000 [calc].

## Turnaround: feasible for one pair, not for adjacent slots

- One handset needs TX in slot k and RX in slot k+12. The gap after a packet is about 4.6 ms [calc].
- Defaults are too slow for anything tighter: each switch retunes and settles 3000 us
  (`sdr/src/esp_sdr_priv.h:128`). The full VCO search is about 1.15 ms (`sdr/src/esp_sdr.c:62`).
- With "fast-lock" (cached PLL words) and a 20 us settle, upstream's LTE test cell reports a turn
  of 200..250 us (`components/tower/enb/m4/enb_m4.c:29`, `:32`) [code].
- That fits 4.6 ms about eighteen times over. It does not fit the 48.6 us left between a P32
  packet and the next slot [calc]. So the base cannot transmit in one slot and receive in the next.
  This bites at slots 11/12 and with a second bearer. DECT lets a base advertise "blind" slots it
  cannot serve [ETSI 300 175-3, cl. 7.2.4.3]; whether handsets cope with this base's blind map is
  untested [assumed].
- A TX session takes a mutex and its calls may sleep (`sdr/include/esp_sdr/esp_sdr.h:5`). One task
  must own the radio and schedule it by cycle count.

## Burst timing jitter: feasible on paper

- `esp_sdr_tx_fire_frame()` puts the first sample at a chosen CPU cycle, using an exact wait with
  interrupts masked (`sdr/src/esp_sdr_tx.c:243` onwards). Its resolution is 4.2 ns [code, calc].
- Upstream states that the stream's slots last an exact number of CPU cycles
  (`sdr/include/esp_sdr/esp_sdr_tx.h:60`), so CPU and DAC clocks appear coherent [code]. That gives
  the 0.1 us in-packet limit if true.
- No jitter figure measured at an antenna was found. Required measurement: scope or second SDR,
  thousands of frames, with Ethernet traffic running.
- The FCC limit, 25 us between consecutive transmissions, is far looser [reg 15.323(e)].
- The API fires three banks of at least 256 samples each. A P32 packet at 40 MS/s is 14,722
  samples and fits one 16,380-sample bank; the other two would carry ramp-down zeros [calc]. The
  84-cycle seams (`esp_sdr_tx.h:51`) must fall outside the packet.

## Retuning: feasible, with one driver limit

- **Fast-lock holds four profiles** (`sdr/src/esp_sdr.c:63`) and there are five US carriers. A
  fifth carrier silently falls back to the slow path. Options: use four carriers, fix the table in
  our own copy, or do not retune.
- The public `esp_sdr_set_freq()` takes whole MHz (`esp_sdr.h:43`). The kHz offset needed for DECT
  carriers is a private variable, `esp_sdr_fofs_khz`, which upstream apps declare `extern`
  (`apps/cell_scan/main/scan.c:24`).
- Reproducing the PLL word arithmetic of `sdr/src/esp_sdr_pll.h` for the five carriers gives
  residuals of at most 508 Hz at RF, under 0.3 ppm [calc; this checks the arithmetic, not the PLL].
- Receive need not retune: all five carriers lie within +/-3.5 MHz of 1925 MHz, inside a 16 MS/s
  capture [calc]. Analog filter flatness and the DC offset are unmeasured.
- Transmit could also stay on one LO and shift in baseband, but LO leakage and the I/Q image would
  then land elsewhere in the band. Retuning per carrier is cleaner [assumed].
- 1921-1928 MHz is inside the driver's divided-LO range, 1842..2209 MHz
  (`third_party/esp-sdr/rx_lo.h:7`). Upstream's own scan ranges do not include 1920-1930 MHz, so
  operation exactly there is unproven.

## Frequency accuracy: the ppm requirement

Two separate clocks matter: the RF carrier and the frame timer.

| Requirement | Limit | In ppm | Source |
|---|---|---|---|
| Base carrier, absolute | +/-50 kHz, extreme conditions | +/-25.9 | ETSI cl. 4.1.2 |
| Carrier stability, 1 h (or between access checks), -20..+50 C and supply 85-115 % | +/-10 ppm | +/-19.2 kHz | reg 15.323(f) |
| Base frame timer, several duplex links | 5 ppm nominal, 10 ppm extreme | | ETSI cl. 4.2.2 |
| Base frame timer, one duplex link only | 10 ppm extreme | | ETSI cl. 4.2.2 |
| Frame rate, several links per carrier | 10 ppm (50 ppm otherwise) | | reg 15.323(e) |

**Design requirement: hold total error within +/-10 ppm for both, over temperature** [calc from the
table; reading 15.323(f) as stability rather than absolute accuracy is assumed].

- Espressif requires a 40 MHz crystal within +/-10 ppm (schematic checklist, under Sources). That
  uses the whole budget at room temperature and says nothing about a particular board's drift.
  Upstream notes boards are about 10 ppm off (`apps/cell_scan/main/scan.h:39`) [code].
- The driver corrects the LO in software, up to 50 ppm (`esp_sdr_set_freq_corr_ppb`). The frame
  timer is separate: its period must be corrected in CPU cycles (0.42 ppm per cycle per frame) [calc].
- A per-board calibration against a trusted source is needed. Candidates: a certified DECT base's
  carrier and frame timing (receive only), or long-term time from the LAN [assumed]. A TCXO board
  would remove most of the doubt.
- Verdict **marginal**: achievable with calibration, not guaranteed by a bare module.

## GFSK from the 40 MS/s DAC: feasible; the spectrum is the problem

- Required: GFSK, BT 0.5, nominal deviation 288 kHz; 202 to 403 kHz allowed for general data
  [ETSI cl. 5.4]. A 10-bit I/Q DAC at 40 MS/s is ample for this [assumed; no simulation here].
- 40e6 / 1.152e6 = 625/18 samples per symbol, so the modulator needs a phase accumulator or an
  18-symbol repeating table, not an integer upsample [calc].
- The DAC banks are CPU-owned only between uses (`esp_sdr_tx.c:148`, `esp_sdr_tx_cpu_own`). The
  burst is written each frame after the receive data has been consumed, as capture and DAC 0 share
  a bank (`esp_sdr_priv.h`, bank addresses).
- DAC images sit at +/-40 MHz from the carrier (noted at `apps/cell_tower/main/app_main.c:36`).
  From hold-response alone, a component 0.75 MHz wide has an image about 34 dB down [calc].
- FCC limits outside the band are 60 dB below 112 mW, about -39.5 dBm, from 2.5 MHz beyond the
  band edge [reg 15.323(d)]. At +20 dBm output that is about 60 dB of suppression [calc]. A
  1920-1930 MHz band-pass filter is therefore likely needed [assumed].
- LO harmonics, the VCO at 6/5 of the carrier, I/Q image, LO leakage and the in-band mask
  [reg 15.323(d)] are all **unknown** and need a spectrum analyser.

## Power and sensitivity: unknown

- `esp_sdr_tx_set_gain()` selects 0..17 on a vendor table (`esp_sdr_tx.c:21`) whose units are not
  documented. The front end and matching are built for 2.4 GHz. Output in dBm at 1.9 GHz is unknown.
- ETSI allows 250 mW peak; the FCC limit is lower, see below.
- ETSI requires -83 dBm sensitivity at BER 0.001 [cl. 6.2]. The S3's figure at 1.9 GHz is unknown.
  It can be measured receive-only against a certified base, and should be measured first.
- A forced RX gain is "occasionally lost" after some thousand transmissions
  (`sdr/src/esp_sdr_rx.c:45`). A base sends at least 100 bursts per second, so the driver's refresh
  path matters [code].

## Listening: marginal

- **Listen before talk.** The FCC threshold is 30 dB above kTB: about -82 dBm for a 1.5 MHz
  emission bandwidth [reg 15.323(c)(2); calc; the bandwidth is assumed until measured]. ETSI wants
  signal strength readable from -93 to -33 dBm to better than 6 dB [cl. 6.2]. Both need the S3's
  noise floor and an absolute level calibration, which do not exist yet.
- **Setup requests.** A handset chooses a slot and carrier and the base must be listening there.
  The longest capture is 2.88 ms at 16 MS/s (46,080 samples, `esp_sdr_rx.h:50`), about six slots,
  not the 5 ms receive half [calc]. Continuous reception would need a new ring-buffer reader, or
  the base must rotate which slots it captures and rely on handset retries [assumed].
- **Interrupts.** Captures lock interrupts on the calling core (`esp_sdr_rx.c:266`,
  `esp_sdr_rx_span.c:186`): about 0.4 ms for one slot, up to 2.9 ms for a span [calc].

## Bank memory: marginal

- Three 64 KiB banks, `0x3FCB0000`-`0x3FCE0000` (192 KiB of 512 KB SRAM), are reserved
  (`sdr/src/esp_sdr.c:24`), and `sdr/radio_guard.ld` keeps static data and IRAM code below them.
- That leaves about 160 KiB below the banks for IRAM code, data, bss and early heap, if internal
  data RAM starts at `0x3FC88000` [assumed from the S3 memory map; check the linker script].
  Some RAM above the banks is usable too.
- Radio, Ethernet, lwIP and SIP must share it. PSRAM can hold non-timed buffers only. Upstream is
  already tight: its test cell keeps a 3.5 KB structure in RTC memory to save internal RAM
  (`enb_m4.c`, `g_link`). Budget it from a real link map.

## CPU with voice for one handset: feasible (estimate)

- DECT narrowband voice is G.726 at 32 kbit/s, mandatory in the GAP profile [ETSI 300 444, SC.1].
  Converting to and from G.711 at 8 kHz is small work [assumed].
- One receive slot at 16 MS/s is about 6,700 complex samples per 10 ms, 0.67 Msample/s. At an
  assumed 100 cycles per sample for filtering and demodulation that is 67 MHz of one 240 MHz core.
  Burst synthesis of 14,700 samples at an assumed 20 cycles each is about 1.2 ms per frame [assumed].
- Plan: radio on core 1, as upstream (`README.md:427`); SIP, codec and network on core 0.
- No cycle count has been measured. The receive chain written since counts to about 113 cycles per sample per
  carrier in plain C (26.0 M cycles for 46,080 samples and five carriers, `docs/ARCHITECTURE.md` 5.2) [estimate], so
  one carrier in one receive slot would be about 76 MHz of one core [calc]. `selftest` on a board gives the first
  measured figure.

## Ethernet and a radio that locks interrupts: feasible, with rules

- The S3 has no Ethernet MAC (no `EMAC` capability in its `soc_caps.h`, ESP-IDF v6.1), so this
  means an SPI part such as a W5500. Wi-Fi cannot be used while DECT owns the radio.
- The driver masks interrupts on the calling core only (`components/common/sdr_os/include/sdr_os.h`,
  `sdr_irq_mask`). With the radio on core 1 and the Ethernet ISR on core 0, the lock does not
  delay Ethernet [code].
- Flash writes are the hazard: they disable the cache for both cores and suspend other tasks
  (ESP-IDF flash concurrency page). No NVS or OTA writes while a call or beacon is timed.
- Unknown: whether SPI DMA or core 0 bus traffic disturbs the dump engine or the cycle-exact
  trigger. Test by measuring jitter and capture seams under full Ethernet load.

## Handset registration: unknown

- This is a gate for the long-term aim, separate from the radio. A GAP handset must support
  authentication of the handset [ETSI 300 444, feature N.19]; how far a residential base must use
  it, and encryption, is conditional in the profile's tables and was not resolved here.
- The authentication algorithm (DSAA) was described publicly by Lucks et al. in 2009 (Sources).
  Its licensing position, and that of DSAA2 and the DSC ciphers, was not checked.
- Shop handsets in the US may not behave as GAP peers with a third-party base [assumed]. Check the
  owner's handsets by name before building the MAC.
- The base must also keep a continuous beacon bearer [ETSI 300 175-3 cl. 5.7.1.1] and implement the
  MAC, DLC and NWK layers. That is the largest software effort and is not sized here.

## FCC Part 15 Subpart D (1920-1930 MHz), from the regulation

**Scope and modulation.** Unlicensed PCS devices, 1920-1930 MHz (15.301). Digital modulation only
(15.319(b)). Emission bandwidth at least 50 kHz and under 2.5 MHz, measured 26 dB down (15.303,
15.323(a)).

**Power.**
- Peak transmit power at most 100 uW x sqrt(emission bandwidth in Hz) (15.319(c)). For 1.5 MHz
  that is 122 mW, 20.9 dBm [calc].
- Power spectral density at most 3 mW in any 3 kHz (15.319(d)).
- Reduce power by any antenna gain above 3 dBi (15.319(e)).
- Stop transmitting when there is nothing to send or on failure; control signalling is allowed
  (15.319(f)).
- RF exposure rules apply (15.319(i)).

**Listen before talk** (15.323(c)).
1. Monitor the intended time and spectrum window for at least 10 ms just before transmitting.
2. Threshold no more than 30 dB above thermal noise in the emission bandwidth; it may rise 1 dB
   per 1 dB that power is below the maximum (c)(9).
3. If clear, keep the window without further monitoring, but not for over 8 hours.
4. An acknowledgement must arrive within 1 s and then at least every 30 s, or transmission stops.
   A control-only channel may run 30 s without one, then must repeat the access check. An idle
   beacon is such a case [assumed reading].
5. With at least 20 duplex channels, the quietest window may be used when none is clear, under
   extra conditions (c)(5). One group may not take more than 6 MHz or a third of the windows.
6. If refused, pick another window or wait a random 10-150 ms (c)(6).
7. The monitor's bandwidth must cover the emission; maximum reaction time 50 x sqrt(1.25/B MHz) us
   (35 x for signals 6 dB over threshold), with floors of 50 and 35 us (c)(7).
8. Use the transmit antenna or an equivalent one (c)(8).

Items (c)(10) and (c)(11) give rules for duplex setup and co-located transmitters. The measurement
procedure used by test labs was not read.

**Frame and frequency.** Frame period 20 ms or 10 ms divided by an integer; jitter at most 25 us;
stability figures as in the table above (15.323(e), (f)).

**Antenna.** Permanently attached or a unique connector; a standard antenna jack is prohibited
(15.317, 15.203). A development board with U.FL or SMA needs a second look.

**Equipment authorisation.**
- PCS devices must be certified before marketing (15.305).
- Home-built devices, not marketed, not from a kit, five or fewer, for personal use, need no
  equipment authorisation (15.23(a)). The builder must still meet the technical standards as far
  as practicable, and 15.5 applies (15.23(b)): no harmful interference, stop when told.
- That Subpart D leaves 15.23 available rests on 15.309(a), which applies Subpart A except where
  Subpart D says otherwise [assumed reading; 15.305 speaks of marketing].
- Operating outside Part 15 is not permitted without a licence (15.1(b), (c)).
- A module's 2.4 GHz certification does not cover 1.9 GHz operation [assumed].

So an owner's own few units are a possible route, and it still requires measured compliance. A
product or a kit needs certification. Publishing firmware that transmits invites use without any
of this, which supports keeping the released firmware receive-only.

## A licensing point for the build

`sdr/CMakeLists.txt:5` requires the `sdr_os` component, and `sdr_os` is **AGPL-3.0-or-later**
(SPDX lines in `components/common/sdr_os/`), unlike `esp_sdr` (GPL-3.0-or-later). Linking it
brings AGPL terms into the image. The alternative is our own GPL implementation of the small
interface that `esp_sdr` uses. That alternative was taken:
`firmware/dect_scan/components/sdr_os/` is our own GPL-3.0-or-later layer and no AGPL file is linked. It is not a
clean-room implementation: see `docs/ARCHITECTURE.md` section 3.

## What would settle the unknowns, cheapest first

1. Receive only: sensitivity, noise floor and crystal error against a certified DECT base.
2. Receive only: does fast-lock and capture timing hold with SPI Ethernet loaded.
3. Name the handsets and check what they require to register.
4. Cabled and shielded only, outside this run: power, spectrum, spurious, jitter, turnaround.

If step 1 shows sensitivity far short of -83 dBm, stop: two-way voice is not worth pursuing on the
bare chip.

## Sources

- 47 CFR Part 15 Subpart D, and 15.1, 15.5, 15.23, 15.203:
  <https://www.ecfr.gov/current/title-47/chapter-I/subchapter-A/part-15/subpart-D>,
  <https://www.ecfr.gov/current/title-47/chapter-I/subchapter-A/part-15>
- ETSI EN 300 175-2 V2.9.1 (physical layer):
  <https://www.etsi.org/deliver/etsi_en/300100_300199/30017502/02.09.01_60/en_30017502v020901p.pdf>
- ETSI EN 300 175-3 V2.9.1 (MAC):
  <https://www.etsi.org/deliver/etsi_en/300100_300199/30017503/02.09.01_60/en_30017503v020901p.pdf>
- ETSI EN 300 444 V2.5.1 (GAP):
  <https://www.etsi.org/deliver/etsi_en/300400_300499/300444/02.05.01_60/en_300444v020501p.pdf>
- Espressif ESP32-S3 schematic checklist (crystal):
  <https://docs.espressif.com/projects/esp-hardware-design-guidelines/en/latest/esp32s3/schematic-checklist.html>
- ESP-IDF flash concurrency:
  <https://docs.espressif.com/projects/esp-idf/en/stable/esp32s3/api-reference/peripherals/spi_flash/spi_flash_concurrency.html>
- ESP32-S3 `soc_caps.h`:
  <https://raw.githubusercontent.com/espressif/esp-idf/v6.1/components/soc/esp32s3/include/soc/soc_caps.h>
- Lucks et al., "Attacks on the DECT authentication mechanisms": <https://eprint.iacr.org/2009/078>
