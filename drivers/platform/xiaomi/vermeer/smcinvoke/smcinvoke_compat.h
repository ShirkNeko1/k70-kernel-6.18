#ifndef __SMCINVOKE_COMPAT_H
#define __SMCINVOKE_COMPAT_H
struct device;
void smcinvoke_compat_set_device(struct device *dev);
int smcinvoke_compat_init(struct device *dev);
#ifdef CONFIG_XIAOMI_VERMEER_DEBUG
#if IS_BUILTIN(CONFIG_QCOM_SMCINVOKE)
void smcinvoke_bridge_status(int *bridge, int *protection);
#else
static inline void smcinvoke_bridge_status(int *bridge, int *protection)
{
	WRITE_ONCE(*bridge, -ENODATA);
	WRITE_ONCE(*protection, -ENODATA);
}
#endif
#endif
#endif
