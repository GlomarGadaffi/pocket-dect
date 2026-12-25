# DECT / DECT 6.0 PHY and MAC facts for the receive chain

Scope: what a receive-only decoder needs to find a burst and read the base station identity (RFPI).
Research date 2026-12-24. Nothing here was measured on hardware.

Labels used below:

- **[spec]** read from the cited ETSI or FCC text.
- **[impl]** read from a third-party implementation's source.
- **[computed]** produced by a throwaway script (not in the repo) from the spec rule.
- **[inferred]** or **[assumed]** not stated by any source read; treat as unconfirmed.

## 1. Sources

| Tag | Document | URL |
|---|---|---|
| P2 | ETSI EN 300 175-2 V2.9.1 (2022-03), Physical layer | https://www.etsi.org/deliver/etsi_en/300100_300199/30017502/02.09.01_60/en_30017502v020901p.pdf |
| P3 | ETSI EN 300 175-3 V2.9.1, MAC layer | https://www.etsi.org/deliver/etsi_en/300100_300199/30017503/02.09.01_60/en_30017503v020901p.pdf |
| P6 | ETSI EN 300 175-6 V2.9.1, Identities and addressing | https://www.etsi.org/deliver/etsi_en/300100_300199/30017506/02.09.01_60/en_30017506v020901p.pdf |
| FCC | 47 CFR Part 15 Subpart D (eCFR, version dated 2026-09-01) | https://www.ecfr.gov/current/title-47/chapter-I/subchapter-A/part-15/subpart-D |
| GRD | gr-dect2 (GNU Radio decoder) | https://github.com/pavelyazev/gr-dect2 (`lib/packet_decoder_impl.cc`, `lib/packet_receiver_impl.cc`) |
| WS | Wireshark DECT dissector | https://github.com/wireshark/wireshark/blob/master/epan/dissectors/packet-dect.c |
| DD | deDECTed (mirror) | https://github.com/haxorthematrix/deDECTed (`com-on-air_cs-linux/tools/dect_cli.h`) |
| CAP | Wireshark sample capture of a DECT base and call | https://wiki.wireshark.org/SampleCaptures#dect |

Master branches of GRD, WS and DD were read on the research date; they are not pinned.

## 2. US carriers (DECT 6.0, UPCS)

The US band is 1920-1930 MHz, emission bandwidth under 2.5 MHz (FCC 15.323(a)) [spec].

Five carriers, 1.728 MHz apart:

| Carrier number (as broadcast) | Fc (MHz) |
|---|---|
| 23 | 1921.536 |
| 24 | 1923.264 |
| 25 | 1924.992 |
| 26 | 1926.720 |
| 27 | 1928.448 |

- Number-to-frequency mapping: P2 annex F.2 table F.1, RF band `00001`, `Fc = 1881.792 + c * 1.728 MHz` for c = 10..63 [spec].
- That US DECT 6.0 handsets use exactly 23..27: DD `ch2etsi[]` lists 23-27 for "DECT 6.0, the US variant" [impl]. No ETSI text read here states it.
- That US bases announce RF band `00001` is [inferred]. Band `00010` also places 23 and 24 on the same two frequencies but has no US frequencies for 25-27 (P2 annex F.3).
- P2 table F.1 footnotes carriers 25 and 28 as normally unusable for an operator without the adjacent 5 MHz block. That is a licensed-band note; applying it to UPCS would be wrong [inferred].
- P2 annex F.7.0 note 2 confirms DECT operation in 1920-1930 MHz in the US but gives no carrier list [spec].
- European carriers, for comparison and for the capture below: c = 0..9, `Fc = 1897.344 - c * 1.728 MHz` (P2 4.1.1).

FCC limits that bound what a receiver sees [spec]:

- Carrier stability ±10 ppm (15.323(f)), about ±19 kHz here [computed]. ETSI allows ±50 kHz (P2 4.1.2). Design the receiver for ±50 kHz plus the S3's own oscillator error.
- Frame period 10 ms/X, frame rate stability ±10 ppm for multi-slot systems (15.323(e)).
- Peak power at most 100 uW x sqrt(emission bandwidth in Hz) (15.319(c)); about 120 mW for an assumed 1.5 MHz bandwidth [computed, assumed bandwidth].

