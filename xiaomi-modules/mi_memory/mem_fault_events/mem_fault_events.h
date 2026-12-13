/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Clean-room memory fault events coordinator header.
 * Binary-compatible with OS4.0.5.0 mem_fault_events.ko
 * (exports dump_trace_and_send_event, MiSight event 902006702, 24 params).
 */
#ifndef _MEM_FAULT_EVENTS_H_
#define _MEM_FAULT_EVENTS_H_

#include <linux/types.h>

#define MEM_FAULT_MISIGHT_EVENT_ID	902006702U
#define MEM_FAULT_MAX_PARAMS		24U
#define MEM_FAULT_DEFAULT_TIMEOUT_SEC	30
#define MEM_FAULT_MAX_TIMEOUT_SEC	3600

typedef void (*mem_fault_cb_t)(void *data, int error_code);

struct mem_fault_data {
	int param_count;
	long params[MEM_FAULT_MAX_PARAMS];
};

int dump_trace_and_send_event(int event_code, int timeout_second,
			      void *data, mem_fault_cb_t cb);

#endif /* _MEM_FAULT_EVENTS_H_ */
