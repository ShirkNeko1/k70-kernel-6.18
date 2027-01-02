/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _SOC_QCOM_VERMEER_BLOCK_H
#define _SOC_QCOM_VERMEER_BLOCK_H

#include <linux/types.h>

struct bio;
struct block_device;
struct mapped_device;
struct Scsi_Host;
struct ufs_hba;
struct scsi_cmnd;
struct device;

#if defined(CONFIG_XIAOMI_VERMEER) && defined(CONFIG_SCSI_UFSHCD)
void vermeer_ufs_watch_rails(struct ufs_hba *hba);
void vermeer_ufs_vcc_begin(struct ufs_hba *hba, bool enable);
void vermeer_ufs_vcc_end(struct ufs_hba *hba, bool enable);
void vermeer_ufs_suspend_locked(struct device *dev, struct Scsi_Host *host, bool eligible);
void vermeer_ufs_reset_locked(struct device *dev, struct Scsi_Host *host, bool resumed);
bool vermeer_ufs_expected_por(struct scsi_cmnd *cmd, u8 ascq, bool deferred);
#else
static inline void vermeer_ufs_watch_rails(struct ufs_hba *hba) {}
static inline void vermeer_ufs_vcc_begin(struct ufs_hba *hba, bool enable) {}
static inline void vermeer_ufs_vcc_end(struct ufs_hba *hba, bool enable) {}
static inline void vermeer_ufs_reset_locked(struct device *dev, struct Scsi_Host *host,
					    bool resumed) {}
#endif

#if defined(CONFIG_XIAOMI_VERMEER) && !defined(MODULE)
bool vermeer_cycle_dm_minors(void);
void vermeer_dm_resumed(struct mapped_device *md);
#else
static inline bool vermeer_cycle_dm_minors(void) { return false; }
static inline void vermeer_dm_resumed(struct mapped_device *md) { }
#endif

#ifdef CONFIG_XIAOMI_VERMEER
void vermeer_protect_userdata(struct block_device *bdev);
bool vermeer_blank_userdata(void);
void vermeer_enable_writable_userdata(void);
bool vermeer_block_write_denied(struct bio *bio);
bool vermeer_skyward_userdata(struct block_device *bdev);
#else
static inline void vermeer_protect_userdata(struct block_device *bdev) { }
static inline bool vermeer_skyward_userdata(struct block_device *bdev) { return false; }
static inline bool vermeer_block_write_denied(struct bio *bio) { return false; }
#endif

#endif
