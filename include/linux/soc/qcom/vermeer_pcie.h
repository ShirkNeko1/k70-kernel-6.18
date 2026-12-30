/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _SOC_QCOM_VERMEER_PCIE_H
#define _SOC_QCOM_VERMEER_PCIE_H

#include <linux/errno.h>
#include <linux/types.h>

struct device;
struct pci_host_bridge;
struct pci_dev;
struct pci_saved_state;
struct pwrseq_desc;

#ifdef CONFIG_PCIE_QCOM_VERMEER_DRV
#ifdef CONFIG_XIAOMI_VERMEER_DEBUG
int vermeer_pcie_l1ss(struct pci_dev *dev, bool enable);
int vermeer_drv_prepare(u32 *ticket);
u32 vermeer_drv_request(void);
int vermeer_drv_wow_gate(bool after_ack);
void vermeer_drv_ack(u32 ticket, u32 flags);
int vermeer_drv_validate(u32 ticket, bool arm);
void vermeer_drv_finish(u32 ticket);
bool vermeer_drv_armed(void);
#else
static inline bool vermeer_drv_armed(void) { return false; }
#endif
struct qcom_pcie;
struct vermeer_pcie_wake {
	struct qcom_pcie *pcie;
};

/* Serialize begin/end with the CNSS bus lock. A shared ECAM vote keeps
 * RC0 claimed across the unlocked HAL batch until its final release.
 */
int vermeer_pcie_mhi_begin(struct pci_dev *ep, struct vermeer_pcie_wake *wake);
void vermeer_pcie_mhi_end(struct vermeer_pcie_wake *wake);
int vermeer_pcie_recover_link(struct pci_dev *ep, struct pci_saved_state *state);
int vermeer_pcie_restart_wlan(struct pci_dev *ep, struct pci_saved_state *state);
int vermeer_pcie_hold_reset_on_remove(struct pci_dev *ep);
bool vermeer_pcie_rc0_blocked(void);
bool vermeer_pcie_is_kiwi_cnss(struct device *dev);
struct pci_dev *vermeer_bt_setup_begin(void);
void vermeer_bt_setup_end(struct pci_dev *ep);
bool vermeer_pcie_reset_isolated(struct pci_dev *ep);
bool vermeer_pcie_clocks_restored(void);
int vermeer_pcie_check_link(struct device *dev, void __iomem *parf, void __iomem *status);
#endif

#ifdef CONFIG_XIAOMI_VERMEER_PCIE
int vermeer_wlan_register_power(struct device *dev, struct pwrseq_desc *seq);
int vermeer_wlan_cycle_power(struct pci_dev *ep);
bool qcom_pcie_host_ready(struct device *controller, struct pci_host_bridge *bridge);
bool vermeer_pcie_defer_power(struct device *dev);
struct pci_dev *vermeer_pcie_rescan_bridge(struct device *dev);
#else
static inline int vermeer_wlan_register_power(struct device *dev, struct pwrseq_desc *seq)
{
	return 0;
}
static inline int vermeer_wlan_cycle_power(struct pci_dev *ep) { return -ENODEV; }
static inline bool vermeer_pcie_defer_power(struct device *dev) { return false; }
static inline struct pci_dev *vermeer_pcie_rescan_bridge(struct device *dev)
{
	return NULL;
}
#endif

#endif
