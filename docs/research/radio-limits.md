# Radio limits: DECT 6.0 on a bare ESP32-S3

Written 2026-12-24. Nothing here was run on hardware. No firmware was compiled.

Labels used below:

- **[source]** read in code or a document, with the location.
- **[upstream measured]** a measurement reported by NoModem or ESP-SDR, not repeated here.
- **[calc]** arithmetic from sourced figures.
- **[estimate]** an engineering guess. Treat it as unproven.
- **[unknown]** not established.

Code paths are relative to `third_party/NoModem` (commit `9d2c0de`). `esp_sdr/` means
`components/common/esp_sdr/`.

External documents:

- ETSI EN 300 175-2 V2.9.1 (DECT physical layer), "175-2" below:
  https://www.etsi.org/deliver/etsi_en/300100_300199/30017502/02.09.01_60/en_30017502v020901p.pdf
- 47 CFR Part 15 Subpart D, eCFR text as of 2026-12-01:
  https://www.ecfr.gov/current/title-47/chapter-I/subchapter-A/part-15/subpart-D
- ESP-SDR, `main` at `3ab3b65`: https://github.com/ESPARGOS/esp-sdr/tree/3ab3b65bb62f2d9427ee33c2c3b627427e729294

## 1. Answers

| Question | Answer |
|---|---|
| Can the S3 tune 1920-1930 MHz? | Yes in software. Reception there is very likely but has not been measured at that frequency. |
| Does 16 MS/s cover all five US carriers? | Yes [calc]. Filter droop and images are not measured. |
| Can 46080-sample spans cover all 24 slots? | Yes, with four captures at 2.5 ms phase steps, in different frames [calc]. Not in one capture. |
| Is crystal error a problem for receive? | No, if the receiver estimates the offset per burst [calc, not simulated]. |
| Can all five channels be processed continuously? | No [estimate]. Capture, then process. |
| Is two-way voice feasible? | Not established. One bearer is plausible on the timing budget. Legal operation over the air needs certification (section 9). |

## 2. Capture facts

| Item | Value | Source |
|---|---|---|
| Sample rates | 80, 40, 16 MS/s | `esp_sdr/include/esp_sdr/esp_sdr.h:28-33` |
| Single burst | 256 to 16380 samples (1.02 ms at 16 MS/s) | `esp_sdr.h:19-20` |
| Span capture | up to 46080 samples (2.88 ms at 16 MS/s), three banks of 15360, seams checked with sentinels, `-EIO` if not gapless | `esp_sdr_rx.h:49-73`, `esp_sdr/src/esp_sdr_rx_span.c:16-20,118-148` |
| Memory | banks `0x3FCB0000-0x3FCE0000` (192 KiB) reserved from the heap; static IRAM, data and bss must end below them | `esp_sdr/src/esp_sdr.c:24`, `esp_sdr/radio_guard.ld` |
| Word format | one 32-bit word per sample, signed 10-bit I and Q | `esp_sdr_rx.h:28,85-97` |
| Effective bits | [unknown] | |
| Trigger | waits on the CPU cycle counter, then starts the engine | `esp_sdr/src/esp_sdr_rx.c:205-240` |
| Time stamp | burst: cycle count just before the trigger. Span: first sample "to a few samples" | `esp_sdr_rx.h:43-44,61` |
| Trigger latency | the LTE scanner subtracts 2100 cycles (8.75 us), described as 7.5 us latency plus 1.25 us into the cyclic prefix | `apps/cell_scan/main/scan.c:160-161` |
| Timing scatter | about +-15 samples with IRAM code [upstream measured, 40 MS/s LTE path, so about +-0.4 us]; a flash cache miss moved `t0` by about 80 samples | `components/modem/lte20/lte20_rx.c:127-128`, `esp_sdr_rx_span.c:66` |
| Interrupt lock | from the wait for the start time to the end of the capture, on the calling core | `esp_sdr_rx.c:266-268`, `esp_sdr_rx_span.c:186-188` |
| Lock length | about 1.02 ms per full burst; 2.88 ms plus sentinel fill (about 0.3 ms) plus the wait for a span | [calc]; `lte20_rx.c:137` |
| Gap between captures | [unknown]. No figure for it was found. It includes sentinel fill, seam check, and all processing, because the next capture overwrites the banks | `esp_sdr_rx.h:68-70` |
| Timeouts | burst 20 ms, span 20 ms | `esp_sdr_rx.c:233`, `esp_sdr_rx_span.c:97-98` |

