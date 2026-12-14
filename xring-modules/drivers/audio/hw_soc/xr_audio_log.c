// SPDX-License-Identifier: Dual BSD/GPL
/*
 * Cleanroom audio logging subsystem for xring_audio_hw_soc.ko.
 *
 * Exports the 7 aud_log_ and aud_dbg_trace symbols consumed by xring_audio_asoc.ko
 * with hardened bounds checking (rejects negative id, clamps lev to [0, 2],
 * guards NULL trace callback, uses READ_ONCE/WRITE_ONCE for concurrency safety).
 */

#include "xr_audio_hw_soc.h"

static struct aud_log_info log_list[AUD_MAX] = {
	{ .id = AUD_SOC,  .name = "asoc",  .en = 1, .lev_up = 0 },
	{ .id = AUD_CORE, .name = "acore", .en = 1, .lev_up = 0 },
	{ .id = AUD_COMM, .name = "acomm", .en = 1, .lev_up = 0 },
	{ .id = AUD_DSP,  .name = "adsp",  .en = 1, .lev_up = 0 },
};

void aud_log_info_query(void)
{
	int i;

	pr_info("audio info:\n");
	for (i = 0; i < AUD_MAX; i++) {
		pr_info("  module(%s): enable(%d) lev_up(%d)\n",
			log_list[i].name,
			READ_ONCE(log_list[i].en),
			READ_ONCE(log_list[i].lev_up));
	}
}
EXPORT_SYMBOL(aud_log_info_query);

int aud_log_check(int id)
{
	if (id < 0 || id >= AUD_MAX)
		return -1;

	return READ_ONCE(log_list[id].en);
}
EXPORT_SYMBOL(aud_log_check);

void aud_log_enable(int id, int val)
{
	int en = val ? 1 : 0;
	int i;

	if (id < 0)
		return;

	if (id >= AUD_MAX) {
		for (i = 0; i < AUD_MAX; i++)
			WRITE_ONCE(log_list[i].en, en);
	} else {
		WRITE_ONCE(log_list[id].en, en);
	}
}
EXPORT_SYMBOL(aud_log_enable);

int aud_log_lev_up_get(int id)
{
	if (id < 0 || id >= AUD_MAX)
		return -1;

	return READ_ONCE(log_list[id].lev_up);
}
EXPORT_SYMBOL(aud_log_lev_up_get);

void aud_log_lev_up_set(int id, int lev)
{
	int i;

	if (id < 0)
		return;

	if (lev < 0)
		lev = 0;
	else if (lev > 2)
		lev = 2;

	if (id >= AUD_MAX) {
		for (i = 0; i < AUD_MAX; i++) {
			WRITE_ONCE(log_list[i].lev_up, lev);
			pr_info("%s: id(%d) set val %d\n", __func__, i, lev);
		}
	} else {
		WRITE_ONCE(log_list[id].lev_up, lev);
		pr_info("%s: id(%d) set val %d\n", __func__, id, lev);
	}
}
EXPORT_SYMBOL(aud_log_lev_up_set);

char *aud_log_mod_name(int id)
{
	if (id < 0 || id >= AUD_MAX)
		return log_list[0].name;

	return log_list[id].name;
}
EXPORT_SYMBOL(aud_log_mod_name);

void aud_dbg_trace(void (*trace)(struct va_format *), const char *fmt, ...)
{
	struct va_format vaf;
	va_list args;

	if (!trace || !fmt)
		return;

	va_start(args, fmt);
	vaf.fmt = fmt;
	vaf.va = &args;
	trace(&vaf);
	va_end(args);
}
EXPORT_SYMBOL(aud_dbg_trace);