## 3. Modulation

| Item | Value | Source |
|---|---|---|
| Symbol rate | 1152 ksymbol/s (1 bit per symbol for the sync field, header and A-field) | P2 4.2.1, 4.6 note |
| Modulation | GFSK, BT nominally 0.5 | P2 5.4.1 |
| Bit mapping | `1` = Fc + Δf, `0` = Fc - Δf | P2 5.4.2 |
| Nominal peak deviation Δf | 288 kHz (modulation index 0.5 [computed]) | P2 5.4.2 |
| Allowed deviation, `00001111` pattern | 259 to 403 kHz | P2 5.4.3 case A |
| Allowed deviation, other patterns (DSV <= 64) | 202 to 403 kHz | P2 5.4.3 case B |
| Receiver sensitivity requirement | -83 dBm at BER 0.001 (category B: -90 dBm, P2 annex G) | P2 6.2 |

Some phones may use 4-level or higher modulation for the B-field (P2 annex D). The S field is always 2-level (P2 4.6 note), and the A-field of the 2-level configurations is what this project decodes.

## 4. Frame, slot and packet

[spec: P2 4.2 to 4.7]

- Frame: 11520 bit periods = 10 ms. 24 full slots of 480 bits (416.67 us [computed]). Each full slot is two 240-bit half slots.
- Slots 0-11 are normally base (RFP) to handset (PP); 12-23 handset to base. A base slot K pairs with handset slot K+12.
- 16 frames make a multiframe (160 ms [computed]), P3 6.2.2.1.1.
- A packet starts at the first bit of the slot (f0; P00j may also start at f240).

| Packet | S field | D field | Total | On air [computed] | Use |
|---|---|---|---|---|---|
| P00 | p0..p31 | p32..p95 = A-field only | 96 bits | 83.3 us | dummy bearer, short connectionless |
| P32 | p0..p31 | p32..p419 = A 64 + B 320 + X 4 | 420 bits (424 with optional Z) | 364.6 us (368.1) | telephony, dummy bearers too |

- Z field: optional copy of the 4 X bits after the packet (P2 4.8).
- Optional prolonged preamble: 16 more alternating bits before p0 (P2 annex C).
- During ramp-up the transmitter sends either more preamble or unmodulated carrier (P2 4.9). Do not rely on anything before p0.
- P3 6.2.1.1: A-field bit a0 is d0 = p32; a63 = p95.

Timing tolerances (P2 4.2.2-4.2.4): single-carrier-pair base timer within 10 ppm, multi-channel base 5 ppm (10 at extremes), handset 25 ppm; base packet jitter under ±1 us.

## 5. Synchronisation field (preamble and sync word)

[spec: P2 4.6] s0 is transmitted first. Written s0..s31, left to right:

| Direction | s0..s15 preamble | s16..s31 sync word | As 32-bit hex, s0 = MSB |
|---|---|---|---|
| Base (RFP) | `1010101010101010` | `1110100110001010` | `0xAAAAE98A` |
| Handset (PP) | `0101010101010101` | `0001011001110101` | `0x55551675` |

The two are exact complements. GRD matches `0xAAAAE98A` and its complement [impl]; WS labels `0xE98A` base and `0x1675` handset [impl]. CAP stores only the last 24 preamble-field bits as `aaaaaa` before `e98a`.

Consequence: if the I/Q path inverts the spectrum (I and Q swapped, or a low-side mix), a base burst looks exactly like a handset burst with every bit inverted. The R-CRC catches this: complementing all 64 A-field bits of a valid codeword never yields a valid codeword [computed; the CRC is affine, so one example settles all]. Determine the polarity of the esp_sdr path by test, not by trusting the sync direction.

A burst detector that matches 32 bits also fires on noise; accept a packet only after the R-CRC passes.

## 6. A-field

[spec: P3 6.2.1.2, 7.1]

