// Minimal DT machine for ZTE ZX279127S (SK-D742L)
#include <linux/of.h>
#include <asm/mach/arch.h>

static const char *const zx_dt_compat[] __initconst = {
	"zte,zx279127s",
	NULL,
};

DT_MACHINE_START(ZX279127S, "ZTE ZX279127S")
	.dt_compat	= zx_dt_compat,
	.l2c_aux_val	= 0,
	.l2c_aux_mask	= ~0,
MACHINE_END
