/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Compatibility tracepoint declaration for clock_set_rate exported by xr-clk.ko
 * on Linux 6.18+ (where upstream removed clock_set_rate from trace/events/power.h).
 */
#undef TRACE_SYSTEM
#define TRACE_SYSTEM power

#if !defined(_XR_CLK_TRACE_H) || defined(TRACE_HEADER_MULTI_READ)
#define _XR_CLK_TRACE_H

#include <linux/tracepoint.h>

DECLARE_EVENT_CLASS(clock,
	TP_PROTO(const char *name, unsigned int state, unsigned int cpu_id),
	TP_ARGS(name, state, cpu_id),
	TP_STRUCT__entry(
		__string(name, name)
		__field(u64, state)
		__field(u64, cpu_id)
	),
	TP_fast_assign(
		__assign_str(name);
		__entry->state = state;
		__entry->cpu_id = cpu_id;
	),
	TP_printk("%s state=%lu cpu_id=%lu", __get_str(name),
		  (unsigned long)__entry->state,
		  (unsigned long)__entry->cpu_id)
);

DEFINE_EVENT(clock, clock_set_rate,
	TP_PROTO(const char *name, unsigned int state, unsigned int cpu_id),
	TP_ARGS(name, state, cpu_id)
);

#endif /* _XR_CLK_TRACE_H */

#undef TRACE_INCLUDE_PATH
#define TRACE_INCLUDE_PATH soc/xring
#undef TRACE_INCLUDE_FILE
#define TRACE_INCLUDE_FILE xr_clk_trace
#include <trace/define_trace.h>
