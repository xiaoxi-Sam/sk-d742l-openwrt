// SPDX-License-Identifier: GPL-2.0-only
/*
 * ZTE/Sanechips ZX279127S clock provider (mainline bring-up).
 *
 * The vendor DTB describes the clock tree with self-describing nodes:
 *   zxic,zx-fixed-rate / zx-fixed-factor / zx-pll / zx-mux / zx-div /
 *   zx-gate / zx-clk-lsp-regmap.
 *
 * Registers the vendor clock nodes as standard clk_hw objects: fixed-rate
 * oscillator, PLL fixed-factor taps, top fixed-factor/mux/divider, top gates,
 * and peripheral LSP pclk/wclk clocks.
 *
 * Clocks are registered passive: the boot loader leaves the PLL/mux/div
 * settings running, this driver writes no clock register and requests no rate
 * change. Parent lookups by name that fail leave the clock parentless rather
 * than aborting probe.
 */

#include <linux/clk.h>
#include <linux/clk-provider.h>
#include <linux/io.h>
#include <linux/of.h>
#include <linux/of_address.h>
#include <linux/slab.h>
#include <linux/math64.h>
#include <linux/spinlock.h>

static DEFINE_SPINLOCK(zx_clk_lock);

/* ---------- top-level zxic,zx-gate ---------- */

static void __init zx_gate_probe(struct device_node *np)
{
	struct clk_hw_onecell_data *data;
	struct clk_hw **hws;
	void __iomem *reg;
	const char *oname = NULL, *pname = NULL;
	u32 *indices = NULL, *bits = NULL, *ign = NULL;
	int n, i, ret;
	u32 max_idx = 0;

	reg = of_iomap(np, 0);
	if (!reg) {
		pr_err("[zxclk] gate %pOF: ioremap fail\n", np);
		return;
	}

	n = of_property_count_elems_of_size(np, "clock-indices", sizeof(u32));
	if (n <= 0)
		goto out_unmap;

	indices = kcalloc(n, sizeof(*indices), GFP_KERNEL);
	bits = kcalloc(n, sizeof(*bits), GFP_KERNEL);
	if (!indices || !bits)
		goto out_free;
	/* read_u32_array converts FDT big-endian to host order; reading the
	 * raw of_get_property bytes directly would byte-swap 0x1e into
	 * 0x1e000000 and blow the onecell allocation.
	 */
	if (of_property_read_u32_array(np, "clock-indices", indices, n))
		goto out_free;
	if (of_property_read_u32_array(np, "zx-clock,bit-shift", bits, n)) {
		kfree(bits);
		bits = NULL;
	}
	/* per-output ignore-unused: the vendor DTB marks every gate passive so
	 * the core's unused-clock walk leaves them running; without the flag an
	 * orphan gate (parent top-level pll/mux not registered yet) gets
	 * unprepared/disable-unused and stalls the boot.
	 */
	ign = kcalloc(n, sizeof(*ign), GFP_KERNEL);
	if (of_property_read_u32_array(np, "zx-clock,ignore-unused", ign, n)) {
		kfree(ign);
		ign = NULL;
	}

	max_idx = 0;
	for (i = 0; i < n; i++)
		if (indices[i] > max_idx)
			max_idx = indices[i];

	/* onecell hws is indexed by the raw clock index, not by lane order;
	 * allocate up to the largest index so hws[indices[i]] cannot overrun.
	 */
	data = kzalloc(struct_size(data, hws, max_idx + 1), GFP_KERNEL);
	if (!data)
		goto out_free;
	hws = data->hws;
	data->num = max_idx + 1;

	for (i = 0; i < n; i++) {
		oname = NULL;
		pname = NULL;
		of_property_read_string_index(np, "clock-output-names", i, &oname);
		of_property_read_string_index(np, "zx-clock,parent-names", i, &pname);
		if (!oname)
			continue;

		hws[indices[i]] = clk_hw_register_gate(NULL, oname, pname,
					(ign && ign[i]) ? CLK_IGNORE_UNUSED : 0,
					reg, bits ? bits[i] : i,
					0, &zx_clk_lock);
		if (IS_ERR(hws[indices[i]])) {
			pr_warn("[zxclk] gate %s register fail (%ld)\n",
				oname, PTR_ERR(hws[indices[i]]));
			hws[indices[i]] = NULL;
		}
	}

	ret = of_clk_add_hw_provider(np, of_clk_hw_onecell_get, data);
	if (ret)
		pr_err("[zxclk] gate %pOF provider add fail %d\n", np, ret);

	goto out_free;

out_free:
	kfree(indices);
	kfree(bits);
	kfree(ign);
out_unmap:
	iounmap(reg);
}

