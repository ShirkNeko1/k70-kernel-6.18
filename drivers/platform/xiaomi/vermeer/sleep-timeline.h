/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef VERMEER_SLEEP_TIMELINE_H
#define VERMEER_SLEEP_TIMELINE_H
#if defined(CONFIG_XIAOMI_VERMEER_DEBUG) && defined(CONFIG_SUSPEND)
void vermeer_screen_transition(bool on);
#else
static inline void vermeer_screen_transition(bool on) { }
#endif
#endif