```
a0..a7   header H = TA(a0..a2) | Q1/BCK(a3) | BA(a4..a6) | Q2(a7)
a8..a47  tail, 40 bits
a48..a63 R-CRC
```

Bits are transmitted a0 first. Numbers in messages are MSB first (P3 7.0). So packing the received bits into bytes MSB-first gives `byte0 = header`, `bytes1..5 = tail`, `bytes6..7 = R-CRC`, and `TA = byte0 >> 5`.

Tail types, TA = a0a1a2 (P3 table 7.1):

| TA | Meaning |
|---|---|
| 000 / 001 | CT: higher-layer signalling data, packet number 0 / 1. **Do not decode or store (project scope).** |
| 010 | depends on BA and direction: NT on a connectionless bearer, or Nt on a DummyPointer / ULE variants |
| 011 | **NT: identity (RFPI)** |
| 100 | **QT: system information; sent by the base in frame 8, so it marks the multiframe** |
| 101 | a3..a7 recoded (escape, mesh dummy bearer) |
| 110 | MT: MAC control |
| 111 | from base: PT paging. From handset: MT "first PP transmission" |

BA (a4..a6) says what the B-field carries (P3 table 7.2). `111` can mean no B-field. The captured dummy-bearer headers are `0x6E` (TA=011, BA=111) and `0x8E` (TA=100, BA=111).

### Which frames carry what (base transmissions, P3 table 6.18)

| Frame | Priority |
|---|---|
| 0, 2, 4, 6, 10, 12 | PT, else NT |
| 8 | QT |
| 14 | NT |
| odd frames | MT, else CT, else NT |

So NT is guaranteed at least once per multiframe (frame 14) on each continuous-broadcast bearer. Handsets send NT, carrying the base's RFPI, in odd frames (P3 table 6.19).

### Is there always something to hear?

Each base must keep at least one bearer with continuous broadcast, a dummy bearer if nothing else, transmitted in every frame (P3 5.7.1.1, 5.5.2) [spec]. Exception: "no-emission" mode (P3 9.4), where the base stops transmitting. Many consumer phones advertise an "eco" mode; whether it is this mode or only reduced power is [assumed], so test with eco mode off.

## 7. R-CRC

[spec: P3 6.2.5.2]

- Generator `x^16 + x^10 + x^8 + x^7 + x^3 + 1`, i.e. `0x0589` without the x^16 term (`202611` octal).
- Data is a0..a47, a0 as the highest-order term. Initial value 0, no bit reflection.
- Remainder is placed in a48..a63, high-order first.
- **Only the last check bit (a63, the x^0 term) is inverted**: `rcrc = remainder ^ 0x0001`.
- Receive check: invert a63, then the 64-bit word is divisible by the generator.

This is not CRC-16/CCITT and not init-0xFFFF. GRD (`calc_rcrc`, nibble table, `crc ^ 0x0001`) and WS (`calc_rcrc`, `gp=0x0589`, `crc^=1`) agree [impl].

### Worked example

Data `6E 00 4E B4 BD 50` (header 0x6E, NT tail from CAP). CRC register after each byte, starting from 0 [computed]:

| byte | 6E | 00 | 4E | B4 | BD | 50 |
|---|---|---|---|---|---|---|
| register | E797 | 96C4 | 1883 | C7DE | 7723 | 8A9F |

Final: `8A9F ^ 0001 = 8A9E`. A-field on air: `6E 00 4E B4 BD 50 8A 9E`.

Cross-check: a polynomial long division written from the spec, a port of GRD's table code and a port of WS's loop gave the same result for this input, for the vectors in section 11, and for 20000 random 48-bit inputs (0 disagreements); the receive check leaves remainder 0 [computed].

**Limit:** no published over-the-air or ETSI worked R-CRC example was found. CAP stores `00 00` in both R-CRC positions of every record (none of its 8074 records verifies), so it cannot confirm the CRC. The value `8A9E` rests on the spec text plus agreement of three implementations.

## 8. RFPI

