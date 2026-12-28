/* SPDX-License-Identifier: GPL-2.0-only */
#undef TRACE_SYSTEM
#define TRACE_SYSTEM vermeer

#if !defined(_TRACE_VERMEER_POSIX_ALARM_H) || defined(TRACE_HEADER_MULTI_READ)
#define _TRACE_VERMEER_POSIX_ALARM_H

#include <linux/tracepoint.h>

TRACE_EVENT(vermeer_posix_alarm,
	TP_PROTO(int id, int clock, s64 expires, bool create, bool notify),
	TP_ARGS(id, clock, expires, create, notify),
	TP_STRUCT__entry(
		__field(int, tgid)
		__field(int, id)
		__field(int, clock)
		__field(s64, expires)
		__field(bool, create)
		__field(bool, notify)
	),
	TP_fast_assign(
		__entry->tgid = current->tgid;
		__entry->id = id;
		__entry->clock = clock;
		__entry->expires = expires;
		__entry->create = create;
		__entry->notify = notify;
	),
	TP_printk("%s tgid=%d id=%d clock=%d expires=%lld notify=%d",
		  __entry->create ? "create" : "arm", __entry->tgid,
		  __entry->id, __entry->clock, __entry->expires, __entry->notify)
);
#endif

#undef TRACE_INCLUDE_PATH
#define TRACE_INCLUDE_PATH trace/events
#undef TRACE_INCLUDE_FILE
#define TRACE_INCLUDE_FILE vermeer_posix_alarm
#include <trace/define_trace.h>
