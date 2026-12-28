/* SPDX-License-Identifier: GPL-2.0 */
#undef TRACE_SYSTEM
#define TRACE_SYSTEM vermeer

#if !defined(_TRACE_VERMEER_TIMERFD_WS_H) || defined(TRACE_HEADER_MULTI_READ)
#define _TRACE_VERMEER_TIMERFD_WS_H

#include <linux/tracepoint.h>

TRACE_EVENT(vermeer_timerfd_ws,
	TP_PROTO(int id, bool active, unsigned long generation),
	TP_ARGS(id, active, generation),
	TP_STRUCT__entry(
		__field(int, id)
		__field(bool, active)
		__field(unsigned long, generation)
	),
	TP_fast_assign(
		__entry->id = id;
		__entry->active = active;
		__entry->generation = generation;
	),
	TP_printk("id=%d active=%d generation=%lu", __entry->id,
		  __entry->active, __entry->generation)
);

#endif

#undef TRACE_INCLUDE_PATH
#define TRACE_INCLUDE_PATH trace/events
#undef TRACE_INCLUDE_FILE
#define TRACE_INCLUDE_FILE vermeer_timerfd_ws
#include <trace/define_trace.h>
