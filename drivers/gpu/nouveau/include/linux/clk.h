/* nouveau (drivers/gpu): linux/clk.h, the common clock framework, which
   nouveau uses only on Tegra (nvkm/engine/device/tegra.c, not built):
   no clocks here */
#ifndef RD_NV_LINUX_CLK_H
#define RD_NV_LINUX_CLK_H
#include <linux/err.h>
struct clk;
struct device;
static inline struct clk *clk_get(struct device *dev, const char *id) { (void)dev; (void)id; return ERR_PTR(-ENOENT); }
static inline struct clk *devm_clk_get(struct device *dev, const char *id) { (void)dev; (void)id; return ERR_PTR(-ENOENT); }
static inline void clk_put(struct clk *clk) { (void)clk; }
static inline int clk_prepare_enable(struct clk *clk) { (void)clk; return -ENODEV; }
static inline void clk_disable_unprepare(struct clk *clk) { (void)clk; }
static inline unsigned long clk_get_rate(struct clk *clk) { (void)clk; return 0; }
static inline int clk_set_rate(struct clk *clk, unsigned long rate) { (void)clk; (void)rate; return -ENODEV; }
#endif
