# StickS3 K150

[Board documents and revisions](../../SOURCES.md#board) ·
[SoC clocks](esp32s3.md) · [Infrared](infrared.md)

Read M5Stack's V0.6 schematic from power source to load. Sheet 1 shows
the domains. Use the individual nets on sheets 2–4 to resolve labels.
Names below refer to **S3** GPIOs unless prefixed with PM1. The seven-bit
I²C addresses share SDA G47 and SCL G48.

| Powered circuit | Connections | What can change independently |
| --- | --- | --- |
| PM1, L0 | 0x6e, Power key, PM1 GPIO1 to G13, reset and boot control | Resetting the S3 can leave PM1 running. Power input, charging and key state belong to the board. |
| BMI270, L1 | 0x68, interrupt to PM1 GPIO4 | Motion acquisition can continue with the S3 asleep and the screen dark. |
| PICO-1, L2 | Front G11, Side G12, USB D− G19 and D+ G20 | Front and Side are active low. The power key goes through PM1. |
| Display, L3B | PM1 GPIO2 enables the rail. G39 data, G40 clock, G41 CS, G45 D/C, G21 reset, G38 backlight | Panel RAM, display enable and light output are separate. |
| Audio | PM1 GPIO2 also enables L3B_AU. ES8311 at 0x18, G18 MCLK, G17 BCLK, G15 WS, G14 to codec, G16 from codec | Codec power and amplifier control (PM1 GPIO3) are separate. Follow the supply and bus isolation on sheet 3. |
| IR transmitter | External 5 V path, G46 gates Q1 on sheet 4 | With battery alone and boost disabled, the gate can toggle without providing emitter power. |
| Expansion | Sheet 4 CN2 pin 16 to G5, pin 1 ground | The user fits the BPV10NF here. A bare board has no such load. |

The power diagram calls board states L0 through L3B. ESP-IDF light sleep
is a processor state. Use actual rail changes to decide which devices
lose configuration. A CPU restart, PM1 reset and loss of all power should
produce different histories.

## Power and buttons

M5PM1 manual v1.9 sections IV–V and revision history give useful ways to
challenge [board.c](../../main/board/board.c).

- Read hardware and software revisions (0x02, 0x03). The history records button
  status at HW5/SW6. Earlier behavior needs its own evidence. For the
  documented interface, a short press between reads of 0x48 leaves bit 7
  set until read. Bit 0 follows the level. Read twice after release.
  Expect 0x80 then 0x00 for an otherwise idle key.
  The [K150 tests](https://github.com/lumirth/esp32sim/blob/316e036e3f6202b19f02af578d1471c00d74882c/esp32s3/src/board/k150/mod.rs)
  cover a tap between reads and watchdog reset in active and sleeping states.
- Register 0x09 selects 100 or 400 kHz and the idle timeout. With idle
  sleep enabled and actually entered, the first I²C transaction wakes PM1
  and fails. Test a retry and a retained controller. Stickwalker writes
  zero to disable idle sleep and choose 100 kHz. Devices on the same bus
  can use different speeds on subsequent transactions.
- PWR_CFG (0x06) bit 3 enables boost. Its documented default 0x17
  has that bit clear. M5Stack's product guide p. 8 describes what
  `M5.begin()` enables. Stickwalker initializes PM1 directly and clears
  boost in normal use. [Connect](../../main/infrared/link.c) powers
  the transmitter for the exchange, allowing at least 5 ms before
  the first burst. It releases boost afterwards, retrying on a bus
  fault. An externally supplied header keeps its own power.
  On sheet 2 U6 feeds Internal_5V from USB. D10 blocks reverse current
  from Internal_5V toward GROVE_5V. J2 pins 6 and 8 carry GROVE_5V to
  CN1 pins 5 and 7. Model boost or a separate supply at that node.
  After release the fitted output switch leaves the capacitors charged.
  At 54 µF a 0.5 mA load takes about 108 ms to lose the first volt.
  A quick restart can therefore see a plausible supply for only a few
  more flashes. For 450 ms after switching off, recheck a charged output
  every 20 ms. Enable boost as soon as the input indication clears and
  the rail falls below 2.4 V. Leave a sustained 4–5.5 V input alone.
  An intermediate voltage after that interval fails the supply check.
- GPIO direction, latch, drive and mux all matter. Verify a latch write
  while the pin is still an input cannot energize a load. Check retention
  across each kind of reset. WDT_CNT (0x0a) uses seconds, zero disables it,
  and 0xa5 at WDT_KEY (0x0b) reloads it. The firmware chooses 90 seconds.
  Test a missed feed and a different valid timeout.
- Separate the supply status at 0x04, battery reading at 0x22 and USB
  host traffic. The runner supplies 3900 mV. K150 keeps the battery, USB power
  and responding host independent. The product guide's load examples are
  insufficient to predict battery life or transient brownout.

## Motion

Bosch BMI270 rev 1.6 §4.4, p. 25 and footnote 4 specify initialization.
Track reset, power save, accepted transfers, upload address, completion and
status in device time. Check the following independently.

1. After disabling advanced power save, allow at least 450 µs or 12 sensor
   ticks per Bosch before preparing the upload. Measure the interval on
   the bus. Section 6 also gives interface idle constraints by mode.
2. The 8192-byte configuration can be split. INIT_ADDR advances in
   16-bit words. After 128 bytes the next address is 64. Try 64-byte
   chunks too. A program advancing by bytes must be distinguishable.
3. Complete initialization once per reset. INTERNAL_STATUS.message should
   reach 1 within **20 ms** on successful initialization. A single early
   read may observe a pending device. Accept polling or a sufficient wait.
   The 22 ms requested by `init_imu` is a firmware choice.
4. Compare the uploaded stream to the independently retained Bosch
   `bmi270_config_file` when testing this profile. Its SHA-256 is
   `2d75e68e343a13ff99be98261dfbd99d9e8c6f267da9e3c5aeb883276ad178db`.
   The fork retains its own Bosch copy. Other valid
   Bosch configurations can exist. A fixture mismatch alone cannot predict
   an undocumented device error code.
5. Sensor time (p. 32, §5.2.24) wraps after 2²⁴ × 39.0625 µs = 655.36 s.
   Test around wrap without simulating the preceding ten minutes. With
   six-byte accelerometer frames at 25 Hz, 341 frames fit in 2048 bytes
   before other overhead. Check overwrite, drain during acquisition, and
   the 50 Hz live path against status and FIFO rules. A periodic stimulus
   exercises counting without establishing real gait accuracy.

## Display

M5Stack specifies ST7789P3. M5GFX's `specs::sticks3::panel_st7789v2`
names a compatible software setup, with 135 × 240 visible pixels offset
(52, 40). Keep controller identity, RAM coordinates and glass orientation
distinct. [display.c](../../main/board/display.c) sends a separate D/C
signal. Use Sitronix's **4-line** serial diagram (p. 38) even though the
SDK flag `SPI_DEVICE_3WIRE` selects a shared data line in the SPI driver.

At 40 MHz, the 25 ns write clock period exceeds the specified 16 ns minimum.
Also check CS, D/C and data setup and hold. At one bit per clock, RGB565
takes at least 96 µs per 240-pixel row, 768 µs per eight-row transfer and
12.96 ms per full image. Command and transaction overhead add to these
times. Halving SCLK must double the payload duration. A polled DMA transfer
cannot finish before the last bit leaves the wire.

Check reset release (p. 42), SLPOUT and SLPIN (pp. 144–146), and the
power sequence (§8.15) separately. The reset note calls for 5 ms before
commands and 120 ms before SLPOUT. After SLPOUT, distinguish the 5 ms
command interval from the 120 ms restriction on entering sleep again.
Use an asymmetric pattern with red and blue, rotate both ways, and check
backlight duty separately from the RAM contents.

### During Connect

G38 switches the backlight through Q6 and R27 on sheet 3. U5 feeds
that load from the processor's 3V3_L2 rail. One 5 kHz PWM cycle gives
two changes of load. In a 100 ms listen that's 1,000 edges even when
the player and the picture are perfectly still. A quiet SPI bus alone
does very little about this.

During the exchange, use **256 ticks out of 256**. The brightest ordinary
setting, 255, still switches. Move dimming into the four palette entries
before raising G38. For an old duty fraction $d$, scale each channel by
$d^{1/2.2}$ and round to RGB565. This estimates the light output using
the panel's nominal gamma. The lowest settings lose some color depth.
Allow the PWM change to latch before calibration, hold through the last
reply, then restore the selected duty and redraw in the original palette.
The [board observer](../../sim/src/optical.rs) checks both the electrical
state and peak light in the rendered picture.

## Audio

[audio.c](../../main/board/audio.c) requests 48 kHz Philips I²S with two
16-bit slots. Expect 32 BCLK periods per frame (1.536 MHz nominal) and
the MSB one BCLK after WS changes. Check the selected MCLK and dividers,
DMA refill and underrun, then the codec power, routing and mute state.
The ES8311 short datasheet describes interfaces. Espressif's
`es8311_set_mute` corroborates the use of 0x60 in register 0x31.

The schematic identifies AW8737A where the product summary says AW8737.
Use the A variant's one-wire mode description (pp. 19–20) for this board
revision. A rising edge from shutdown selects mode 1. PM1 also supports
pulse generation via 0x53. Observe the resulting pin waveform even if a
different program drives the GPIO directly. Codec readback cannot prove
audible output. Exact acoustics, mic response and rail transients remain open.
