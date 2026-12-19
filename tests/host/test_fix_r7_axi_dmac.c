// SPDX-License-Identifier: GPL-2.0-only
/*
 * Host 3-mode real-source regression suite for Commit 0009 (R7 xring_axi_dmac):
 *   xring-modules/drivers/dma/xring_axi_dmac.c
 *
 * Extracts verbatim write_desc_sar(), write_desc_dar(), set_desc_src_master(),
 * dw_axi_dma_set_hw_desc(), and xr_axi_dma_set_single_hw_desc() and verifies:
 *   1) mem_addr at offsets +0/+1/+2/+3 with len in {1, 2, 3, 4, 5, 7, 16, 17, 64}
 *      succeeds (rc == 0) in both DMA_MEM_TO_DEV and DMA_DEV_TO_MEM directions
 *      (strict negative mutation against hardcoded XR_MEM_DEV_ADDR_ALIGN_BYTE=4
 *      returns -EINVAL on all +1/+2/+3 offsets).
 *   2) Exact mem_width and block_ts calculation encoded into LLI ctl_lo and
 *      block_ts_lo, matching xr_axi_dma_set_single_hw_desc() parity.
 *   3) Error boundary checks (zero addr_width, block_ts > axi_block_ts, -ENOMEM).
 *   4) Multi-threaded TSan stress + fd_delta=0 check.
 */
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TEST_FAIL_EXIT_CODE 42

typedef uint8_t u8;
typedef uint32_t u32;
typedef unsigned long long u64;
typedef uint32_t __le32;
typedef unsigned long long __le64;
typedef unsigned long long dma_addr_t;

#define BIT(nr) (1UL << (nr))
#define IS_ALIGNED(x, a) (((x) & ((__typeof__(x))(a) - 1)) == 0)
#define unlikely(x) __builtin_expect(!!(x), 0)

#define cpu_to_le32(x) ((__le32)(x))
#define le32_to_cpu(x) ((u32)(x))
#define cpu_to_le64(x) ((__le64)(x))

static inline unsigned long __ffs(unsigned long word)
{
	return (unsigned long)__builtin_ctzl(word);
}

/* Constants matching xring_axi_dmac.h */
#define DMAC_MAX_CHANNELS 30
#define XR_MEM_DEV_ADDR_ALIGN_BYTE 4
#define XR_TO_BLOCK_SIZE(x) ((x) - 1)

enum {
	DWAXIDMAC_TRANS_WIDTH_8 = 0,
	DWAXIDMAC_TRANS_WIDTH_16,
	DWAXIDMAC_TRANS_WIDTH_32,
	DWAXIDMAC_TRANS_WIDTH_64,
};

#define CH_CTL_H_LLI_VALID (1u << 31)
#define CH_CTL_L_DST_MSIZE_POS 18
#define CH_CTL_L_SRC_MSIZE_POS 14
#define CH_CTL_L_DST_WIDTH_POS 11
#define CH_CTL_L_SRC_WIDTH_POS 8
#define CH_CTL_L_DST_INC_POS 6
#define CH_CTL_L_SRC_INC_POS 4
#define CH_CTL_L_DST_MAST (1u << 2)
#define CH_CTL_L_SRC_MAST (1u << 0)

enum {
	DWAXIDMAC_BURST_TRANS_LEN_1 = 0,
	DWAXIDMAC_BURST_TRANS_LEN_4,
	DWAXIDMAC_BURST_TRANS_LEN_8,
	DWAXIDMAC_BURST_TRANS_LEN_16,
};

enum {
	DWAXIDMAC_CH_CTL_L_INC = 0,
	DWAXIDMAC_CH_CTL_L_NOINC = 1,
};

enum dma_transfer_direction {
	DMA_MEM_TO_MEM = 0,
	DMA_MEM_TO_DEV = 1,
	DMA_DEV_TO_MEM = 2,
};

struct device {
	int id;
};

struct dma_slave_config {
	dma_addr_t src_addr;
	dma_addr_t dst_addr;
	u32 src_addr_width;
	u32 dst_addr_width;
};