/* ---------- peripheral zxic,zx-clk-lsp-regmap ---------- */

static void __init zx_lsp_clk_probe(struct device_node *np)
{
	struct clk_hw_onecell_data *data;
	struct clk_hw *pclk = NULL, *wclk = NULL, *src = NULL;
	struct device_node *crpm_np;
	void __iomem *crpm, *reg;
	u32 phandle, offset;
	const char **wparents = NULL;
	const char *bclk = NULL, *on0 = NULL, *on1 = NULL;
	int nwp, mux_shift = -1, mux_width = 0, div_shift = -1, div_width = 0;
	int ret;

	if (of_property_read_u32_index(np, "zx-clock,regmap", 0, &phandle) ||
	    of_property_read_u32_index(np, "zx-clock,regmap", 1, &offset)) {
		pr_err("[zxclk] lsp %pOF: no regmap\n", np);
		return;
	}

	crpm_np = of_find_node_by_phandle(phandle);
	if (!crpm_np) {
		pr_err("[zxclk] lsp %pOF: crpm phandle %x not found\n", np, phandle);
		return;
	}
	crpm = of_iomap(crpm_np, 0);
	of_node_put(crpm_np);
	if (!crpm) {
		pr_err("[zxclk] lsp %pOF: crpm ioremap fail\n", np);
		return;
	}
	reg = crpm + offset;

	/* mux-bits / div-bits: <shift width> */
	if (of_property_read_u32_index(np, "zx-clock,mux-bits", 0, &mux_shift) == 0)
		of_property_read_u32_index(np, "zx-clock,mux-bits", 1, &mux_width);
	if (of_property_read_u32_index(np, "zx-clock,div-bits", 0, &div_shift) == 0)
		of_property_read_u32_index(np, "zx-clock,div-bits", 1, &div_width);

	nwp = of_property_count_strings(np, "zx-clock,parent-names-wclk");
	if (nwp > 0) {
		wparents = kcalloc(nwp, sizeof(*wparents), GFP_KERNEL);
		if (wparents &&
		    of_property_read_string_array(np, "zx-clock,parent-names-wclk",
						  wparents, nwp) < 0) {
			kfree(wparents);
			wparents = NULL;
			nwp = 0;
		}
	} else {
		nwp = 0;
	}
	of_property_read_string(np, "zx-clock,parent-names-bclk", &bclk);

	of_property_read_string_index(np, "clock-output-names", 0, &on0);
	of_property_read_string_index(np, "clock-output-names", 1, &on1);

	/* work clock: optional mux, optional divider, then the wclk gate (bit1).
	 * The top-level parent clocks are not registered yet, so mark every
	 * peripheral clk CLK_IGNORE_UNUSED: the core's unused walk must not gate
	 * an orphan parent while the tree is still being brought up.
	 */
	if (mux_width && wparents) {
		src = clk_hw_register_mux(NULL, "lsp_wsel", wparents, nwp,
					  CLK_IGNORE_UNUSED,
					  reg, mux_shift, mux_width, 0,
					  &zx_clk_lock);
	} else if (div_width) {
		src = clk_hw_register_divider(NULL, "lsp_wdiv",
					wparents ? wparents[0] : NULL,
					CLK_IGNORE_UNUSED,
					reg, div_shift, div_width, 0,
					&zx_clk_lock);
	}
	if (IS_ERR(src))
		src = NULL;

	if (on1)
		wclk = clk_hw_register_gate_parent_hw(NULL, on1, src,
						CLK_IGNORE_UNUSED,
						reg, 1, 0, &zx_clk_lock);

	if (on0)
		pclk = clk_hw_register_gate(NULL, on0, bclk, CLK_IGNORE_UNUSED,
					    reg, 0, 0, &zx_clk_lock);

	data = kzalloc(struct_size(data, hws, 2), GFP_KERNEL);
	if (!data)
		goto out;
	data->num = 2;
	data->hws[0] = pclk;
	data->hws[1] = wclk;

	ret = of_clk_add_hw_provider(np, of_clk_hw_onecell_get, data);
	if (ret)
		pr_err("[zxclk] lsp %pOF provider add fail %d\n", np, ret);

out:
	kfree(wparents);
}

