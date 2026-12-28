/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef VERMEER_WOW_TRACE_H
#define VERMEER_WOW_TRACE_H

#if defined(CONFIG_XIAOMI_VERMEER_DEBUG) && defined(QCA_WIFI_KIWI)
/* Only protocol metadata. The trace clock also timestamps CE and IRQ. */
void vermeer_wow_stage(const char *stage, unsigned int id, int result,
		       unsigned int detail);
#else
#define vermeer_wow_stage(stage, id, result, detail) do { } while (0)
#endif
#endif
