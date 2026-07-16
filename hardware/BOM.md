# PROJECT BEE — Bill of Materials (BOM)

## Core Components

| Item | Qty | Part # | Supplier | Cost (USD) | Notes |
|------|-----|--------|----------|------------|-------|
| Seeed Xiao ESP32 S3 | 1 | SKU 102010328 | Seeed | $15 | Main MCU, includes USB-C |
| LiPo Battery 803040 | 1 | [TBD] | [Supplier] | $5-8 | 800mAh, 3.7V, 2S connector or solder pads |
| USB-C Data Cable | 1 | [Any] | Amazon | $3 | For flashing and charging |
| 3D Printed Case | 1 | [Local] | Self | $2-5 | Hexagonal, ABS/PETG (see `case/` files) |

**Total (bare minimum):** ~$25-30

## Optional Components

| Item | Qty | Part # | Supplier | Cost (USD) | Notes |
|------|-----|--------|----------|------------|-------|
| WIO SX1262 LoRa Module | 1 | SKU 114992985 | Seeed | $15 | Extends range; pops on (no soldering) |
| Keychain Loop | 1 | [Generic] | Amazon | $1 | Attach to case |
| Lanyard | 1 | [Generic] | Amazon | $2 | Badge-style wear |

**Total with LoRa:** ~$43-45

## Assembly Notes

### Soldering
- **Battery connector:** Solder LiPo directly to Xiao battery pads (GND, VBAT) if no connector
- **LoRa module:** Pops onto header (no soldering required if header pre-installed)

### 3D Printing
- Slice case files in `case/` directory
- Material: ABS, PETG, or Nylon (durable for keychain)
- Infill: 15-20% (lightweight)
- Supports: Minimal (design is support-friendly)
- Print time: ~2-3 hours per unit
- Post-processing: Light sanding, paint if desired

### Assembly Order
1. Print case (top and bottom halves)
2. Solder battery to Xiao (if needed)
3. Glue LoRa header to board (if not pre-installed)
4. Insert Xiao into case
5. Attach keychain loop
6. Flash firmware via USB-C
7. Test BLE connection with phone

## Power Budget

| Mode | Current | Duration |
|------|---------|----------|
| Active scanning (WiFi + BLE) | 200mA | 4 hours (800mAh) |
| Balanced (10s scan, 50s sleep) | 80mA | 10 hours |
| Power-save (mesh beaconing only) | 20mA | 40 hours |
| Sleep | 10mA | 80 hours |

Larger battery (2000mAh+) recommended for all-day DEFCON use.

## Cost Breakdown (50 units)

| Component | Qty | Unit Cost | Total |
|-----------|-----|-----------|-------|
| Xiao ESP32 S3 | 50 | $15 | $750 |
| Battery | 50 | $6 | $300 |
| LoRa modules (optional) | 50 | $15 | $750 |
| 3D printing | 50 | $3 | $150 |
| Misc (USB, connectors, etc.) | 50 | $2 | $100 |
| **Total (with LoRa)** | | | **$2,050** |
| **Total (without LoRa)** | | | **$1,300** |

*Pre-DEFCON labor not included.*

---

See `schematics/` for wiring diagrams and `case/` for 3D model files.
