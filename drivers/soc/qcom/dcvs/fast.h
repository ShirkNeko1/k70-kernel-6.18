/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef VERMEER_DCVS_FAST_H
#define VERMEER_DCVS_FAST_H

/* A zero mask initializes the two commands without triggering the slot. */
int vermeer_rpmh_fast(struct device *dev, struct tcs_cmd *cmds, u32 mask);

#endif
