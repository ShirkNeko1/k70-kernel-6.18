/* SPDX-License-Identifier: GPL-2.0 */
#undef TRACE_SYSTEM
#define TRACE_SYSTEM vermeer

#if !defined(_TRACE_VERMEER_TIMERFD_H) || defined(TRACE_HEADER_MULTI_READ)
#define _TRACE_VERMEER_TIMERFD_H

#include <linux/tracepoint.h>

TRACE_EVENT(vermeer_timerfd,
	TP_PROTO(const char *phase, u64 cookie, int clockid, pid_t creator,
		 pid_t setter, int fd, s64 value, s64 interval),
	TP_ARGS(phase, cookie, clockid, creator, setter, fd, value, interval),
	TP_STRUCT__entry(
		__string(phase, phase)
		__field(u64, cookie)
		__field(int, clockid)
		__field(pid_t, creator)
		__field(pid_t, setter)
		__field(int, fd)
		__field(s64, value)
		__field(s64, interval)
	),
	TP_fast_assign(
		__assign_str(phase);
		__entry->cookie = cookie;
		__entry->clockid = clockid;
		__entry->creator = creator;
		__entry->setter = setter;
		__entry->fd = fd;
		__entry->value = value;
		__entry->interval = interval;
	),
	TP_printk("%s cookie=%llu clock=%d creator=%d setter=%d fd=%d value=%lld interval=%lld",
		  __get_str(phase), __entry->cookie, __entry->clockid,
		  __entry->creator, __entry->setter, __entry->fd,
		  __entry->value, __entry->interval)
);

#endif

#undef TRACE_INCLUDE_PATH
#define TRACE_INCLUDE_PATH trace/events
#undef TRACE_INCLUDE_FILE
#define TRACE_INCLUDE_FILE vermeer_timerfd
#include <trace/define_trace.h>
