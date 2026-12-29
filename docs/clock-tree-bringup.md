# Clock tree bring-up (ZX279127S)

Status of the clock provider ported for mainline 6.6. The vendor DTB describes
the whole tree with self-describing clock nodes; this driver parses those nodes
and registers standard `clk_hw` objects.

## Tree shape

```
osc25m (fixed-rate, 25 MHz)
  └── PLLs (fixed-factor outputs, passive)
        ├── 1000 MHz / 500 MHz / 250 MHz (CPU)
        ├── 250 / 200 / 125 / 100 / 62.5 / 50 MHz + PCIe ref
        ├── 49.152 MHz / 32.768 kHz
        ├── 400 MHz
        └── serdes ref clock
  └── top mux / top divider / fixed-factor taps
        └── top gates
              └── peripheral LSP clocks (pclk gate + optional wclk mux/div)
```

## Registered node classes

| `compatible` | Role |
|---|---|
| `zxic,zx-fixed-rate` | oscillator root, one fixed rate |
| `zxic,zx-pll` | PLL outputs: `out = pll_freq / factor[i]` |
| `zxic,zx-fixed-factor` | standard mult/div tap |
| `zxic,zx-mux` | top mux, read-only select field |
| `zxic,zx-div` | top divider, read-only field |
| `zxic,zx-gate` | top-level gate register, one bit per clock |
| `zxic,zx-clk-lsp-regmap` | peripheral pclk gate + optional wclk mux/div |

## Bring-up strategy

Every clock is registered **passive**: the boot loader leaves the PLL/mux/div
settings running, the driver does not write any clock register and does not
request a rate change. Clocks whose parent name has not resolved yet are left
parentless and flagged `CLK_IGNORE_UNUSED`, so the core's unused-clock walk
skips them instead of gating an orphan parent.

## Key findings

### 1. Vendor `ignore-unused` flags must be translated to clk core flags

The vendor DTB marks passive gates with a `zx-clock,ignore-unused` array. The
mainline clk core has no knowledge of this property; if it is not translated to
`CLK_IGNORE_UNUSED`, an orphan gate (its top-level PLL/mux parent is not
registered yet) gets unprepared/disabled by the unused-clock walk and stalls
the boot right after `clk: Disabling unused clocks`.

### 2. FDT properties are big-endian; read them with the array APIs

`of_property_read_u32_array()` (not raw `of_get_property()` byte access)
converts FDT big-endian cells to host order. Reading the raw bytes directly
byte-swaps a field like `0x1e` into `0x1e000000`, which overruns the onecell
allocation.

### 3. PLL `factor` is a per-output divider

For each PLL, `zx-pll,factor` holds one divisor per output; the output rate is
`pll_freq / factor[i]`. The listed `clock-frequency` is the PLL base rate, not
the output rate.

## Status

- Gate / LSP peripheral clocks, the 25 MHz oscillator root, and the PLL output
  taps: registered and validated on hardware.
- Fixed-factor, top mux and top divider: code compiles clean, pending board
  validation.
- Still missing: GPIO controller driver, pinctrl, reset controller wiring.

## Open items

- Reset block (`zte,zx296718-reset`) matches the mainline `reset-simple`
  driver; only `CONFIG_RESET_CONTROLLER` + `CONFIG_RESET_SIMPLE` need to be
  enabled, no custom reset driver is required.
- GPIO banks use a generic gpio-chip layout; register offsets still need to be
  confirmed against a hardware register dump.