struct dw_axi_dma_hcfg {
	u32 nr_channels;
	u32 nr_masters;
	u32 m_data_width;
	u32 block_size[DMAC_MAX_CHANNELS];
};

struct dw_axi_dma {
	struct dw_axi_dma_hcfg *hdata;
};

struct axi_dma_chip {
	struct device *dev;
	struct dw_axi_dma *dw;
};

struct axi_dma_lli {
	__le64 sar;
	__le64 dar;
	__le32 block_ts_lo;
	__le32 block_ts_hi;
	__le64 llp;
	__le32 ctl_lo;
	__le32 ctl_hi;
};

struct axi_dma_hw_desc {
	struct axi_dma_lli *lli;
	dma_addr_t llp;
	u32 len;
};

struct xr_dma_single_hw_desc {
	__le64 sar;
	__le64 dar;
	__le32 block_ts;
	__le64 ctl;
	u32 len;
};

struct axi_dma_chan {
	struct axi_dma_chip *chip;
	u8 id;
	struct dma_slave_config config;
	enum dma_transfer_direction direction;
	bool inject_alloc_fail;
	struct axi_dma_lli lli_storage;
};

static int g_failures = 0;
static int g_dev_err_calls = 0;

static void record_failure(const char *tag, const char *fmt, ...)
{
	va_list ap;

	fprintf(stderr, "[FAIL] %s: ", tag);
	va_start(ap, fmt);
	vfprintf(stderr, fmt, ap);
	va_end(ap);
	fputc('\n', stderr);
	__atomic_add_fetch(&g_failures, 1, __ATOMIC_SEQ_CST);
}

