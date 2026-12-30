// SPDX-License-Identifier: GPL-2.0-only
#include <linux/init.h>
#include <linux/of.h>
#include <linux/unaligned.h>
#include <soc/qcom/cmd-db.h>

/* Diagnostics must also work with the fast voter compiled out. */
static int __init vermeer_dcvs_resources(void)
{
	static const char * const names[] = { "MC0", "SH0", "MC4", "SH5" };
	const u8 *aux;
	size_t len;
	u32 addr;
	int i;

	if (!of_machine_is_compatible("xiaomi,vermeer"))
		return 0;
	for (i = 0; i < ARRAY_SIZE(names); i++) {
		len = 0;
		addr = cmd_db_read_addr(names[i]);
		aux = cmd_db_read_aux_data(names[i], &len);
		if (!addr || IS_ERR_OR_NULL(aux) || len != 8 ||
		    cmd_db_read_slave_id(names[i]) != CMD_DB_HW_BCM) {
			pr_warn("vermeer-dcvs: %s missing or invalid BCM addr=%#x aux_len=%zu\n",
				names[i], addr, len);
			continue;
		}
		pr_info("vermeer-dcvs: %s addr=%#x unit=%u width=%u vcd=%u aux=%8ph fast_config=%d\n",
			names[i], addr, get_unaligned_le32(aux), get_unaligned_le16(aux + 4),
			aux[6], aux, IS_ENABLED(CONFIG_QCOM_DCVS_FP));
	}
	return 0;
}
late_initcall(vermeer_dcvs_resources);