`esp_sdr_rx_span_copy()` copies samples out. A full span is 180 KiB, so a second internal
copy is unlikely to fit. Process it in place, or copy only the burst windows [estimate].

**I/Q order.** NoModem says Q is the low field, checked against a known carrier
(`esp_sdr_rx.h:85`). ESP-SDR's description says I is the low field
(https://github.com/ESPARGOS/esp-sdr/blob/3ab3b65bb62f2d9427ee33c2c3b627427e729294/docs/how-it-works.md).
A swap inverts the spectrum, which inverts the GFSK bits. The DECT RFP and PP sync fields
are exact inverses of each other (175-2 clause 4.6), so a polarity error would label a base
as a handset. Verify polarity on a board before trusting that distinction.

### Tuning

- `esp_sdr_set_freq()` takes whole MHz (`esp_sdr.h:39-41`). A kHz offset exists only as the
  global `esp_sdr_fofs_khz` (`esp_sdr.c:29`), which `cell_scan` declares `extern`
  (`apps/cell_scan/main/scan.c:25`). It is not a public API.
- Below 2210 MHz the PLL runs at 6/5 of the wanted frequency behind a 5/6 divider
  (`esp_sdr/src/esp_sdr_pll.h:14-15`). 1920-1930 MHz puts the PLL at 2304-2316 MHz.
- PLL step: 457.76 Hz at the PLL, 381.5 Hz at RF (`esp_sdr_pll.h:17-20`). The planned
  residual for the five carriers and for 1924.128 MHz is under 510 Hz [calc from the same
  word formula].
- A retune runs a VCO capacitor search of about 1.15 ms (`esp_sdr.c:61-62`). The default
  settle is 3000 us (`esp_sdr_priv.h:128`). Optional fast-lock stores four frequencies and
  defaults to 300 us (`esp_sdr.c:63,108-118`).
- `esp_sdr_set_freq()` returns `-ERANGE` if the VCO ends outside its window (`esp_sdr.h:39-40`).

### Gain and filter

- Gain is a PHY table index (up to 82 at most), or `-1` for the hardware AGC. It is not dB
  (`esp_sdr_rx.h:34-35`, `esp_sdr_priv.h:53-54`). `cell_scan` uses 40 (`app_main.c:199`).
- A forced gain is sometimes lost after many transmissions, so the driver re-applies it when
  older than 20 ms (`esp_sdr_rx.c:44-57`).
- ESP-SDR reports that the Wi-Fi AGC does not protect the ADC from a strong continuous signal
  (`docs/rx-controls.md`, "Receive controls"). Behaviour on DECT bursts is [unknown]. Use
  fixed gain, and expect to lower it when the base is close.
- Analog low-pass: 6-bit capacitor code, 0 widest (`esp_sdr_rx.h:22-38`). Approximate
  two-sided widths for the S3: code 0 = 69 MHz, 16 = 33, 32 = 21, 48 = 16, 60 = 13
  [upstream measured at 2300 MHz, `third_party/esp-sdr/rx_bandwidth.h:4-6,84`].
- DC and IQ calibration: ESP-SDR remeasures DC at each new frequency (`rx-controls.md`,
  "Receive calibration"). No matching step was found in NoModem's `esp_sdr_tune()`
  (`esp_sdr.c:139-161`). Assume a DC offset and an uncorrected IQ image [estimate].

## 3. DECT numbers

| Item | Value | Source |
|---|---|---|
| US carriers | 1921.536, 1923.264, 1924.992, 1926.720, 1928.448 MHz (RF band 00001, carriers 23-27) | 175-2 annex F |
| Symbol rate | 1152 ksymbol/s | 175-2 clause 4.2.1 |
| Frame | 11520 symbols (10 ms), 24 full slots of 480 symbols; slots 0-11 normally base to handset, 12-23 handset to base | 175-2 clause 4.2.1 |
| Packets | P00 = 96 symbols (dummy bearer), P32 = 420 or 424 symbols | 175-2 clause 4.4 |
| Modulation | GFSK, BT 0.5, nominal deviation +-288 kHz | 175-2 clauses 5.4.1-5.4.2 |
| Carrier accuracy | +-50 kHz | 175-2 clause 4.1.2 |
| Base reference timer | multi-channel RFP 5 ppm (10 extreme); single-channel 10 ppm; jitter under +-1 us | 175-2 clauses 4.2.2-4.2.3 |
| Receiver sensitivity required | -83 dBm at BER 0.001 | 175-2 clause 6.2 |

## 4. Coverage calculation

At 16 MS/s [calc]:

- samples per symbol: 16 / 1.152 = **13.89** (not an integer)
- slot: 6666.7 samples; frame: 160000 samples; P32 (424 symbols): 5888.9 samples, 368.1 us
- span: 46080 samples = 2.88 ms = 6.91 slot times = 29% of a frame

A span holds a whole P32 packet only if the packet starts in its first 2.512 ms. So one span
guarantees 6 whole slots, at any phase.

Four spans starting at 0, 2.5, 5.0 and 7.5 ms (mod 10 ms) overlap by 380 us. That is more
than a 368 us packet, so every start time in the frame is covered. A numerical sweep of
100000 start times found none uncovered. Three spans at 3.33 ms steps leave 25% of start
times uncovered. The margin is 12 us, so the start times must come from the cycle counter,
not from a task delay.

The four spans are taken in different frames. This works because DECT traffic repeats every
frame. A capture period of `10 n + 2.5` ms steps through the four phases. With n = 1 to 4
(12.5 to 42.5 ms), one sweep takes 50 to 170 ms, set by processing time [calc; processing
time is an estimate, section 6]. Base and S3 clocks differ by a few ppm, which moves timing
by under 2 us over 170 ms.

This assumes the base keeps transmitting on the same slot and carrier during a sweep. It
also assumes an idle base transmits a beacon at all. Some bases may stop or reduce it in a
low-emission ("eco") mode. That was not verified. For the first bench test keep a call up.

## 5. Centre frequency, bandwidth, crystal

**Coverage.** Centred on 1924.992 MHz the carrier centres are within +-3.456 MHz, inside the
+-8 MHz of complex 16 MS/s [calc]. That puts carrier 2 on top of the DC offset and LO leakage.

**Suggested centre: 1924.128 MHz** (half a carrier spacing low). Carrier offsets are then
-2.592, -0.864, +0.864, +2.592, +4.320 MHz. None is at DC, and the outermost channel edge is
about 5.2 MHz. An IQ image of a strong carrier can then land on another carrier (for example
-0.864 on +0.864). This needs the private kHz offset (section 2).

**Filter.** Code 48 (about 16 MHz wide) to 60 (about 13 MHz, +-6.5 MHz). Widths were measured
at 2300 MHz, not here. The top carrier at +4.32 MHz plus its half-width reaches about
5.2 MHz, so it is inside code 60 by a small margin [estimate].

**Images, a real risk.** The 16 MS/s mode folds signals 16, 32 and 48 MHz away onto the band
(`docs/getting-started.md:50-55`, upstream observed it with strong LTE cells). With the LO at
1924.128 MHz, 1940.128 MHz folds onto the centre. That is in the US PCS downlink
(1930-1990 MHz, `README.md:88`). A nearby cell tower may therefore raise the floor in
channel. The analog filter's rejection 16 MHz out is [unknown].

**Samples per symbol after decimation** [calc]: by 4 gives 4 MS/s, 3.47 samples per symbol;
by 8 gives 1.74. Use decimation by 4 with fractional timing recovery [estimate].

**Crystal error.** Espressif asks for a 40 MHz crystal within +-10 ppm
(https://docs.espressif.com/projects/esp-hardware-design-guidelines/en/latest/esp32s3/schematic-checklist.html,
seen through a search summary only, not read directly).

| Case | Carrier offset at 1925 MHz [calc] |
|---|---|
| S3 at 10 ppm | 19 kHz |
| S3 at 10 ppm plus base at FCC 10 ppm | 39 kHz |
| S3 at 10 ppm plus base at ETSI 50 kHz | 69 kHz |

All are small against 288 kHz deviation. A frequency discriminator that takes its DC level
from the 16 alternating preamble bits should tolerate +-70 kHz [estimate; simulate it, do not
assume it]. Symbol clock error over one packet at 35 ppm is 0.015 symbol [calc]. Unadjusted
boards are expected to work. The driver corrects up to +-50 ppm (`esp_sdr.h:48-49`). A DECT
base is too loose a reference (+-50 kHz) to calibrate the S3 from.

## 6. CPU cost of channelising

All of this is [estimate]. The one measured anchor is ESP-SDR's figure: a 32-tap,
decimate-by-8 SIMD filter on split I/Q costs about 12 cycles per input pair on an S3 core
(`docs/iq-stream.md`, "Signal path") [upstream measured].

A mixer plus a 32-tap filter decimating by 4 does about twice that filtering. Allow 30 cycles
per input pair per channel.

| Work | Cycles | Time at 240 MHz |
|---|---|---|
| One channel over one span | 1.4 M | 5.8 ms |
| Five channels over one span | 6.9 M | 29 ms |
| One channel, one 368 us burst window | 0.18 M | 0.7 ms |
| One channel continuously at 16 MS/s | 480 M per second | 2 cores |

So: no continuous five-channel receiver. Detect burst energy first, then channelise only the
burst windows. Plain C without SIMD will be several times slower. A polyphase FFT bank does
not fit neatly because 16 MHz / 1.728 MHz is not an integer. Putting the LO 4 MHz from one
carrier makes that mixer free (multiply by j^n), as ESP-SDR's IQ stream mode 2 does.

## 7. Evidence for reception at 1920-1930 MHz

For:

- ESP-SDR injected a CW tone over the air, 2 MHz above the LO. The S3 received it (at least
  15 dB above noise) at **1850 and 1950 MHz**, and at nothing from 1500 to 1800 MHz. One
  board per chip [upstream measured, `docs/rx-controls.md`, "Measured reception range"].
- NoModem shows a decoded LTE cell at 1862.5 MHz (`README.md:189-205`) and lists band 1 as
  working for a phone, which transmits at 1920-1980 MHz over a cabled lab link
  (`README.md:71,87`) [upstream reported].
- The divider plan covers 1842-2209 MHz (`third_party/esp-sdr/rx_lo.h:7,16`).

Against, or not shown:

- No measurement at 1920-1930 MHz was found. 1925 is inside a measured interval, not a
  measured point.
- Sensitivity, noise figure and gain at this frequency are [unknown]. A module's antenna
  and matching are built for 2.4 GHz.
- The tone test does not state its level, so it says nothing about sensitivity against the
  -83 dBm DECT figure.
- The VCO has no reliable lock indicator (`rx-controls.md`, "Rates and extended tuning").

Judgement [estimate]: receiving the owner's base a few metres away is likely. Range
comparable to a real handset is unlikely.

## 8. What the "46080 limit" is, and other limits on the design

**Continuous capture exists upstream.** The 46080-sample limit is NoModem's span routine: it
visits each of three banks once. ESP-SDR rotates the same three banks indefinitely in
circular mode, with a worker on core 1, and verifies continuity by sample indices and bank
boundaries (`main/common/ring_capture.c`, `docs/spectrum.md`) [upstream reported]. Its IQ
stream ran 60 s without gaps at a decimated 125-250 kS/s (`docs/iq-stream.md`). It runs with
interrupts masked and the interrupt watchdog disabled. A DECT version (5 channels, or one at
4 MS/s) is a much larger output rate and load, and has not been built. ESP-SDR is
GPL-3.0-or-later. A base station will probably need this.

**Licences.** `esp_sdr` declares `REQUIRES sdr_os` (`esp_sdr/CMakeLists.txt:5`), and its
private header includes `sdr_os.h` (`esp_sdr_priv.h:11`). Every `sdr_os` file, `board_xtal`,
and `scan.c` carry `AGPL-3.0-or-later`. The `esp_sdr` sources themselves are
`GPL-3.0-or-later`. To link only GPL parts, pocket-dect needs its own small `sdr_os`
component (mutex, IRQ mask, 64-bit cycle counter, delays, logging, and the macros from
`sdr_util.h`), written from the interface `esp_sdr` uses and not copied.

**Receive only.** `esp_sdr.c` and `esp_sdr_rx.c` contain functions named `esp_sdr_tx_*`
(`esp_sdr_tx_loop_begin_on`, `esp_sdr_tx_set_lpf`) and reference DAC functions in
`esp_sdr_tx.c`. A gate like `apps/cell_scan/no_tx.cmake` relies on the linker dropping them.
That has not been checked here (not compiled). The gate does not cover the closed PHY
library: `force_txon_mode` stays linked (`no_tx.cmake` comment), and ESP-SDR warns that PHY
startup and background calibration can transmit (`rx-controls.md`, "Receive calibration").
"No transmit symbol linked" is therefore not the same as "never radiates".

**Build settings.** The radio timing was calibrated with 240 MHz, `ESP_PHY_ENABLE_CERT_TEST`,
full RF calibration and PLL tracking disabled
(`components/modem/lte_netif/sdkconfig.lte`). Start from the same radio settings.

**One radio.** The driver takes over the Wi-Fi radio (`esp_sdr.h:5`, `esp_sdr.c:176-188`).
The same S3 cannot run Wi-Fi to reach the PBX. A base station needs wired Ethernet or a
second chip for the network.

## 9. Two-way voice (paper only; nothing transmitted)

### Timing

One voice call is one duplex bearer: the base sends in slot n and receives in slot n + 12,
5 ms later, on the same carrier. The gaps are about 4.6 ms [calc]. Even the 3 ms default
settle fits, and no retune is needed between the two halves [estimate; TX/RX switch time was
not measured]. A 368 us packet is 14720 samples at the 40 MS/s DAC rate, inside one bank
[calc]. Synthesising carrier offsets digitally at 40 MS/s would cover all five carriers
without retuning [estimate]. Demodulating one received burst fits in 5 ms (section 6).

The problems:

- **Jitter.** ETSI requires +-1 us (175-2 clause 4.2.3). The receive path's observed scatter
  is below that only for IRAM code. NoModem's transmit firing was not analysed here.
- **Clock.** A +-10 ppm crystal does not guarantee the multi-channel base figure of 5 ppm.
  It can claim the single-channel 10 ppm only if the real error, over temperature, stays
  inside it. Frame timing from the cycle counter can be corrected in software once the error
  is measured against a good reference.
- **Capture and transmit share banks** (`esp_sdr_priv.h:99-110`). The existing transmit calls
  stage three-bank frames; a slot scheduler alongside receive does not exist.
- **Listening.** The base must hear a handset's access attempts in slots 12-23, which is
  5 ms of every frame, longer than one span. It needs continuous capture, or has to accept
  missed attempts.
- **Stack.** MAC, DLC, NWK, call control, GAP registration with its authentication, and
  G.726 voice are all unwritten. Whether the owner's US handsets will register to a
  non-vendor base is [unknown]. Test that question early.

### Regulation (US)

Summary of the rules read; not legal advice.

| Rule | Requirement | Section |
|---|---|---|
| Certification | required before marketing | 15.305 |
| Power | at most 100 uW x sqrt(emission bandwidth in Hz): about 122 mW for 1.5 MHz [calc] | 15.319(c) |
| Listen before talk | monitor for at least 10 ms; threshold at most 30 dB above thermal noise, about -82 dBm for 1.5 MHz [calc] | 15.323(c)(1)-(2) |
| Emissions | in-band mask; 30 to 60 dB attenuation outside 1920-1930 MHz | 15.323(d) |
| Frame stability, jitter | 10 ppm for several links per carrier; 25 us jitter | 15.323(e) |
| Carrier stability | +-10 ppm over -20 to +50 C | 15.323(f) |

The S3 has not been shown to meet the emission mask through the 5/6 divider, or to measure
power calibrated enough for the listen-before-talk threshold (gain is not in dB). Over-the-air
transmit from this design should not be planned without that work and certification.
Development transmit would need a cabled or shielded setup.

### Verdict

Receive and identity decode: worth building, moderate to high confidence [estimate].

Two-way voice: **not established**. A lab prototype with one handset over a shielded link is
plausible. Its main unknowns are continuous capture alongside timed transmit, transmit
quality at 1.9 GHz, and handset registration. A certifiable product on a bare S3 module
should be considered unlikely [estimate].

## 10. Bench tests to run first (receive only)

1. Capture a span at 1924.128 MHz with the owner's base in a call, close by. Look for 368 us
   bursts at a 10 ms period. This settles reception at the frequency.
2. Check I/Q polarity: the base's sync field must read as the RFP pattern.
3. Sweep gain and filter codes; record clipping, noise floor, and the fold from 1940 MHz.
4. Measure the dead time between spans, including sentinel fill and the seam check.
5. Measure the channel filter's real cycles per sample.
6. Measure carrier offset over temperature on the actual board.
