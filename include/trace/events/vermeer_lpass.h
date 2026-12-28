/* SPDX-License-Identifier: GPL-2.0 */
#undef TRACE_SYSTEM
#define TRACE_SYSTEM vermeer

#if !defined(_TRACE_VERMEER_LPASS_H) || defined(TRACE_HEADER_MULTI_READ)
#define _TRACE_VERMEER_LPASS_H

#include <linux/tracepoint.h>

TRACE_EVENT(vermeer_lpass,
	TP_PROTO(u32 ticket, u32 cmd, int result),
	TP_ARGS(ticket, cmd, result),
	TP_STRUCT__entry(
		__field(u32, ticket)
		__field(u32, cmd)
		__field(int, result)
	),
	TP_fast_assign(
		__entry->ticket = ticket;
		__entry->cmd = cmd;
		__entry->result = result;
	),
	TP_printk("ticket=%u cmd=%#x result=%d", __entry->ticket,
		  __entry->cmd, __entry->result)
);

#endif

#undef TRACE_INCLUDE_PATH
#define TRACE_INCLUDE_PATH trace/events
#undef TRACE_INCLUDE_FILE
#define TRACE_INCLUDE_FILE vermeer_lpass
#include <trace/define_trace.h>