The NT tail is the RFPI, a8..a47, least significant bit in a47 (P3 7.2.2). 40 bits:

```
E (1) | PARI | RPN
PARI = ARC (3) | ARD (rest)
```

E = 1 means a secondary-identity (SARI) list is available. ARC codes: A=000, B=001, C=010, D=011, E=100 (P6 table 7.2).

| Class | Typical use | Layout after E (bits) | Source |
|---|---|---|---|
| A | residential and small PBX | ARC 3, EMC 16, FPN 17, RPN 3 | P6 5.1 |
| B | larger private systems | ARC 3, EIC 16, FPN+FPS 12, RPN 8 | P6 5.2 |
| C | public access | ARC 3, POC 16, FPN+FPS 12, RPN 8 | P6 5.3 |
| D | GSM/UMTS operators | ARC 3, GOP 20, FPN 8, RPN 8 | P6 5.4 |
| E | handset-to-handset | not read | P6 5.5 |

Example: `00 4E B4 BD 50` -> E=0, class A, EMC `0x04EB`, FPN `0x097AA`, RPN 0 [computed]. It matches the RFPI in the capture's file name, `00_4e_b4_bd_50`, which is independent of this project's code.

Print the RFPI as five bytes; decode class fields only for display.

## 9. Qt messages (TA = 100)

QH = a8..a11 (P3 7.2.3 and the clause for each value):

| QH (hex) | Message |
|---|---|
| 0, 1 | static system information (the low bit, a11, is normal/reverse half frame) |
| 2 | extended RF carriers part 1 |
| 3 | fixed part capabilities |
| 4 | extended fixed part capabilities |
| 5 | SARI list contents |
| 6 | multiframe number |
| 7 | escape |
| 9 | extended RF carriers part 2 |
| B, C, D, E | transmit information, capability extensions, extended static info |

### Static system information, QH = 0/1 (P3 7.2.3.2)

| Bits | Field |
|---|---|
| a8..a11 | `000` + NR |
| a12..a15 | SN: slot pair number 0..11 |
| a16..a17 | SP: `00` = S field starts at f0, `10` = at f240 |
| a18 | escape broadcast |
| a19..a20 | number of transceivers |
| a21 | extended RF carrier message follows |
| a22..a31 | availability of carriers 0..9 (a22 = carrier 0) |
| a32..a33 | spare, 0 |
| a34..a39 | **CN: carrier number of this transmission** |
| a40 | extended static info available |
| a41 | spare |
| a42..a47 | PSCN: primary receiver scan carrier for the next frame |

CN and SN let the receiver check where it thinks it is tuned. On a US base CN should read 23..27 [inferred]; what such a base puts in a22..a31 was not determined.

### Extended RF carriers part 1, QH = 2 (P3 7.2.3.3)

a12..a34 are availability bits for carriers 10..32 (bit ax is carrier x-2, so carriers 23..27 are a25..a29); a35..a39 RF band number (a39 = LSB); a40 part 2 follows; a41 spare; a42..a47 number of carriers scanned.

### Multiframe number, QH = 6 (P3 7.2.3.7)

a12..a23 fixed `1111 0000 1111`, a24..a47 the multiframe number (modulo 2^24, LSB in a47).

### Nt on other bearers

TA = 010 with BA = 111 is identity on a DummyPointer bearer, used to wake from "no-emission" mode (P3 table 7.1). Its layout was not studied; an ordinary dummy or traffic bearer uses TA = 011.

## 10. B-field scrambler

Recorded for completeness and for the test-burst generator. The project does not descramble or decode over-the-air B-fields.

[spec: P3 6.2.4, figure 6.14]

- Applies to the B-field except the X bits. The S field and A-field are not scrambled.
- Five-stage register Q0..Q4, feedback `Q0 <- Q1 XOR Q4`, shift Q0 -> Q4. Output is Q4.
- Initial state: Q3 = Q4 = 1, and `f = Q2*4 + Q1*2 + Q0`, where `f = frame number mod 8`.
- Output is XORed with an inversion flag that starts at 1 and toggles when the register leaves the all-ones state.
- Result has period 62 bits [computed]. `b'[i] = b[i] XOR sf[i]`.

