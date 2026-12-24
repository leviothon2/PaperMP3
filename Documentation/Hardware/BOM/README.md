# V2 parts list

Download the spreadsheet: [PaperMP3_V2_BOM.xlsx](PaperMP3_V2_BOM.xlsx). LCSC numbers can be searched on [lcsc.com](https://www.lcsc.com). Case hardware (screws, magnets, inserts) is listed in the [assembly guide](../../Assembly_Instructions.md).

You also need a battery, either a Sony NP-BJ1 or a Nikon EN-EL19, and an iPhone 4 volume rocker.

> **Check two rows before ordering.** The part numbers for `THERM` and `NC` do not match their values: `THERM` is 10 kΩ but its part number is a 47 kΩ resistor, and `NC` is 100 pF but its part number is a 100 nF capacitor. Go by the value.

## Mainboard

| Qty | Part | Used for | Manufacturer | Part number | Supplier |
|---|---|---|---|---|---|
| 1 | PJ-3401 | 3.5 mm jack | XKB Connection | PJ-3401 | LCSC [C5146693](https://www.lcsc.com/search?q=C5146693) |
| 1 | CS43131-CNZR | AMP | Cirrus Logic | CS43131-CNZR | LCSC [C965907](https://www.lcsc.com/search?q=C965907) |
| 1 | TS-1088-AR02016 | BOOT | XUNPU | TS-1088-AR02016 | LCSC [C720477](https://www.lcsc.com/search?q=C720477) |
| 8 | 10uF | C1, C2, C3, C33, C38, C47, C55, C56 | muRata | GRM188R61E106KA73D | LCSC [C344022](https://www.lcsc.com/search?q=C344022) |
| 19 | 1uF | C4, C23, C24, C25, C26, C27, C29, C30, C31, C32, C39, C40, C41, C42, C43, C45, C46, C50, C54 | muRata | GRM155R61H105KE05D | LCSC [C1518208](https://www.lcsc.com/search?q=C1518208) |
| 9 | 2.2uF | C5, C6, C7, C8, C9, C12, C13, C16, C51 | muRata | GRM155R61E225KE11D | LCSC [C385032](https://www.lcsc.com/search?q=C385032) |
| 2 | 8pF | C10, C11 | muRata | GCM1555C1H8R0FA16D | LCSC [C1864375](https://www.lcsc.com/search?q=C1864375) |
| 2 | 15uF | C14, C15 | muRata | GRM155R60G156ME15D | LCSC [C3832603](https://www.lcsc.com/search?q=C3832603) |
| 16 | 100nF | C17, C18, C19, C20, C21, C22, C28, C34, C35, C36, C37, C44, C48, C49, C52, C53 | muRata | GRM155R71H104KE14J | LCSC [C2649519](https://www.lcsc.com/search?q=C2649519) |
| 3 | B5819WS | D1, D2, D3 | MDD | B5819WS | LCSC [C64886](https://www.lcsc.com/search?q=C64886) |
| 1 | 1.54" e-paper display, 24-pin | EINK | GooDisplay | GDEY0154D67 | AliExpress |
| 2 | 2.2uH | L1, L2 | muRata | LQM18PN2R2MGHD | LCSC [C337911](https://www.lcsc.com/search?q=C337911) |
| 1 | 10uH | L3 | PROD | PSTMAA201210-100MB | LCSC [C45385180](https://www.lcsc.com/search?q=C45385180) |
| 1 | TPS7A2018PDBVR | LDO | TI | TPS7A2018PDBVR | LCSC [C963429](https://www.lcsc.com/search?q=C963429) |
| 1 | STM32U575RGT6 | MCU | ST | STM32U575RGT6 | LCSC [C5270980](https://www.lcsc.com/search?q=C5270980) |
| 1 | 100pF | NC | muRata | GRM155R71H104KE14J | LCSC |
| 1 | nPM1300-QEAA-R | PMIC | NORDIC | nPM1300-QEAA-R | LCSC [C7466043](https://www.lcsc.com/search?q=C7466043) |
| 1 | AO3402 | Q1 | AOS | AO3402 | LCSC [C14385](https://www.lcsc.com/search?q=C14385) |
| 5 | 330kΩ | R1, R11, R12, R13, R19 | FOJAN | FRC0402F3303TS | LCSC [C2909349](https://www.lcsc.com/search?q=C2909349) |
| 5 | 10kΩ | R2, R5, R6, R7, R20 | YAGEO | RT0402BRD0710KL | LCSC [C190095](https://www.lcsc.com/search?q=C190095) |
| 10 | 47kΩ | R3, R4, R8, R10, R14, R15, R16, R17, R18, R21 | YAGEO | AC0402FR-0747KL | LCSC [C144757](https://www.lcsc.com/search?q=C144757) |
| 1 | 3Ω | R9 | FOJAN | FRC0402F3R00TS | LCSC [C2933093](https://www.lcsc.com/search?q=C2933093) |
| 1 | WQ21801-B2180-7F | SDCARD | FOXCONN | WQ21801-B2180-7F | LCSC [C2836427](https://www.lcsc.com/search?q=C2836427) |
| 3 | SKRBACE010 | SW1, SW2, SW3 | ALPSALPINE | SKRBACE010 | LCSC [C139789](https://www.lcsc.com/search?q=C139789) |
| 1 | 10kΩ | THERM | YAGEO | AC0402FR-0747KL | LCSC |
| 1 | TXS02612RTWR | U1 | TI | TXS02612RTWR | LCSC [C140276](https://www.lcsc.com/search?q=C140276) |
| 1 | TXB0106RGYR | U2 | TI | TXB0106RGYR | LCSC [C2652978](https://www.lcsc.com/search?q=C2652978) |
| 1 | USBLC6-2SC6 | U3 | GOODWORK | USBLC6-2SC6 | LCSC [C21713975](https://www.lcsc.com/search?q=C21713975) |
| 1 | TYPEC-701-ARP16X7 | USB | XUNPU | TYPEC-701-ARP16X7 | LCSC [C7421431](https://www.lcsc.com/search?q=C7421431) |
| 2 | TSC017B04318AL | VOL+, VOL- | BZCN | TSC017B04318AL | LCSC [C53243713](https://www.lcsc.com/search?q=C53243713) |
| 1 | 22.5792MHz | X1 | YJX | TXM40M0004252HBCEO00T | LCSC |

## Battery interposer

A small board that connects the battery contacts to the mainboard. See its [Gerber files](../Gerber_files/README.md) and [schematic](../Schematics/Battery_interposer.pdf).

| Qty | Part | Manufacturer | Part number | Supplier |
|---|---|---|---|---|
| 1 | Battery interposer PCB |  |  | JLCPCB |
| 3 | Pogo pins, 5 mm SMT, 2 mm base, 5 mm engaged height |  |  | [AliExpress](https://www.aliexpress.com/item/1005008633095807.html) |
| 1 | Pogo pins, 2.5 mm pitch | Xinyangze | YZ182115060F-03025-01 | LCSC [C54930021](https://www.lcsc.com/search?q=C54930021) |
