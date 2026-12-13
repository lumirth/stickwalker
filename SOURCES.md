# Stickwalker sources

Start with the question. The linked notes follow the circuit or software path,
show the calculations and connect each estimate to its operating conditions.

| Question | Start here |
| --- | --- |
| Which clock advances during sleep? How long can flash or DMA occupy a bus? | [ESP32-S3 and esp32sim](docs/hardware/esp32s3.md) |
| Which devices share power? What does a successful write actually change? | [StickS3 wiring and components](docs/hardware/sticks3.md) |
| What reaches G5? What does the Stick emit? | [The two optical paths](docs/hardware/infrared.md) |
| What do we know about each Nintendo endpoint and its timing? | [Walker and cartridge](docs/hardware/peers.md) |
| What do the peers accept and save? | [Timed protocol experiments](docs/protocol.md) |
| What can the board simulator establish? | [Independent K150 checks](sim/README.md#two-views-of-a-conversation) |
| How do we know a receiver can distinguish two inputs? | [Infrared research guide](infrared/README.md) |

A schematic establishes connections for a board revision. A datasheet limit
travels with its test conditions. A driver shows what one program attempts.
Photographs can narrow a part family. Keep those distinctions when translating
a finding into code. When the choice of part or operating point changes a
conclusion, report both outcomes and the assumption that separates them.

## Board

- M5Stack [StickS3 K150][sticks3/board.pdf], 2026-12-04, pp. 6–13.
  [V0.6 schematic][sticks3/schematic.pdf], 2025-11-11. Sheet 1 maps power,
  2 implements power control, 3 covers the S3 and audio, 4 the daughterboard.
  Use [the shell drawing][sticks3/shell.stl] for the relative positions
  of the header and emitter opening.
  Check the [live product page](https://docs.m5stack.com/en/core/StickS3) for revisions.
- [M5PM1 manual v1.9][sticks3/pm1.pdf], register descriptions and revision
  history. Check hardware and software version before assuming a reset value.
- Bosch [BMI270 DS000-08 rev 1.6][sticks3/bmi270.pdf], §§4–6, and
  [SensorAPI configuration][sticks3/bmi270.c] at `41129fc`.
- Sitronix [ST7789P3 v1.0][sticks3/st7789p3.pdf], serial timing, reset,
  power and commands. Compare [M5GFX StickS3 settings][sticks3/esp32s3_board_data.hpp]
  at `504242a`, including the glass offsets.
- Everest [ES8311 rev 5.0][sticks3/es8311.pdf], [Espressif codec driver][sticks3/es8311.c]
  at `dc76461` and Awinic [AW8737A v1.2][sticks3/aw8737a.pdf].
- Vishay [BPV10NF rev 2.3][optics/bpv10nf.pdf] and Everlight
  [IR928-6C/F1 rev 4][optics/ir928-6c-f1.pdf]. The suffix matters for the
  optical ratings. Compare the [earlier F1][optics/ir928-6c-f1-rank.pdf]
  pulse conditions, [IR928-6C without F1][optics/ir928-6c-2003.pdf]
  figures 5–7 and [PT928][optics/pt928.pdf] detector sensitivity to estimate
  drive and output. Vishay, [Remote Control with IrDA Transceivers][optics/irda-remote.pdf],
  p. 8, discusses reception in the 930–960 nm band.

## Illumination

- [ASTM G173-03 spectra][optics/astm-g173.csv] via pvlib 0.13.1.
  Use the direct normal column. See the [reference conditions](https://www.nlr.gov/grid/solar-resource/spectra-am1.5).
- CIE 2019, [spectral luminous efficiency for photopic vision][optics/photopic.csv],
  [DOI 10.25039/CIE.DS.dktna2s3](https://doi.org/10.25039/CIE.DS.dktna2s3).
  [Illuminant A](https://www.cie.co.at/publications/colorimetry-part-2-cie-standard-illuminants-0)
  motivates the 2,856 K thermal comparison.

## Processor and tools

- Espressif [PICO-1 v1.2][esp32s3/pico.pdf] for the installed package,
  [S3 series v2.2][esp32s3/s3.pdf] for pin and memory specifications,
  [Technical Reference Manual v1.8][esp32s3/trm.pdf] for peripherals,
  [errata v1.4][esp32s3/errata.pdf] for silicon revisions and
  [design guidelines][esp32s3/guidelines.pdf] (2026-12-04) for integration.
- Espressif [Overview of Xtensa ISA][esp32s3/xtensa.pdf] at `0021604`.
  Its [scope](https://github.com/espressif/xtensa-isa-doc/tree/00216044559526727d058feffc8fd09957d96b19)
  excludes interrupt handling and cache behavior. Use the SDK's S3
  `xtensa/config/core-isa.h` for the configured options.
- [ESP-IDF 5.5.1](https://github.com/espressif/esp-idf/tree/fcae32885b0296b32044cb99ecbdc50d98dddb83)
  per [build instructions](docs/building.md), [firmware configuration](sdkconfig.defaults)
  and [ROM check](sim/run). The SDK and mask ROM are build inputs.
- [esp32sim fork](https://github.com/lumirth/esp32sim), pinned by the
  [simulator manifest](sim/Cargo.toml). See [local development](sim/README.md#working-on-esp32sim).
  The [experiment history](https://github.com/lumirth/esp32sim/blob/codex/connect/docs/experiments.md)
  and [evidence](https://github.com/lumirth/esp32sim/tree/codex/connect/docs/evidence)
  cover multiple chips and execution modes. Check which changes reached
  the pinned S3 code and which options the runner enables.

## Original equipment and software

- [Original walker code](pokewalker/upstream/src/support/ir.c) from
  [pw](https://github.com/lumirth/pw/tree/6dc7bc09950078fa3fe0dffa4dae34e9549a99da).
  [Native adaptations](pokewalker/README.md) are separate.
  [pret's HGSS reconstruction](https://github.com/pret/pokeheartgold/tree/1bb969ba758933a0bc319bbf4017ea0a2ffda588)
  supplies [overlay 112][peers/overlay-112.s] and
  [selects this SDK](https://github.com/pret/pokeheartgold/blob/1bb969ba758933a0bc319bbf4017ea0a2ffda588/subprojects/NitroSDK.wrap).
  Use its [page compressor][peers/mi-compress.c] with the overlay to
  [check the cartridge model](infrared/overlay/check.py) on an ARM CPU.
- Martin Korth's [GBATEK cartridge SPI notes](https://problemkaputt.de/gbatek-ds-cart-infrared-cartridge-spi-commands.htm)
  describe controller versions and packet buffering. Cross-check the
  [status command against HGSS](docs/hardware/peers.md#a-byte-we-can-follow-on-both-sides).
- Renesas [H8/38602R hardware manual rev 3.00][peers/h8.pdf] with the
  [H8/38606 addition TN-H8*-A414A/E][peers/h8-38606.pdf]. Read together.
- ST [M95512-W/R/DF SPI EEPROM][peers/m95512.pdf] for page size,
  status polling and the 5 ms programming comparison.
- Nintendo's [accessory manual][peers/pokewalker.pdf] and
  [HGSS booklet][peers/nintendo.pdf] describe user actions and outcomes.
- [Dmitry Grinberg's research](https://dmitry.gr/?r=05.Projects&proj=28.%20pokewalker)
  and [board photo][peers/walker.jpg], [iFixit teardown](https://www.ifixit.com/Guide/Pokewalker+Disassembly/163813)
  ([one face][peers/ifixit.jpg], [reverse][peers/ifixit-back.jpg]) and
  [Kako's comparison](http://www.kako.com/neta/2011-011/2011-011.html)
  ([cartridges][peers/kako7.jpg], [SoulSilver board][peers/soulsilver.jpg],
  [walker][peers/kako15.jpg]).
- For the [package estimates](tools/peer_height.py), use the
  [Bosch BMA150 outline][peers/bma150.pdf] and mamba2410's
  [bare 01][peers/bare-01.jpg], [bare 03][peers/bare-03.jpg],
  [wires 01][peers/wires-01.jpg] and [wires 03][peers/wires-03.jpg].
- [Asia Economy, 5 November 2009](https://www.asiae.co.kr/article/2009110515320698020)
  reports Korea Kodenshi supplying Nintendo DS infrared communication
  components from Q3 2009. Compare the [Japanese HGSS release](https://www.pokemon.co.jp/game/ds/hgss/),
  [Kodenshi group announcement](https://www.kodenshi.co.jp/top/2010/07/post-2456/)
  and [NewsPim, 28 July 2010](https://www.newspim.com/news/view/20100728000427).
- Kodenshi [KOI-6002A, 2008 archive][peers/koi-6002a.pdf],
  [KOI-6002A, 2011 archive][peers/koi-6002a-2011.pdf],
  [KOI-6002A(E)][peers/koi-6002ae.pdf], [KOI-6002AL][peers/koi-6002al.pdf],
  [KOI-6713B][peers/koi-6713b.pdf], [KOI-6713BT][peers/koi-6713bt.pdf]
  and [catalog][peers/kodenshi.pdf] (PDF p. 35).
  [Compare pinouts and timing](docs/hardware/peers.md#what-is-u5) before
  transferring any specification between sheets.
- AUK [6002AL][peers/auk-6002al.pdf], [6702ATS][peers/auk-6702ats.pdf]
  and [6713B][peers/auk-6713b.pdf] for conflicting ratings, order codes and RXD loads.
  [GBATEK component lists](https://github.com/RigleGit/gba-ds-3ds-specs/blob/main/nds/dscartridgesencryptionfirmware.md#ds-cart-infrared-component-lists)
  distinguish the earlier Walk with Me board from later cartridges.
- Other candidates and comparisons include [HSDL-3208][peers/hsdl-3208.pdf],
  [HSDL-3209][peers/hsdl-3209.pdf] and [TFBS4650 rev 2.7][peers/tfbs4650.pdf].
  See also [community research and credits](docs/references.md).

## Interfaces

- NXP [I²C UM10204 rev 7][standards/i2c.pdf] for addressing, ACK, repeated
  START and bus timing. [I²S UM11732 rev 3][standards/i2s.pdf] for bit and
  word select timing.
- USB-IF [USB 2.0 package][standards/usb2.zip], `usb_20.pdf` §§7.1.12, 8.4.3
  and ch. 9. [Publication page](https://www.usb.org/document-library/usb-20-specification).
- IrDA [Serial Infrared Physical Layer v1.4][standards/irphy.pdf] (archive
  mirror), waveform definitions, limits, background conditions in §A.1 and
  the example receiver calculations in Appendix B. Nintendo's messages
  and retries come from the endpoints.

## Local copies

The links above work independently. To keep searchable local copies, run from
the repository root with Python 3.10+ and curl.

```sh
python3 tools/sources.py fetch
python3 tools/sources.py check
```

`fetch` downloads missing files into `.sources/` and verifies each before
installing it. `check` works offline. The reference labels below double as
relative filenames in [SHA256SUMS](docs/hardware/SHA256SUMS). For example,
open `.sources/esp32s3/trm.pdf` or use `pdftotext -layout` to search it.
Git ignores this directory. Keep original files when moving the checkout,
especially for vendors that replace PDFs at the same URL. No build, simulator
run or routine test requires the collection.

For a new edition, inspect the title, revision, changed tables and assumptions.
Give it a distinct filename if both versions matter. Add the reference link
here and a reviewed SHA-256 line to the manifest. Use the digest to check
byte identity and the publisher to establish provenance. Cite public software
by commit and symbol. Keep retail images, personal data and private material
out of this collection.

[esp32s3/errata.pdf]: https://docs.espressif.com/projects/esp-chip-errata/en/latest/esp32s3/esp-chip-errata-en-master-esp32s3.pdf
[esp32s3/guidelines.pdf]: https://docs.espressif.com/projects/esp-hardware-design-guidelines/en/latest/esp32s3/esp-hardware-design-guidelines-en-master-esp32s3.pdf
[esp32s3/pico.pdf]: https://www.espressif.com/sites/default/files/documentation/esp32-s3-pico-1_datasheet_en.pdf
[esp32s3/s3.pdf]: https://www.espressif.com/sites/default/files/documentation/esp32-s3_datasheet_en.pdf
[esp32s3/trm.pdf]: https://www.espressif.com/sites/default/files/documentation/esp32-s3_technical_reference_manual_en.pdf
[esp32s3/xtensa.pdf]: https://github.com/espressif/xtensa-isa-doc/releases/download/latest/Xtensa.pdf
[optics/astm-g173.csv]: https://raw.githubusercontent.com/pvlib/pvlib-python/v0.13.1/pvlib/data/ASTMG173.csv
[optics/photopic.csv]: https://files.cie.co.at/Publications-datasets/CIE_sle_photopic.csv
[optics/bpv10nf.pdf]: https://www.vishay.com/docs/81503/bpv10nf.pdf
[optics/ir928-6c-2003.pdf]: https://www.100y.com.tw/pdf_file/23-EL-IR928-6C.pdf
[optics/ir928-6c-f1-rank.pdf]: https://img.eecart.com/dev/file/part/spec/IR928-6C%20F1%286-1%29-Everlight.pdf
[optics/ir928-6c-f1.pdf]: https://www.endrich.com/Datenbl%C3%A4tter/Sensoren/IR928-6C_F1%286-1%29.pdf
[optics/irda-remote.pdf]: https://datasheet.octopart.com/TFBS4710-TT1-Vishay-datasheet-12514678.pdf
[optics/pt928.pdf]: https://mm.digikey.com/Volume0/opasdata/d220001/medias/docus/7135/PT928-6C-F-Datasheet.pdf
[peers/auk-6002al.pdf]: https://datasheet.datasheetarchive.com/originals/library/Datasheets-UD4/DSAUD0078862.pdf
[peers/auk-6702ats.pdf]: https://datasheet.datasheetarchive.com/originals/library/Datasheets-UD4/DSAUD0078866.pdf
[peers/auk-6713b.pdf]: https://datasheet.datasheetarchive.com/originals/library/Datasheets-UD4/DSAUD0078867.pdf
[peers/bma150.pdf]: https://media.digikey.com/pdf/Data%20Sheets/Bosch/BMA150.pdf
[peers/kako7.jpg]: http://www.kako.com/neta/2011-011/photo7.jpg
[peers/kako15.jpg]: http://www.kako.com/neta/2011-011/photo15.jpg
[peers/bare-01.jpg]: https://raw.githubusercontent.com/mamba2410/reverse-pokewalker/7a409ff625e95457a55832a4e89ebdefa0c7cec6/pics/sideb-bare-01.jpg
[peers/bare-03.jpg]: https://raw.githubusercontent.com/mamba2410/reverse-pokewalker/7a409ff625e95457a55832a4e89ebdefa0c7cec6/pics/sideb-bare-03.jpg
[peers/wires-01.jpg]: https://raw.githubusercontent.com/mamba2410/reverse-pokewalker/7a409ff625e95457a55832a4e89ebdefa0c7cec6/pics/sideb-wires-01.jpg
[peers/wires-03.jpg]: https://raw.githubusercontent.com/mamba2410/reverse-pokewalker/7a409ff625e95457a55832a4e89ebdefa0c7cec6/pics/sideb-wires-03.jpg
[peers/h8-38606.pdf]: https://www.renesas.com/en/document/tcu/addition-h838606-group
[peers/h8.pdf]: https://www.renesas.com/en/document/mah/h838602r-group-hardware-manual?r=1052456
[peers/hsdl-3208.pdf]: https://mm.digikey.com/Volume0/opasdata/d220001/medias/docus/2381/HSDL-3208.pdf
[peers/hsdl-3209.pdf]: https://media.digikey.com/pdf/Data%20Sheets/Lite-On%20PDFs/HSDL-3209.pdf
[peers/ifixit-back.jpg]: https://guide-images.cdn.ifixit.com/igi/c2bIMlHQAkCgVY3J.huge
[peers/ifixit.jpg]: https://guide-images.cdn.ifixit.com/igi/Zf6WG52wPMYOwJSC.huge
[peers/kodenshi.pdf]: https://koreashop24.com/media/wp/2021/05/3.Catalog-ENGOPTO-Sensor_compressed.pdf
[peers/koi-6002a.pdf]: https://datasheet.datasheetarchive.com/originals/library/Datasheet-021/DSA00361527.pdf
[peers/koi-6002a-2011.pdf]: https://datasheet.datasheetarchive.com/originals/library/Datasheets-SW12/DSASW00221007.pdf
[peers/koi-6002ae.pdf]: https://datasheet.datasheetarchive.com/originals/library/Datasheets-SW12/DSASW00221006.pdf
[peers/koi-6002al.pdf]: https://datasheet.datasheetarchive.com/originals/library/Datasheets-SW12/DSASW00221008.pdf
[peers/koi-6713b.pdf]: https://datasheet.datasheetarchive.com/originals/library/Datasheets-SW12/DSASW00221017.pdf
[peers/m95512.pdf]: https://www.st.com/resource/en/datasheet/m95512-w.pdf
[peers/koi-6713bt.pdf]: https://datasheet.datasheetarchive.com/originals/library/Datasheets-UD4/DSAUD0078869.pdf
[peers/mi-compress.c]: https://raw.githubusercontent.com/ntrtwl/NitroSDK/1302d791946b31809527a343b2c5d84f1c85111d/libraries/mi/src/mi_compress.c
[peers/overlay-112.s]: https://raw.githubusercontent.com/pret/pokeheartgold/1bb969ba758933a0bc319bbf4017ea0a2ffda588/asm/overlay_112.s
[peers/nintendo.pdf]: https://www.nintendo.com/eu/media/downloads/migration_1/BROCHURE_POK_GOLD_SILVER_EN.pdf
[peers/pokewalker.pdf]: https://csassets.nintendo.com/noaext/image/private/t_KA_PDF/Pokewalker_Tri?_a=DATC1RAAZAA0
[peers/soulsilver.jpg]: http://www.kako.com/neta/2011-011/photo10.jpg
[peers/tfbs4650.pdf]: https://www.vishay.com/docs/84672/tfbs4650.pdf
[peers/walker.jpg]: https://dmitry.gr/images/pokewalker_board.jpg
[standards/i2c.pdf]: https://www.nxp.com/docs/en/user-guide/UM10204.pdf
[standards/i2s.pdf]: https://www.nxp.com/docs/en/user-manual/UM11732.pdf
[standards/irphy.pdf]: https://aleteoryx.me/aching_heart/archive/IrDA/IrPHY/IrPHY_1p4.pdf
[standards/usb2.zip]: https://www.usb.org/sites/default/files/usb_20_20250603.zip
[sticks3/aw8737a.pdf]: https://doc.awinic.com/doc/20230609wm/ba30d80d-55b2-46f8-8f8a-505cd74a8826.pdf
[sticks3/bmi270.c]: https://raw.githubusercontent.com/boschsensortec/BMI270_SensorAPI/41129fcfe39c583ee5462d79195741945d51c1fe/bmi270.c
[sticks3/bmi270.pdf]: https://www.bosch-sensortec.com/media/boschsensortec/downloads/datasheets/bst-bmi270-ds000.pdf
[sticks3/board.pdf]: https://m5stack.oss-cn-shenzhen.aliyuncs.com/resource/docs/static/pdf/static/en/core/StickS3.pdf
[sticks3/es8311.c]: https://raw.githubusercontent.com/espressif/esp-adf/dc76461e6e24b021d3d33f51281ed0b5206f7a9b/components/esp_codec_dev/device/es8311/es8311.c
[sticks3/es8311.pdf]: https://m5stack.oss-cn-shenzhen.aliyuncs.com/resource/docs/products/atom/Atomic%20Echo%20Base/ES8311.pdf
[sticks3/esp32s3_board_data.hpp]: https://raw.githubusercontent.com/m5stack/M5GFX/504242a08f9f0518455596316cd83e92c66aeb10/src/board_detect/m5/generated/esp32s3_board_data.hpp
[sticks3/pm1.pdf]: https://m5stack-doc.oss-cn-shenzhen.aliyuncs.com/1207/M5PM1_Datasheet_EN.pdf
[sticks3/schematic.pdf]: https://m5stack-doc.oss-cn-shenzhen.aliyuncs.com/1207/K150_Stick_S3_PRJ_V0.6_20251111_2025_11_17_16_10_24.pdf
[sticks3/shell.stl]: https://raw.githubusercontent.com/m5stack/M5_Hardware/master/Products/K150_StickS3/Structures/StickS3.stl
[sticks3/st7789p3.pdf]: https://cdn.nextion.tech/wp-content/uploads/2025/12/ST7789P3_SPEC_V1.0.pdf