Test vectors:

- **Independent:** P3 annex E table E.1 gives b0..b15, b78, b79 and b317..b319 for all eight sequences. A model built from the bullets above matched all 21 listed rows [computed].
- First 64 bits per f, MSB = first bit, derived by the same model and equal over 248 bits to GRD's `scrt` rows for f = 0..7 [computed, impl]:

| f | bytes |
|---|---|
| 0 | `3B CD 21 5D 88 65 BD 44` |
| 1 | `32 DE A2 77 9A 42 BB 10` |
| 2 | `2D EA 27 79 A4 2B B1 0C` |
| 3 | `27 79 A4 2B B1 0C B7 A8` |
| 4 | `19 6F 51 3B CD 21 5D 88` |
| 5 | `13 BC D2 15 D8 86 5B D4` |
| 6 | `0C B7 A8 9D E6 90 AE C4` |
| 7 | `79 A4 2B B1 0C B7 A8 9D` |

## 11. Test vectors

### Tails from a real base station (CAP)

File `dump_2009-02-02_23_17_18_RFPI_00_4e_b4_bd_50.pcap.gz`. A European capture, so carrier numbers are 0..9. Record layout observed: 14-byte Ethernet header (type 0x2323), 1 mode, 1 channel, 2 slot, 1 frame, 1 RSSI, 3 preamble, 2 sync, 8 A-field, 40 B-field. The header and tail bytes are from the capture; the R-CRC column is **[computed]** because the capture holds zeros there.

| Header + tail | R-CRC | Expected decode | Independent confirmation |
|---|---|---|---|
| `6E 00 4E B4 BD 50` | `8A9E` | NT, RFPI 00 4E B4 BD 50 | file name |
| `8E 0A 03 FF 02 07` | `7AED` | QT static: NR=0, SN=10, SP=0, carriers 0-9 all available, CN=2, PSCN=7 | SN and CN equal the record's slot 10 and channel 2 |
| `8E 0A 03 FF 02 05` | `71FF` | same with PSCN=5 | same |
| `8E 6F 0F F9 27 1F` | `7C9E` | QT multiframe number `0xF9271F` | spare bits read `F0F` as P3 requires |
| `8E 30 51 10 CA 00` | `EC05` | QT fixed part capabilities (bits not decoded here) | none |

The same file contains a recorded phone call, including B-field audio. Only A-fields of NT and QT records were examined, the B-field was not read, and the download was deleted. Do not add the capture to the repo; the bytes above are enough.

### Edge vector

Data `00 00 00 00 00 00` gives R-CRC `0001` [computed; follows directly from the spec rule].

### What a host test still lacks

- An R-CRC taken from a transmitter independent of these three codebases. First bench capture of the owner's base supplies it: a burst whose R-CRC passes and whose CN and SN agree with the tuned carrier and timing.
- Any I/Q-level reference recording of a US base. None was looked for beyond the sources above.

## 12. Decoder acceptance rules that follow

1. Correlate for `0xAAAAE98A` (and `0x55551675` only to identify handset bursts); test both bit polarities during bring-up.
2. Take 64 bits after the sync word; require the R-CRC.
3. TA = 011: record RFPI. TA = 100, QH 0/1: cross-check CN and SN. QH 2: record RF band.
4. Ignore all other tail types and never touch bits after a63.
5. Require the same RFPI in two or more CRC-good bursts before reporting it (a 16-bit CRC passes about 1 in 65536 random words [computed]).

## 13. Not verified

- US RF band number broadcast, and the a22..a31 / CN values on a real US base.
- Spectrum polarity of the esp_sdr I/Q path.
- R-CRC against any independent on-air value.
- Behaviour of consumer "eco" modes.
- RFPI class E layout; Nt on DummyPointer bearers; Qt capability bit meanings.
- Whether later ETSI editions than V2.9.1 exist was not checked beyond the ETSI delivery directory listing, where 02.09.01 was the newest entry for parts 2, 3 and 6.
