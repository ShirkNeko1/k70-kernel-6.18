/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _LINUX_VERMEER_ALT_PSTORE_H
#define _LINUX_VERMEER_ALT_PSTORE_H

enum vermeer_pm_phase {
	VERMEER_PM_BOOT = 1,
	VERMEER_PM_PREPARE,
	VERMEER_PM_M3_ENTER,
	VERMEER_PM_M3_IDLE,
	VERMEER_PM_RC_SLEEP,
	VERMEER_PM_RC_WAKE,
	VERMEER_PM_RC_LINK,
	VERMEER_PM_M3_EXIT,
	VERMEER_PM_WLAN_RESUMED,
	VERMEER_PM_POST,
};

#ifdef CONFIG_XIAOMI_VERMEER_ALT_PSTORE
void vermeer_pm_mark(enum vermeer_pm_phase phase);
void vermeer_alt_pstore_mount(const char *target);
void vermeer_alt_pstore_panic(void);
#else
static inline void vermeer_pm_mark(enum vermeer_pm_phase phase) { }
static inline void vermeer_alt_pstore_mount(const char *target) { }
static inline void vermeer_alt_pstore_panic(void) { }
#endif

#endif /* _LINUX_VERMEER_ALT_PSTORE_H */