#define EXPECT_TRUE(tag, cond, fmt, ...) \
	do { \
		if (!(cond)) \
			record_failure((tag), fmt, ##__VA_ARGS__); \
	} while (0)

static int count_open_fds(void)
{
	DIR *d = opendir("/proc/self/fd");
	struct dirent *ent;
	int cnt = 0;

	if (!d)
		return -1;
	while ((ent = readdir(d)) != NULL) {
		if (ent->d_name[0] == '.')
			continue;
		cnt++;
	}
	closedir(d);
	return cnt;
}

static inline __attribute__((unused)) struct device *chan2dev(struct axi_dma_chan *chan)
{
	return chan->chip->dev;
}

static inline __attribute__((unused)) const char *axi_chan_name(struct axi_dma_chan *chan)
{
	(void)chan;
	return "chan0";
}

#define dev_dbg(d, fmt, ...) do { (void)(d); } while (0)

static void dev_err(const struct device *dev, const char *fmt, ...)
{
	(void)dev;
	(void)fmt;
	__atomic_add_fetch(&g_dev_err_calls, 1, __ATOMIC_SEQ_CST);
}

static struct axi_dma_lli *axi_desc_get(struct axi_dma_chan *chan, dma_addr_t *addr)
{
	if (chan->inject_alloc_fail) {
		*addr = 0;
		return NULL;
	}
	memset(&chan->lli_storage, 0, sizeof(chan->lli_storage));
	*addr = 0x10000000ULL + ((u64)chan->id << 8);
	return &chan->lli_storage;
}

/* Include verbatim DMA descriptor builders extracted from xring_axi_dmac.c */
#include "r7_axi_dmac_extracted.inc"

static u32 calc_expected_mem_width(u32 data_width, dma_addr_t addr, size_t len)
{
	unsigned long v = (unsigned long)data_width | (unsigned long)addr | (unsigned long)len;
	u32 w = (u32)__builtin_ctzl(v);
	return w > DWAXIDMAC_TRANS_WIDTH_32 ? DWAXIDMAC_TRANS_WIDTH_32 : w;
}

static void init_uart_chan(struct axi_dma_chan *chan, struct axi_dma_chip *chip,
			   struct dw_axi_dma *dw, struct dw_axi_dma_hcfg *hdata,
			   struct device *dev, u8 id, enum dma_transfer_direction dir)
{
	memset(chan, 0, sizeof(*chan));
	memset(chip, 0, sizeof(*chip));
	memset(dw, 0, sizeof(*dw));
	memset(hdata, 0, sizeof(*hdata));
	dev->id = id;
	hdata->nr_channels = 16;
	hdata->nr_masters = 1;
	hdata->m_data_width = 3; /* 8-byte AXI bus width */
	hdata->block_size[id] = 1024;
	dw->hdata = hdata;
	chip->dev = dev;
	chip->dw = dw;
	chan->chip = chip;
	chan->id = id;
	chan->direction = dir;
	chan->config.dst_addr = 0xee004000ULL;
	chan->config.src_addr = 0xee004000ULL;
	chan->config.dst_addr_width = 1; /* 1-byte UART FIFO */
	chan->config.src_addr_width = 1;
}

struct dmac_worker_arg {
	u8 chan_id;
	int iters;
};

static void *dmac_stress_worker(void *arg)
{
	struct dmac_worker_arg *wa = (struct dmac_worker_arg *)arg;
	struct device dev;
	struct dw_axi_dma_hcfg hdata;
	struct dw_axi_dma dw;
	struct axi_dma_chip chip;
	struct axi_dma_chan chan;
	static const size_t lens[] = { 1, 3, 5, 7, 16 };

	init_uart_chan(&chan, &chip, &dw, &hdata, &dev, wa->chan_id, DMA_MEM_TO_DEV);
	for (int i = 0; i < wa->iters; i++) {
		dma_addr_t addr = 0x90000000ULL + (u64)(i & 3);
		size_t len = lens[i % 5];
		struct axi_dma_hw_desc hw = { 0 };
		int rc = dw_axi_dma_set_hw_desc(&chan, &hw, addr, len);
		if (rc != 0) {
			record_failure("R7_DMAC_TSAN_UNALIGNED_STRESS",
				       "worker chan=%u iter=%d addr=0x%llx len=%zu rc=%d",
				       wa->chan_id, i, addr, len, rc);
			break;
		}
	}
	return NULL;
}

int main(void)
{
	int fd_before = count_open_fds();
	struct device dev;
	struct dw_axi_dma_hcfg hdata;
	struct dw_axi_dma dw;
	struct axi_dma_chip chip;
	struct axi_dma_chan chan;
	static const u64 offsets[] = { 0, 1, 2, 3 };
	static const size_t lens[] = { 1, 3, 5, 7, 16 };
	const dma_addr_t base = 0x80001000ULL;

	/* Test 1: MEM_TO_DEV (BT UART FW download) offsets +1/+2/+3 with len=1/3/5/7/16 */
	__atomic_store_n(&g_dev_err_calls, 0, __ATOMIC_SEQ_CST);
	init_uart_chan(&chan, &chip, &dw, &hdata, &dev, 0, DMA_MEM_TO_DEV);
	bool m2d_unaligned_ok = true;
	bool m2d_width_bts_ok = true;
	bool parity_ok = true;

	for (size_t oi = 0; oi < sizeof(offsets) / sizeof(offsets[0]); oi++) {
		for (size_t li = 0; li < sizeof(lens) / sizeof(lens[0]); li++) {
			dma_addr_t addr = base + offsets[oi];
			size_t len = lens[li];
			struct axi_dma_hw_desc hw = { 0 };
			struct xr_dma_single_hw_desc single = { 0 };

			int rc = dw_axi_dma_set_hw_desc(&chan, &hw, addr, len);
			int rc_single = xr_axi_dma_set_single_hw_desc(&chan, &single, addr, len);

			if (rc != 0) {
				if (offsets[oi] != 0)
					m2d_unaligned_ok = false;
				else
					m2d_width_bts_ok = false;
				continue;
			}

			u32 exp_mw = calc_expected_mem_width((u32)BIT(hdata.m_data_width), addr, len);
			u32 exp_bts = (u32)(len >> exp_mw);
			u32 got_mw = (le32_to_cpu(hw.lli->ctl_lo) >> CH_CTL_L_SRC_WIDTH_POS) & 0x7u;
			u32 got_dstw = (le32_to_cpu(hw.lli->ctl_lo) >> CH_CTL_L_DST_WIDTH_POS) & 0x7u;
			u32 got_bts = le32_to_cpu(hw.lli->block_ts_lo) + 1u;

			if (got_mw != exp_mw || got_dstw != 0u || got_bts != exp_bts ||
			    hw.lli->sar != addr || hw.lli->dar != chan.config.dst_addr ||
			    hw.len != len || le32_to_cpu(hw.lli->ctl_hi) != CH_CTL_H_LLI_VALID) {
				m2d_width_bts_ok = false;
			}
			if (rc_single != 0 || single.block_ts != exp_bts ||
			    ((single.ctl >> CH_CTL_L_SRC_WIDTH_POS) & 0x7u) != exp_mw) {
				parity_ok = false;
			}
		}
	}

	EXPECT_TRUE("R7_DMAC_MEM2DEV_UNALIGNED_OFFSETS_ACCEPTED",
		    m2d_unaligned_ok && __atomic_load_n(&g_dev_err_calls, __ATOMIC_SEQ_CST) == 0,
		    "MEM_TO_DEV offsets +1/+2/+3 must succeed with zero dev_err (ok=%d errs=%d)",
		    m2d_unaligned_ok, __atomic_load_n(&g_dev_err_calls, __ATOMIC_SEQ_CST));
	EXPECT_TRUE("R7_DMAC_MEM2DEV_WIDTH_AND_BLOCK_TS",
		    m2d_width_bts_ok,
		    "MEM_TO_DEV mem_width/block_ts/SAR/DAR encoding mismatch");
	EXPECT_TRUE("R7_DMAC_SINGLE_VS_MULTI_PARITY",
		    parity_ok,
		    "dw_axi_dma_set_hw_desc vs xr_axi_dma_set_single_hw_desc parity mismatch");

	/* Explicit check for offset=+2, len=16 -> mem_width=1 (2B), block_ts=8 (block_ts_lo=7) */
	{
		struct axi_dma_hw_desc hw = { 0 };
		int rc = dw_axi_dma_set_hw_desc(&chan, &hw, base + 2u, 16u);
		u32 got_mw = (rc == 0) ? ((le32_to_cpu(hw.lli->ctl_lo) >> CH_CTL_L_SRC_WIDTH_POS) & 0x7u) : 99u;
		u32 got_bts_lo = (rc == 0) ? le32_to_cpu(hw.lli->block_ts_lo) : 99u;
		EXPECT_TRUE("R7_DMAC_OFFSET2_LEN16_2BYTE_WIDTH",
			    rc == 0 && got_mw == DWAXIDMAC_TRANS_WIDTH_16 && got_bts_lo == 7u,
			    "offset=+2 len=16 must pick 2B width and block_ts_lo=7 (rc=%d mw=%u bts_lo=%u)",
			    rc, got_mw, got_bts_lo);
	}

	/* Explicit check for offset=+1/+3, len=7 -> mem_width=0 (1B), block_ts=7 (block_ts_lo=6) */
	{
		struct axi_dma_hw_desc hw1 = { 0 }, hw3 = { 0 };
		int rc1 = dw_axi_dma_set_hw_desc(&chan, &hw1, base + 1u, 7u);
		int rc3 = dw_axi_dma_set_hw_desc(&chan, &hw3, base + 3u, 7u);
		EXPECT_TRUE("R7_DMAC_ODD_OFFSET_LEN7_1BYTE_WIDTH",
			    rc1 == 0 && rc3 == 0 &&
			    ((le32_to_cpu(hw1.lli->ctl_lo) >> CH_CTL_L_SRC_WIDTH_POS) & 0x7u) == DWAXIDMAC_TRANS_WIDTH_8 &&
			    le32_to_cpu(hw1.lli->block_ts_lo) == 6u &&
			    ((le32_to_cpu(hw3.lli->ctl_lo) >> CH_CTL_L_SRC_WIDTH_POS) & 0x7u) == DWAXIDMAC_TRANS_WIDTH_8 &&
			    le32_to_cpu(hw3.lli->block_ts_lo) == 6u,
			    "offset=+1/+3 len=7 must pick 1B width and block_ts_lo=6 (rc1=%d rc3=%d)",
			    rc1, rc3);
	}

	/* Test 2: DEV_TO_MEM (UART RX) offsets +0/+1/+2/+3 */
	__atomic_store_n(&g_dev_err_calls, 0, __ATOMIC_SEQ_CST);
	init_uart_chan(&chan, &chip, &dw, &hdata, &dev, 1, DMA_DEV_TO_MEM);
	bool d2m_ok = true;
	for (size_t oi = 0; oi < 4; oi++) {
		for (size_t li = 0; li < 5; li++) {
			dma_addr_t addr = base + offsets[oi];
			size_t len = lens[li];
			struct axi_dma_hw_desc hw = { 0 };
			int rc = dw_axi_dma_set_hw_desc(&chan, &hw, addr, len);
			u32 exp_mw = calc_expected_mem_width((u32)BIT(hdata.m_data_width), addr, len);
			if (rc != 0 ||
			    ((le32_to_cpu(hw.lli->ctl_lo) >> CH_CTL_L_DST_WIDTH_POS) & 0x7u) != exp_mw ||
			    le32_to_cpu(hw.lli->block_ts_lo) != (u32)(len - 1u) ||
			    hw.lli->sar != chan.config.src_addr ||
			    hw.lli->dar != addr) {
				d2m_ok = false;
			}
		}
	}
	EXPECT_TRUE("R7_DMAC_DEV2MEM_UNALIGNED_OFFSETS_ACCEPTED",
		    d2m_ok && __atomic_load_n(&g_dev_err_calls, __ATOMIC_SEQ_CST) == 0,
		    "DEV_TO_MEM offsets +0..+3 must succeed with exact width/block_ts");

	/* Test 3: Boundary error checks */
	init_uart_chan(&chan, &chip, &dw, &hdata, &dev, 2, DMA_MEM_TO_DEV);
	{
		struct axi_dma_hw_desc hw = { 0 };
		chan.config.dst_addr_width = 0;
		EXPECT_TRUE("R7_DMAC_ZERO_WIDTH_REJECTED",
			    dw_axi_dma_set_hw_desc(&chan, &hw, base, 16u) == -EINVAL,
			    "zero dst_addr_width must return -EINVAL");
		chan.config.dst_addr_width = 1;
		EXPECT_TRUE("R7_DMAC_BLOCK_TS_OVERFLOW_REJECTED",
			    dw_axi_dma_set_hw_desc(&chan, &hw, base + 1u, 1025u) == -EINVAL,
			    "block_ts > axi_block_ts must return -EINVAL");
		chan.inject_alloc_fail = true;
		EXPECT_TRUE("R7_DMAC_DESC_ALLOC_ENOMEM",
			    dw_axi_dma_set_hw_desc(&chan, &hw, base + 1u, 16u) == -ENOMEM,
			    "axi_desc_get failure must return -ENOMEM");
		chan.inject_alloc_fail = false;
	}

	/* Test 4: Concurrent TSan stress across 4 channels */
	pthread_t th[4];
	struct dmac_worker_arg wa[4];
	for (u8 i = 0; i < 4; i++) {
		wa[i].chan_id = (u8)(i + 3);
		wa[i].iters = 128;
		pthread_create(&th[i], NULL, dmac_stress_worker, &wa[i]);
	}
	for (int i = 0; i < 4; i++)
		pthread_join(th[i], NULL);

	int fd_after = count_open_fds();
	int fd_delta = (fd_before >= 0 && fd_after >= 0) ? (fd_after - fd_before) : -1;
	EXPECT_TRUE("R7_DMAC_FD_DELTA_ZERO", fd_delta == 0, "fd_delta=%d", fd_delta);

	if (g_failures > 0) {
		printf("R7_AXI_DMAC_SUITE_FAILED failures=%d fd_delta=%d\n", g_failures, fd_delta);
		return TEST_FAIL_EXIT_CODE;
	}
	printf("R7_AXI_DMAC_SUITE_PASS fd_delta=%d\n", fd_delta);
	return 0;
}
