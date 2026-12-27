/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) 2022-2025 Qualcomm Innovation Center, Inc. All rights reserved. */
#include <linux/of_address.h>
#include "pci_platform.h"

/* Both PCI backends accept the same legacy and partitioned DT formats. */
static int cnss_pci_legacy_iova(struct cnss_pci_data *pci_priv,
			    struct device_node *iommu_group_node)
{
	u32 addr_win[2];
	int ret;

	ret = of_property_read_u32_array(iommu_group_node,
					 "qcom,iommu-dma-addr-pool",
					 addr_win, ARRAY_SIZE(addr_win));

	if (ret)
		return ret;
	if (!addr_win[1] || addr_win[0] > U32_MAX - (addr_win[1] - 1))
		return -EINVAL;

	pci_priv->smmu_iova_start = addr_win[0];
	pci_priv->smmu_iova_len = addr_win[1];

	return 0;
}

#if (LINUX_VERSION_CODE >= KERNEL_VERSION(6, 5, 0))
int cnss_pci_get_iommu_addr(struct cnss_pci_data *pci_priv,
			    struct device_node *iommu_group_node)
{
	struct pci_dev *pci_dev = pci_priv->pci_dev;
	struct device_node *of_node;
	const __be32 *maps;
	const __be32 *end;
	int size;

	of_node = of_find_node_by_name(of_node_get(pci_dev->dev.of_node),
				       "cnss_pci0_iommu_region_partition");
	if (!of_node)
		return cnss_pci_legacy_iova(pci_priv, iommu_group_node);

	maps = of_get_property(of_node, "iommu-addresses", &size);
	if (!maps || size <= 0 || size % sizeof(*maps)) {
		of_node_put(of_node);
		return -EINVAL;
	}

	end = maps + size / sizeof(u32);

	pci_priv->smmu_iova_start = 0;
	pci_priv->smmu_iova_len = 0;

	while (maps < end) {
		phys_addr_t iova;
		size_t length;

		/*
		 * Skip the device phandle and if required later, we can
		 * check if the device phandle matches with pci_dev->dev.of_node
		 */
		if (end - maps < 1 + of_n_addr_cells(pci_dev->dev.of_node) +
				 of_n_size_cells(pci_dev->dev.of_node)) {
			of_node_put(of_node);
			return -EINVAL;
		}
		maps++;

		maps = of_translate_dma_region(pci_dev->dev.of_node, maps,
					       &iova, &length);
		if (!maps || maps > end) {
			of_node_put(of_node);
			return -EINVAL;
		}

		/*
		 * Assuming a single contiguous DMA address range
		 */
		if (!pci_priv->smmu_iova_start)
			pci_priv->smmu_iova_start = length;
		else if (iova > pci_priv->smmu_iova_start)
			pci_priv->smmu_iova_len =
					iova - pci_priv->smmu_iova_start;
	}

	of_node_put(of_node);

	return (pci_priv->smmu_iova_start && pci_priv->smmu_iova_len) ?
		0 : -EINVAL;
}
#else
int cnss_pci_get_iommu_addr(struct cnss_pci_data *pci_priv,
			    struct device_node *iommu_group_node)
{
	return cnss_pci_legacy_iova(pci_priv, iommu_group_node);
}
#endif
