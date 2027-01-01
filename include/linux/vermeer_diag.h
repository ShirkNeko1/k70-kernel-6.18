/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _LINUX_VERMEER_DIAG_H
#define _LINUX_VERMEER_DIAG_H

#include <linux/compiler.h>
#include <linux/types.h>

#if defined(CONFIG_XIAOMI_VERMEER) && defined(CONFIG_SUSPEND)
bool vermeer_timerfd_sleep_only(s64 real_delta, s64 boot_delta);
#endif

#if defined(CONFIG_XIAOMI_VERMEER_DEBUG) && defined(CONFIG_QCOM_PDC)
void vermeer_pdc_snapshot(bool entering);
#else
static inline void vermeer_pdc_snapshot(bool entering) {}
#endif

#if defined(CONFIG_XIAOMI_VERMEER_DEBUG) && defined(CONFIG_TIMERFD)
void vermeer_timerfd_pending(int id, unsigned long gen);
struct alarm;
u64 vermeer_alarm_owner(struct alarm *alarm, int *setter, u32 *uid);
#endif

#if defined(CONFIG_PCIE_QCOM_VERMEER_DRV) && defined(CONFIG_XIAOMI_VERMEER_DEBUG)
bool vermeer_fast_handoff(void);
#else
static inline bool vermeer_fast_handoff(void) { return false; }
#endif

#ifdef CONFIG_PCIE_QCOM_VERMEER_DRV
struct clk;
struct phy;
struct device;

bool vermeer_mc_in_m3(void);
#ifdef CONFIG_XIAOMI_VERMEER_DEBUG
void vermeer_phy_votes(struct phy *phy, const char *stage);
#endif
int vermeer_pcie_phy_clks(struct phy *phy, struct clk **aux,
			  struct clk **rchng, struct clk **pipe);
int vermeer_pcie_suspend(struct device *dev, void __iomem *parf,
			 struct phy *phy, struct clk *aux);
int vermeer_pcie_resume(struct device *dev, void __iomem *parf);
#endif

#if defined(CONFIG_XIAOMI_VERMEER) && defined(CONFIG_QCOM_RPMH) && (defined(CONFIG_ATH12K) || defined(CONFIG_PCIE_QCOM_VERMEER_DRV))
void vermeer_mc_idle_m3(bool active);
#else
static inline void vermeer_mc_idle_m3(bool active) { }
#endif

#if defined(CONFIG_QCOM_RPMH) && defined(CONFIG_XIAOMI_VERMEER_DEBUG)
void vermeer_psci_result(u32 state, int ret);
void vermeer_psci_return(unsigned int cpu, u32 state, u64 begin, u64 end);
#endif

#ifdef CONFIG_QCOM_RPMH
void vermeer_mc_window(bool entering);
#else
static inline void vermeer_mc_window(bool entering) { }
#endif
#ifdef CONFIG_SND_SOC_QDSP6_APM
bool vermeer_apm_quiesce(void);
void vermeer_apm_thaw(void);
#else
static inline bool vermeer_apm_quiesce(void) { return false; }
static inline void vermeer_apm_thaw(void) { }
#endif
#if defined(CONFIG_XIAOMI_VERMEER) && defined(CONFIG_SUSPEND) && defined(CONFIG_QCOM_STATS)
void vermeer_dsp_s2idle(bool entering);
#else
static inline void vermeer_dsp_s2idle(bool entering) { }
#endif
#if defined(CONFIG_XIAOMI_VERMEER_DEBUG) && defined(CONFIG_INTERCONNECT_QCOM_BCM_VOTER_VERMEER)
void vermeer_cn0_s2idle(bool entering);
#else
static inline void vermeer_cn0_s2idle(bool entering) { }
#endif
#ifdef CONFIG_COMMON_CLK
void vermeer_xo_s2idle(bool entering);
#else
static inline void vermeer_xo_s2idle(bool entering) { }
#endif
#if defined(CONFIG_XIAOMI_VERMEER_BOOT_LOG)
void vermeer_ice_note(const char *fmt, ...);
#else
static inline void vermeer_ice_note(const char *fmt, ...) { }
#endif
void vermeer_probe_adreno_hw(void);
#ifdef CONFIG_XIAOMI_VERMEER
extern bool vermeer_fw_ready;
static inline bool vermeer_wait_for_overlays(void)
{
	return !READ_ONCE(vermeer_fw_ready);
}
#else
static inline bool vermeer_wait_for_overlays(void) { return false; }
#endif
extern void driver_deferred_probe_trigger(void);

#endif /* _LINUX_VERMEER_DIAG_H */