/* ---------- zxic,zx-fixed-rate (oscillator root) ---------- */

static void __init zx_fixed_rate_probe(struct device_node *np)
{
	const char *on = NULL;
	u32 freq;

	if (of_property_read_u32(np, "clock-frequency", &freq))
		return;
	of_property_read_string(np, "clock-output-names", &on);
	if (!on)
		return;

	/* Passive root: rate follows the U-Boot setting; keep it out of the
	 * unused-clock walk until the rest of the tree is wired up.
	 */
	clk_hw_register_fixed_rate(NULL, on, NULL, CLK_IGNORE_UNUSED, freq);
}

/* ---------- zxic,zx-fixed-factor (standard mult/div) ---------- */

static void __init zx_fixed_factor_probe(struct device_node *np)
{
	const char *on = NULL, *pn = NULL;
	u32 mult = 1, div = 1;

	of_property_read_u32(np, "clock-mult", &mult);
	of_property_read_u32(np, "clock-div", &div);
	of_property_read_string(np, "clock-output-names", &on);
	of_property_read_string(np, "zx-clock,parent-names", &pn);
	if (!on || !mult || !div)
		return;

	/* Passive: parent name may not resolve yet (mux/div/gate still being
	 * brought up); a missing parent leaves it parentless, flagged
	 * IGNORE_UNUSED so the unused walk skips it.
	 */
	clk_hw_register_fixed_factor(NULL, on, pn, CLK_IGNORE_UNUSED, mult, div);
}

/* ---------- top zxic,zx-mux (passive, read-only select) ---------- */

static void __init zx_mux_probe(struct device_node *np)
{
	void __iomem *reg;
	u32 *shifts = NULL, *widths = NULL;
	const char **onames = NULL;
	int n, i;

	reg = of_iomap(np, 0);
	if (!reg)
		return;

	n = of_property_count_strings(np, "clock-output-names");
	if (n <= 0)
		goto out;

	shifts = kcalloc(n, sizeof(*shifts), GFP_KERNEL);
	widths = kcalloc(n, sizeof(*widths), GFP_KERNEL);
	onames = kcalloc(n, sizeof(*onames), GFP_KERNEL);
	if (!shifts || !widths || !onames)
		goto out;

	of_property_read_u32_array(np, "zx-clock,bit-shift", shifts, n);
	of_property_read_u32_array(np, "zx-clock,bit-width", widths, n);
	if (of_property_read_string_array(np, "clock-output-names", onames, n) < 0)
		goto out;

	for (i = 0; i < n; i++) {
		char pprop[64];
		const char **parents = NULL;
		int npn = 0;
		struct clk_hw *hw;

		snprintf(pprop, sizeof(pprop), "zx-clock,parent-names-%d", i);
		npn = of_property_count_strings(np, pprop);
		if (npn > 0) {
			parents = kcalloc(npn, sizeof(*parents), GFP_KERNEL);
			if (parents &&
			    of_property_read_string_array(np, pprop, parents, npn) < 0) {
				kfree(parents);
				parents = NULL;
				npn = 0;
			}
		}

		hw = clk_hw_register_mux(NULL, onames[i], parents, npn,
					 CLK_IGNORE_UNUSED, reg, shifts[i],
					 widths[i], CLK_MUX_READ_ONLY,
					 &zx_clk_lock);
		if (IS_ERR(hw))
			pr_warn("[zxclk] mux %s register fail (%ld)\n",
				onames[i], PTR_ERR(hw));
		kfree(parents);
	}

out:
	kfree(shifts);
	kfree(widths);
	kfree(onames);
	iounmap(reg);
}

