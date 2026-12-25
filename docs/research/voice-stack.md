# From a decoded RFPI to a handset registered as a SIP extension

Research notes, 2026-12-24. Nothing in this document was built, run or measured here. No board was touched.

Labels used below:

- **Sourced**: read in the cited document or page.
- **Claimed**: a third party says it of its own software. Not reproduced here.
- **Assumed**: our judgement or estimate.

## 1. Short answer

- Two-way voice on a bare ESP32-S3 is **claimed to work** by a third-party project,
  [ESP-DECT](https://github.com/ESP-DECT/esp-dect): PIN registration, DSAA authentication, calls both ways with G.726.
  It was created 2026-12-20 (GitHub API), so it is days old, and its README says nearly all of it was AI written. Claimed limits: tested with one handset (Gigaset A415),
  EU band only, US band "never transmitted", no encryption, one handset at a time, incoming SIP audio incomplete,
  5 to 10 m range at the lowest TX gain. See its [README](https://github.com/ESP-DECT/esp-dect/blob/main/README.md).
  We did not reproduce any of it.
- For this project the honest status is: **plausible, not proven**. Nothing shows it on US DECT 6.0, with a US
  handset, or within FCC Part 15D.
- ESP-DECT is AGPL-3.0 as a whole. Do not copy its stack into this repo (section 9).
- The radio is busy being DECT, so Wi-Fi cannot carry SIP at the same time (ESP-DECT README: DECT "disables WiFi";
  it bridges to SIP through a PC over USB). A stand-alone base needs wired Ethernet or a second chip (**assumed**).

## 2. Standards: what is public and what is not

All of these downloaded from etsi.org without login on 2026-12-24.

| Document | Content |
|---|---|
| [EN 300 175-1](https://www.etsi.org/deliver/etsi_en/300100_300199/30017501/02.09.01_60/en_30017501v020901p.pdf) | Overview |
| [-2](https://www.etsi.org/deliver/etsi_en/300100_300199/30017502/) | Physical layer (not re-read for this note) |
| [-3](https://www.etsi.org/deliver/etsi_en/300100_300199/30017503/02.09.01_60/en_30017503v020901p.pdf) | MAC |
| [-4](https://www.etsi.org/deliver/etsi_en/300100_300199/30017504/02.09.01_60/en_30017504v020901p.pdf) | DLC |
| [-5](https://www.etsi.org/deliver/etsi_en/300100_300199/30017505/02.09.01_60/en_30017505v020901p.pdf) | NWK |
| [-6](https://www.etsi.org/deliver/etsi_en/300100_300199/30017506/02.09.01_60/en_30017506v020901p.pdf) | Identities |
| [-7](https://www.etsi.org/deliver/etsi_en/300100_300199/30017507/02.09.01_60/en_30017507v020901p.pdf) | Security, including DSAA2, DSC2 and CCM |
| [-8](https://www.etsi.org/deliver/etsi_en/300100_300199/30017508/02.09.01_60/en_30017508v020901p.pdf) | Speech coding and audio |
| [EN 300 444](https://www.etsi.org/deliver/etsi_en/300400_300499/300444/02.05.01_60/en_300444v020501p.pdf) | GAP |
| [TS 102 527-1](https://www.etsi.org/deliver/etsi_ts/102500_102599/10252701/01.05.01_60/ts_10252701v010501p.pdf), [-3](https://www.etsi.org/deliver/etsi_ts/102500_102599/10252703/01.07.01_60/ts_10252703v010701p.pdf) | New Generation DECT / CAT-iq wideband |
| [TS 102 497](https://www.etsi.org/deliver/etsi_ts/102400_102499/102497/01.02.01_60/ts_102497v010201p.pdf) | US 1920-1930 MHz requirements |

Restricted (sourced):

- **DSAA** and **DSC**, the original authentication algorithm and cipher, are "subject to controlled distribution",
  handed out individually through the ETSI Secretariat (EN 300 175-1 front matter; EN 300 175-7 Introduction).
  DSAA2 and DSC2, both AES based, are printed in EN 300 175-7 annexes L and M.
- EN 300 175-1 also lists **DECT identities** (EN 300 175-6) as under controlled distribution. Manufacturer codes
  (EMC), which go into a class A ARI and so into the RFPI, are allocated by ETSI (EN 300 175-6 clause 5.1). A
  home-made base has none. Which ARI it should broadcast without colliding with a real one is **open**.
- DECT Forum certification and its security licence are commercial programmes. A
  [presentation](https://studylib.net/doc/18773383/df_dect-security-certification) mentions a licence agreement and
  fee. Current terms were not verified.

DSAA and DSC have been reverse engineered and published ([Tews, DECT Security Analysis](https://eprint.iacr.org/2012/321.pdf)).
openDECTcell and ESP-DECT implement DSAA from public descriptions. Whether doing the same is acceptable for this
repo is an **owner decision**; we found no legal analysis. This project needs only the authentication procedure for
its own registrations, never the attack material in the same papers.

## 3. US DECT 6.0 differences

Sourced from TS 102 497:

- Five carriers: 1921.536, 1923.264, 1924.992, 1926.720, 1928.448 MHz (clause 5.1).
- Clause 4: the physical layer is "almost identical", the MAC needs "minor additions", DLC and above are not
  affected. The carriers in use are broadcast by the base.
- Frequency stability is +/-10 ppm (FCC), tighter than ETSI's +/-25 ppm (clause 5.3).
- A dummy bearer may transmit 30 s without acknowledgement before repeating the access criteria (5.7). No
  time-and-spectrum window may be held longer than 8 h without repeating them (5.6).

From [47 CFR 15.323](https://www.law.cornell.edu/cfr/text/47/15.323): monitor before transmitting for at least
10 ms (10 ms frame systems); monitoring threshold no more than 30 dB above thermal noise for the emission
bandwidth; frame rate stable to 50 ppm; jitter no more than 25 us between consecutive transmissions.

**Risk (assumed, needs analysis):** the raw capture path gives bounded bursts, not a continuous stream (ESP-DECT
quotes 2.88 ms gapless spans at 16 MS/s; `ESP_SDR_RX_SPAN_MAX` in the pinned
`third_party/NoModem/components/common/esp_sdr/include/esp_sdr/esp_sdr_rx.h` is 46080 samples, the same length).
Meeting the 10 ms monitoring rule, with a calibrated threshold, may not be possible by simple capture. A compliant
US base could fail on this alone.

**Legal (not legal advice):** [47 CFR 15.23](https://www.law.cornell.edu/cfr/text/47/15.23) exempts home-built,
unmarketed devices (five or fewer) from equipment authorization, but still expects the technical standards to be met
as closely as practicable, and 15.5 applies. Whether 15.23 covers Part 15 subpart D devices was **not verified**.

Vendor differences: GAP is the cross-vendor floor. We found no authoritative statement that US Panasonic, VTech,
AT&T or Uniden handsets will register to a foreign base, or that they will not. Treat every model as unknown until
tried, and prefer handsets sold as GAP or CAT-iq. openDECTcell's
[compatibility notes](https://github.com/openDECTcell/opendectcell/blob/main/docs/handset-compatibility.md) (EU
handsets) report that most apparent vendor quirks were their own non-conformance, with a few real ones (silent
ringing without full call information, a handset that tries PIN 0000 first).

## 4. The layers, in order

Each step depends on the ones above it. Receive-only work ends after step 1.

| # | Layer | What the base (FP) must do | Clauses |
|---|---|---|---|
| 1 | Sync, A-field, identities | Find bursts, check CRC, read RFPI | 175-3, 175-6 |
| 2 | Beacon | Keep a dummy bearer: NT identity, QT system information, multiframe marker, PT paging; 10 ms frames, 16-frame multiframe | 175-3 5.7, 6, 7 |
| 3 | Channel selection | Monitor, rank and pick least-interfered slot/carrier; scan for handsets' requests | 175-3 11.4, 11.8; TS 102 497 |
| 4 | MAC bearer | Accept bearer setup, run a duplex bearer on a slot pair 5 ms apart, A-field signalling, B-field data, quality control, release, handover | 175-3 10 |
| 5 | DLC | LAPC class A (acknowledged signalling) with segmentation and checksums, Lb broadcast; U-plane FU1 / LU1 for voice | 175-4; GAP table 2 |
| 6 | NWK mobility | Access rights (subscription), key allocation, authentication, location registration, identity | 175-5; GAP clause 8 |
| 7 | NWK call control | {CC-SETUP} to {CC-RELEASE-COM}, keypad digits, alerting, caller ID | 175-5; GAP clause 8 |
| 8 | Security | DSAA or DSAA2; optional ciphering | 175-7 |
| 9 | Speech | G.726 32 kbit/s, framing, loss concealment, echo and level requirements | 175-8 5.1, 7 |
| 10 | SIP gateway | Register one extension per handset, SDP, RTP, jitter buffer, transcoding, DTMF | SIP/RTP |

### 4.1 MAC timing

The paired slots are 5 ms apart, so turnaround is not the tight constraint; slot timing and crystal accuracy are
(**assumed**). ESP-DECT claims a handset only locks to a base within a few ppm and that tested boards needed
corrections of +13000 and +5900 ppb. Our plan should include a measured, per-board correction.

With one half-duplex radio that retunes, the base has blind slots and can listen on only one carrier per slot.
EN 300 175-3 provides for this (blind slot information, slow synthesizers). One handset and one call is the right
first target.

### 4.2 GAP: the minimum for a home base

From GAP table 1, "residential/business" FP column (sourced):

- Mandatory: outgoing and incoming call, dialled digits, alerting, link control, on-air subscription registration.
- Conditional on claiming "Enhanced security", otherwise optional: authentication of the handset (N.9), on-air key
  allocation (N.12), FP-initiated encryption (N.17).

So the profile does not strictly require DSAA or ciphering from a home base. Real handsets may still expect the
usual key allocation and authentication during registration (**assumed**; verify with each handset).

## 5. Subscription, authentication, ciphering

Flow (EN 300 175-5, 175-7 clause 6.5.6; names sourced, exact sequence to be checked against the clauses before
coding):

1. The owner opens a registration window on the base and chooses a PIN (the Authentication Code, AC).
2. Handset sends {ACCESS-RIGHTS-REQUEST}.
3. Base runs key allocation: both sides derive a 128-bit user authentication key (UAK) from the AC and random
   values, and prove it. DSAA and DSAA2 variants are in clauses 6.5.6.2 and 6.5.6.3.
4. Base grants access rights: the handset stores the PARK and IPUI. Then location registration.
5. Each later call may authenticate with the stored key and derive a cipher key.

AC format (GAP clause 14.2): always 32 bits, 0 to 8 decimal digits in BCD, padded on the left with 1 bits.

Design rules for us:

- Registration closed by default, time-limited window, a random PIN, not a fixed `0000`.
- Randomness: per [ESP-IDF](https://docs.espressif.com/projects/esp-idf/en/stable/esp32s3/api-reference/system/random.html),
  the hardware RNG is only truly random with Wi-Fi/Bluetooth running, the SAR ADC entropy source enabled, or during
  the bootloader. With Wi-Fi off, this must be handled explicitly and tested for interaction with the SDR path.
- Store keys in flash; decide on flash encryption.

Ciphering:

- DSC is what older handsets speak; it is restricted and [known to be weak](https://iacr.org/archive/fse2010/61470001/61470001.pdf). DSC2 is AES based, public, requires
  DSAA2, and is optional in GAP (M.17). Which US handsets support DSAA2/DSC2 is **unknown**. A handset advertises
  it in its capabilities, so a test registration would tell.
- Enhanced security adds early encryption, encryption of all calls and re-keying (GAP 8.45; re-keying timer 60 s
  with DSC, 3600 s with DSC2, EN 300 175-7 annex I).
- Cipher cost on the S3 per slot has **not been measured**.
- Without ciphering, anyone nearby with an SDR can hear the calls. A first prototype without it (as ESP-DECT) must
  say so to the user.

## 6. Speech

| Codec | Air rate, slot | Status | Notes |
|---|---|---|---|
| G.726 ADPCM | 32 kbit/s, full slot | Mandatory in GAP (SC.1) | Do this first |
| G.722 wideband | 64 kbit/s, long slot (j=640) | Mandatory wideband codec of New Generation DECT (TS 102 527-1) | Needs longer packets, codec negotiation; later |
| G.711 | 64 kbit/s, long slot | Optional in NG-DECT | Skip on air |
| AAC-LD, G.729.1 | various | Optional | Skip |

Free-software codec sources: SpanDSP [g726.c](https://github.com/freeswitch/spandsp/blob/master/src/g726.c)
(LGPL-2.1, derived from Sun's "unrestricted use" G.721 code) and
[g722.c](https://github.com/freeswitch/spandsp/blob/master/src/g722.c) (LGPL-2.1; read each file's header before
importing). The [ITU-T Software Tool Library](https://github.com/openitu/STL) is a candidate independent reference
for test vectors; it has its own licence, so do not link it without checking compatibility. Bit order inside a DECT
burst is most significant bit first, words in time order (EN 300 175-8 5.1).

## 7. The SIP side

pocket-dial leaves RTP peer to peer on ordinary calls (pocket-dial `README.md` lines 41-42 at `origin/main`
4b20afbd). So the DECT base is a SIP user agent with its own RTP endpoint, one registration per handset:

- INVITE/ACK/BYE/CANCEL, digest REGISTER, SDP offer/answer, hold.
- RTP with G.711 on the network and G.726 on air: transcode in the base. (GAP's VoIP FP audio type names G.711 as
  typical.) The SIP stack needs G.711 whatever the air codec is.
- A jitter buffer and drift handling between the DECT frame clock and the far end's RTP clock.
- DTMF: map handset keypad messages to RFC 4733.

Where it runs: (a) S3 with a W5500 Ethernet controller (pocket-dial already supports W5500 boards), DECT on one
core; or (b) S3 as radio only, linked to a second processor that does SIP. (b) isolates the hard real-time radio
loop from the network; (a) is one board. The radio driver locks interrupts for the duration of a capture, so (a)
needs measurement before choosing (**assumed**).

## 8. Size and order of work

Size reference points (sourced file sizes from the GitHub trees, not line counts):

- ESP-DECT: minimal FP, no ciphering. `components/dect_phy` C sources total about 70 kB including G.726, plus a
  33 kB `fp_mac.c`. The SIP side is Python on a PC.
- openDECTcell: CAT-iq base where a DECT chip does radio and timing. `src/libopendectcell` about 756 kB of C and
  headers, the daemon about 336 kB, tests about 552 kB.

Estimates for our code, in lines of C without tests. All **assumed**, expect errors of a factor of two.

| Order | Piece | Lines | Host testable | Exit test |
|---|---|---|---|---|
| 1 | Receive chain and A-field/RFPI (this run) | 1-2k | yes | RFPI of the owner's base |
| 2 | Full MAC parsing: system information, capabilities of the owner's base | 1k | yes | Decode matches the base's behaviour |
| 3 | Paper compliance analysis: monitoring, timing, power. **Gate before any transmit** | - | - | Written go / no-go |
| 4 | Frame builder, scrambling, CRCs, beacon scheduler | 1-2k | builder yes; timing no | Handset sees the base |
| 5 | MAC bearer setup and maintenance | 2-3k | state machine yes | Duplex bearer stays up |
| 6 | DLC (LAPC, Lb) | 1-1.5k | yes | Segmented messages round trip |
| 7 | NWK mobility, DSAA/DSAA2 | 2-3k | yes | One handset registers with a PIN |
| 8 | Call control and G.726 | 2k | yes | Echo call |
| 9 | SIP UA, RTP, jitter buffer | 3-5k, less if reused | yes | Call to a pocket-dial extension |
| 10 | Encryption; then wideband, more handsets, CLIP name | 3k+ | partly | Ciphered call |

Steps 4 onwards need transmission, which is outside this run's scope.

Testing without transmitting: layers 6 to 9 are pure message processing and can be built against spec-derived
vectors. Do not use one implementation's output as the only expected value.

## 9. Open implementations and licences

Licences as reported by the GitHub API or the repository's files on 2026-12-24. Per-file headers were not audited.

| Project | What it is | Licence | Use to us |
|---|---|---|---|
| [ESP-DECT](https://github.com/ESP-DECT/esp-dect) | ESP32-S3 FP (and experimental PT): PHY to call control, DSAA, G.726 | AGPL-3.0 overall; its `esp_sdr` is GPL-3.0 from NoModem; stack files "GPL-3.0-or-later or AGPL-3.0-or-later, as each file header says" | Feasibility evidence. Do not copy unless a file's own header is GPL and the owner agrees |
| [openDECTcell](https://github.com/openDECTcell/opendectcell) | OpenWrt base on FRITZ!Box DECT chips: DLC, NWK, GAP, CAT-iq, G.722, SIP via baresip. Radio/MAC timing and cipher are in the chip. EU | GPL-2.0-or-later (kernel parts GPL-2.0-only); DSAA from public descriptions; says about 99 % AI written | Best reference and possible source for layers 5 to 8. Its or-later userspace can go into a GPL-3 work |
| [libdect](https://git.osmocom.org/dect/libdect) and OsmocomDECT ([project](https://osmocom.org/projects/dect)) | Linux NWK library; kernel PHY/MAC/DLC for Sitel chips; Asterisk driver. Mailing list activity seen 2011-2013 | libdect `COPYING` is GPL-2.0; "or later" per file not verified | Reference for behaviour; check headers before copying (GPL-2.0-only would not combine) |
| [gr-dect2](https://github.com/pavelyazev/gr-dect2) | GNU Radio receive and voice decode | GPL-3.0 | Independent PHY cross-check |
| [re-DECTed](https://github.com/znuh/re-DECTed) | DECT receive to Wireshark | GPL-2.0 (only/or-later not verified) | Cross-check |
| [DeDECTive](https://github.com/SarahRoseLives/DeDECTive) | HackRF DECT 6.0 scanner and voice decoder | MIT | Its voice interception functions are out of scope |

The DECT-2020 NR (NR+) stacks that searches return are a different radio technology and do not help.

Upstream NoModem: the `esp_sdr` sources carry GPL-3.0-or-later SPDX headers; the repository's top `LICENSE` is
AGPL-3.0. Keep linking only the GPL parts.

## 10. Open questions, in the order to answer them

1. What do the owner's base and handsets advertise (GAP, CAT-iq, DSAA2, DSC2, carriers)? Receive-only answers part
   of this.
2. Can the raw-I/Q path meet FCC 15.323 monitoring and timing? If not, is US transmission acceptable at all?
3. Do the owner's handsets register to a non-vendor base?
4. Is ESP-DECT's two-way audio reproducible? (Requires transmitting; owner decision, not this run.)
5. Is implementing DSAA from public research acceptable?
6. One board with Ethernet, or two chips?

If answer 2 or 3 is no, the practical alternative for pocket-dial is a certified DECT base that speaks SIP, or
openDECTcell on a supported router (**assumed**; openDECTcell is EU-tested only and its US band use was not checked).
