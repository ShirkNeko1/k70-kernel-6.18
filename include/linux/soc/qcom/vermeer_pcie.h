/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _SOC_QCOM_VERMEER_PCIE_H
#define _SOC_QCOM_VERMEER_PCIE_H

#include <linux/types.h>

struct device;
struct pci_host_bridge;
struct pci_dev;
struct pci_saved_state;

#ifdef CONFIG_PCIE_QCOM_VERMEER_DRV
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
int vermeer_pcie_rc0_reset_kiwi(struct pci_dev *ep);
int vermeer_pcie_hold_reset_on_remove(struct pci_dev *ep);
bool vermeer_pcie_rc0_blocked(void);
bool vermeer_pcie_is_kiwi_cnss(struct device *dev);
bool vermeer_pcie_reset_isolated(struct pci_dev *ep);
bool vermeer_pcie_clocks_restored(void);
int vermeer_pcie_check_link(struct device *dev, void __iomem *parf, void __iomem *status);
#endif

#ifdef CONFIG_XIAOMI_VERMEER_PCIE
bool qcom_pcie_host_ready(struct device *controller, struct pci_host_bridge *bridge);
bool vermeer_pcie_defer_power(struct device *dev);
struct pci_dev *vermeer_pcie_rescan_bridge(struct device *dev);
#else
static inline bool vermeer_pcie_defer_power(struct device *dev) { return false; }
static inline struct pci_dev *vermeer_pcie_rescan_bridge(struct device *dev)
{
	return NULL;
}
#endif

#endif
