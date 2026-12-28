obj-$(CONFIG_MHI_BUS) += mhi.o
mhi-y := init.o main.o pm.o boot.o
mhi-$(CONFIG_MHI_BUS_DEBUG) += debugfs.o
ifeq ($(CONFIG_PCIE_QCOM_VERMEER_DRV)$(CONFIG_MHI_BUS),yy)
mhi-$(CONFIG_XIAOMI_VERMEER_DEBUG) += vermeer.o
endif

obj-$(CONFIG_MHI_BUS_PCI_GENERIC) += mhi_pci_generic.o
mhi_pci_generic-y += pci_generic.o
