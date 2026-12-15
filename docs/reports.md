# Reading a Connect report

A report answers three different questions. How far did the game get?
What bytes did the Stick send and hear? Which observations led the reader to its
decision?

[Export the attempt from Desktop](../crates/sw-desktop/README.md#diagnostics)
and open the HTML file. Everything it uses travels in that file.

## Follow the turns

**Conversation** opens on a retained issue or the final turn. Each row describes one
transmission or one listen. Times are in milliseconds since the Stick
started the link. Select a row to see the duration, work between turns,
checksum and session token. Use the arrow keys to walk back through a
transfer. **Issues** picks out quiet listens, unreadable bursts,
checksum errors, transmitter faults and searches that kept the previous
setting. **Incoming** includes quiet and unreadable listens. **Outgoing**
includes failed sends.

* A discovery byte stands alone. A normal packet has an eight-byte
  header and up to 128 bytes of payload. **Show wire bytes** applies
  the same XOR as the game. Several cartridge commands can arrive
  together with the eight-byte close.
* Quiet means the sampler waited without triggering. An unreadable
  burst triggered but failed the timing or length checks. A checksum
  mismatch means the reader published bytes and packet integrity failed.
  A valid packet can still be out of sequence or belong to another session.
* TX time spans submission to the RMT driver through completion. RX time
  spans sampling, including the quiet gap. Decoding, drawing and saving
  occupy time between turns. A long pause near a confirmation is a
  good reason to examine the write schedule.
* **Completed** means the Stick finished the exchange and saved the result. Read the
  [peer's view of that turn](protocol.md) alongside what the player saw.
  In particular, an outgoing receipt alone cannot tell us who heard it.

### How can a failed transfer have an empty Issues list?

Look at the last three turns of [`collection`](../sim/README.md#what-each-case-observes).
The Game Card sends `24` (Ping), the Stick answers `26` (Pong) and
the next thing it hears is `F4` (Close). All three packets are valid.
All 75 listens produced readable bytes. The missing piece is the
[`66` command](protocol.md#what-the-game-asks-the-walker-to-save)
that tells the walker to finish collection. The close arrived during
that same listen.

The Stick kept the gifts. The Game Card had already read them.
That's why the report says **Check the other device**. A replay
can reproduce the close perfectly without telling us whether the
other player saved. To investigate this sort of failure, read
**All turns** around the decision.

## Read the instrument

Expand **Diode** to see what the three contacts did just before
Connect. The numbers are falling and rising times in 240 MHz cycles.
**Empty** means G5 held a charge but moved as quickly as the two
neighboring pins. **Ready** can come from a slower swing, a discharge
under light, or a successful active recharge in strong light. The
[inspection](../infrared/node.md#finding-the-diode) stays in the report
even if you unplug the diode while looking at the result screen.

A **Check diode wiring** result points to touching leads or
a reversed diode. Before calibration the Stick charges G5 with its
lowest drive strength and checks it after 1 and 5 µs. A correctly seated
diode charges in tens of nanoseconds. Even a steady 490 µW/cm² yields
about 29 µA at 60 µA per mW/cm². That can compete with a pull-up but
leaves ample room under the roughly 5 mA drive. A reversed diode
conducts forward, holding the pin near ground. If both checks read low
the Stick stops driving and the game reports a connection error. An empty socket
can still charge. Use **Stick Settings → Diode guide** to check the
[orientation](hardware/infrared.md#fitting-the-bpv10nf).

The plot identifies the exact turn you can replay. Usually that’s
the final listen. A rejected burst can be followed by another listen
within the same timeout. If all the Stick hears afterward is silence,
it keeps the failed decision. It parks that window in unused space at
the end of the turn log before listening again or sending a new probe.
The next burst takes its place and frees the space for the transfer.
Each step counts how many of eight reads returned high. Under light the
count falls on either slope. The orange line marks confirmation,
three samples after the second [qualifying dip](../infrared/design.md).
Look just to its left for the first flash. An isolated dip can appear
in a quiet listen without opening a packet. The reader can
look back through 512 earlier samples. Choose **Fit** to see the whole
retained window, then zoom and pan. In a long quiet listen this is the
last 16,384 samples.

Before every send the Stick checks the setting in the expected quiet
interval. The ordinary working band is **4–6/8 high**. If any of the four
paired observations falls outside that band the Stick searches again.
It can also change settings within the band, for instance if the
background brightened during discovery or the next wait is shorter.
Choose **Recalibrations** to jump to those sends. A run of checks tending
toward zero means earlier discharge or a later return. Watch the following
listen to see which pull sequence and read spacing the Stick chose. A
failed search keeps the last usable setting.

The **final delay shift** on an incoming row measures tracking during
that listen, in loop iterations relative to its opening setting. A
negative shift moves the reads earlier. The loop can move up to 128
iterations earlier or 127 later. Each setting gets the travel that
fits its [bank period](../main/infrared/radio.h), leaving at least
one iteration in the final delay.
Look for **tracking limit** on successive listens when the background
changes quickly. The detailed [measurement design](../infrared/design.md)
explains how to distinguish those shifts from individual flashes.

Expand **Calibration** to see every question from the opening search.
Compare the first setting with the retained listen. For example, a transition
from open → open → down to down → open → up means the Stick changed
from reading a falling voltage to reading its return. The battery reading
comes from the start of the attempt. Minimum free memory describes the
low points since boot.

## Reproduce the decision

Use the firmware revision in the report. With Python 3 and a C compiler
on macOS or Linux, run from the repository root.

```sh
python3 tools/replay.py "Connect report.html"
```

The tool reads the embedded JSON without running the viewer. It
repeats the socket decision when the report includes that inspection.
For the optical exchange it compiles
the firmware's [calibration](../main/infrared/aim.c) and [reader](../main/infrared/read.c),
checks each requested gate against the recorded question, returns the ten
measured words and compares the chosen setting. It then gives the reader
the physical ring, absolute trigger and end indices and the setting used
for that listen. Reproducing a bad checksum is useful. It tells us how
the Stick arrived at those bytes even when the peer sent something else.
A mismatch names the first different decision. A later
firmware version can make different choices even with the same input.

The simulated board saves the binary report downloaded over USB.
Replay can give that file to the Desktop renderer in a temporary
directory. This path also needs the [Rust build tools](building.md).

```sh
sim/run collection
python3 tools/replay.py build/sim/collection.swir
```

To open that same example in a browser, keep a copy of the page.

```sh
cargo run --locked -p sw-host --example device -- report build/sim/collection.swir build/sim/collection.html
```

## Where the bytes live

[The recorder](../main/infrared/report.c) owns 64 KiB for turns and
192 calibration queries. It borrows the sampler's existing 32 KiB ring
after a listen. A subsequent check before transmission preserves
the ten overwritten words and the loop's dummy predecessor. Logging
occurs outside the sampling loop. The recorder does no flash writes.
If either log fills, its prefix stays intact and the viewer flags the
truncation.

STATUS appends the first 32 bytes of SWIR v1 to the diagnostics record.
Byte 5 carries the power source (bit 0 for USB), local publication (bit 1),
a full query or turn log (bits 2 and 3), a partner that may have saved
while this Stick kept its previous save (bit 4), two instrument bytes
after each 12-byte turn heading (bit 5) and a recent socket inspection
(bit 6). When present, the inspection follows the 88-byte header. It
contains three pairs of 16-bit counts, one byte each for the diagnosis
and charge test, and the age in milliseconds as a 16-bit integer. Each
send records the high-count range and check result. Each listen records
the three pulls, stride and signed delay shift. The 368 pages and their
replies take 63,296 bytes including those headings. Bytes 6 and 7 of
STATUS's SWIR prefix hold the game result and the first driver error. A missed reply after
publication leaves the save bit set.

Each REPORT request supplies the 64-bit start time and 32-bit byte
offset in little-endian order. The firmware returns up to 4,095 bytes
of that attempt inside the normal USB frame. [Desktop](../crates/sw-host/src/report.rs)
validates the lengths, turn totals and generation before saving the file.
The report shares no storage with an EEPROM transfer.