/* ---------- top zxic,zx-div (passive, read-only divider) ---------- */

static void __init zx_div_probe(struct device_node *np)
{
	void __iomem *reg;
	u32 *shifts = NULL, *widths = NULL;
	const char **onames = NULL, **pnames = NULL;
	int n, i;

	reg = of_iomap(np, 0);
	if (!reg)
		return;

	n = of_property_count_strings(np, "clock-output-names");
	if (n <= 0)
		goto out;

	shifts = kcalloc(n, sizeof(*shifts), GFP_KERNEL);
	widths = kcalloc(n, sizeof(*widths), GFP_KERNEL);
	onames = kcalloc(n, sizeof(*onames), GFP_KERNEL);
	pnames = kcalloc(n, sizeof(*pnames), GFP_KERNEL);
	if (!shifts || !widths || !onames || !pnames)
		goto out;

	of_property_read_u32_array(np, "zx-clock,bit-shift", shifts, n);
	of_property_read_u32_array(np, "zx-clock,bit-width", widths, n);
	of_property_read_string_array(np, "clock-output-names", onames, n);
	of_property_read_string_array(np, "zx-clock,parent-names", pnames, n);

	for (i = 0; i < n; i++) {
		struct clk_hw *hw;

		hw = clk_hw_register_divider(NULL, onames[i], pnames[i],
					    CLK_IGNORE_UNUSED, reg, shifts[i],
					    widths[i], CLK_DIVIDER_READ_ONLY,
					    &zx_clk_lock);
		if (IS_ERR(hw))
			pr_warn("[zxclk] div %s register fail (%ld)\n",
				onames[i], PTR_ERR(hw));
	}

out:
	kfree(shifts);
	kfree(widths);
	kfree(onames);
	kfree(pnames);
	iounmap(reg);
}

/* ---------- zxic,zx-pll (passive fixed-rate outputs) ---------- */

static void __init zx_pll_probe(struct device_node *np)
{
	u32 pll_freq, n, i, *factors = NULL;
	const char **names = NULL;
	int nout;

	if (of_property_read_u32(np, "clock-frequency", &pll_freq))
		return;

	nout = of_property_count_strings(np, "clock-output-names");
	n = of_property_count_elems_of_size(np, "zx-pll,factor", sizeof(u32));
	if (nout <= 0 || n <= 0)
		goto out;

	factors = kcalloc(n, sizeof(*factors), GFP_KERNEL);
	names = kcalloc(nout, sizeof(*names), GFP_KERNEL);
	if (!factors || !names)
		goto out;
	if (of_property_read_u32_array(np, "zx-pll,factor", factors, n))
		goto out;
	if (of_property_read_string_array(np, "clock-output-names", names, nout) < 0)
		goto out;

	/* Output rate = pll_freq / factor[i]. Registered as passive
	 * fixed-rate: the PLL keeps the U-Boot legacy setting, no register
	 * write, no rate change.
	 */
	for (i = 0; i < nout && i < n; i++) {
		unsigned long f_out;

		if (!factors[i])
			continue;
		f_out = (unsigned long)div_u64((u64)pll_freq, factors[i]);
		clk_hw_register_fixed_rate(NULL, names[i], NULL,
					    CLK_IGNORE_UNUSED, f_out);
	}

out:
	kfree(factors);
	kfree(names);
}

CLK_OF_DECLARE(zx_gate, "zxic,zx-gate", zx_gate_probe);
CLK_OF_DECLARE(zx_lsp, "zxic,zx-clk-lsp-regmap", zx_lsp_clk_probe);
CLK_OF_DECLARE(zx_fixed_rate, "zxic,zx-fixed-rate", zx_fixed_rate_probe);
CLK_OF_DECLARE(zx_fixed_factor, "zxic,zx-fixed-factor", zx_fixed_factor_probe);
CLK_OF_DECLARE(zx_mux, "zxic,zx-mux", zx_mux_probe);
CLK_OF_DECLARE(zx_div, "zxic,zx-div", zx_div_probe);
CLK_OF_DECLARE(zx_pll, "zxic,zx-pll", zx_pll_probe);
