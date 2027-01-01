/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _LINUX_VERMEER_DISPLAY_H
#define _LINUX_VERMEER_DISPLAY_H

#include <linux/errno.h>
#include <linux/types.h>

struct vermeer_dsi_link {
	unsigned long pixel_rate;
	u8 timing[14];
};

struct drm_device;
#if defined(CONFIG_XIAOMI_VERMEER) && defined(CONFIG_DRM_MSM) && \
	defined(CONFIG_DRM_MSM_KMS) && defined(CONFIG_DRM_CLIENT) && defined(CONFIG_FONT_8x16)
bool vermeer_boot_screen(struct drm_device *dev);
void vermeer_wait_first_frame(void);
#else
static inline void vermeer_wait_first_frame(void) { }
static inline bool vermeer_boot_screen(struct drm_device *dev) { return false; }
#endif

struct device;
struct dma_buf;
struct dpu_encoder_phys;
struct workqueue_struct;

typedef void (*vermeer_tearcheck_fn)(struct dpu_encoder_phys *enc, u32 fps,
				     u32 min_te_fallback_ms);

#ifdef CONFIG_XIAOMI_VERMEER
bool k70_dmabuf_is_secure(struct dma_buf *dmabuf);
bool k70_dmabuf_is_secure_cam(struct dma_buf *dmabuf);
phys_addr_t k70_dmabuf_secure_phys(struct dma_buf *dmabuf);
bool k70_dmabuf_is_exclusive_owner(struct dma_buf *dmabuf);
int k70_dmabuf_copy_vmperm(struct dma_buf *dmabuf, int **vmids, int **perms,
			   int *nr_acl_entries);
int k70_scm_mem_protect_sd_ctrl(u32 vmid, const u32 *sids, size_t nr_sids);
int k70_arm_smmu_sid_switch(struct device *dev, bool attach);
int k70_sde_sec_attach(bool attach);
bool vermeer_dpu_ab30(struct device *dev);
bool vermeer_vm_bind_bookkeep(void);
struct workqueue_struct *vermeer_commit_wq(struct device *dev);
const struct vermeer_dsi_link *vermeer_dsi_link(struct device *panel);
bool vermeer_tearcheck_enable(struct dpu_encoder_phys *enc, struct device *dev,
			      vermeer_tearcheck_fn configure);
void vermeer_tearcheck_disable(struct dpu_encoder_phys *enc);
void vermeer_panel_set_rate(u32 fps);
void vermeer_panel_set_aod(bool visible);
bool vermeer_aod_wait_for_tx(struct dpu_encoder_phys *enc);
u32 vermeer_aod_tx_waits(void);
#else
static inline bool k70_dmabuf_is_secure(struct dma_buf *dmabuf) { return false; }
static inline bool k70_dmabuf_is_secure_cam(struct dma_buf *dmabuf) { return false; }
static inline phys_addr_t k70_dmabuf_secure_phys(struct dma_buf *dmabuf) { return 0; }
static inline bool k70_dmabuf_is_exclusive_owner(struct dma_buf *dmabuf)
{
	return true;
}
static inline int k70_dmabuf_copy_vmperm(struct dma_buf *dmabuf, int **vmids,
					 int **perms, int *nr_acl_entries)
{
	return -ENOENT;
}
static inline int k70_scm_mem_protect_sd_ctrl(u32 vmid, const u32 *sids, size_t nr_sids)
{
	return -EOPNOTSUPP;
}
static inline int k70_arm_smmu_sid_switch(struct device *dev, bool attach)
{
	return -EOPNOTSUPP;
}
static inline int k70_sde_sec_attach(bool attach) { return -EOPNOTSUPP; }
static inline bool vermeer_dpu_ab30(struct device *dev) { return false; }
static inline bool vermeer_vm_bind_bookkeep(void) { return false; }
static inline struct workqueue_struct *vermeer_commit_wq(struct device *dev)
{
	return NULL;
}
static inline const struct vermeer_dsi_link *vermeer_dsi_link(struct device *panel)
{
	return NULL;
}
static inline bool vermeer_tearcheck_enable(struct dpu_encoder_phys *enc,
					   struct device *dev,
					   vermeer_tearcheck_fn configure)
{
	return false;
}
static inline void vermeer_tearcheck_disable(struct dpu_encoder_phys *enc) { }
static inline void vermeer_panel_set_rate(u32 fps) { }
static inline void vermeer_panel_set_aod(bool visible) { }
static inline bool vermeer_aod_wait_for_tx(struct dpu_encoder_phys *enc) { return false; }
static inline u32 vermeer_aod_tx_waits(void) { return 0; }
#endif
#endif
