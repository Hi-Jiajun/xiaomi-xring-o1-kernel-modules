/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * xr_ufs_fiemap - Cross-OS C11 JEDEC UFS 4.0 / 3.1 FBO FIEMAP trigger utility.
 *
 * Extracts physical file extents via Linux FS_IOC_FIEMAP with strict
 * O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC and S_ISREG guards, aligns each extent
 * inward to UFS logical block boundaries (never touching neighboring files'
 * partial blocks), sorts and coalesces contiguous/overlapping LBAs, splits
 * runs exceeding 24-bit SCSI range limits, and emits or writes canonical hex
 * LBA pair lists compatible with xr_ufs.ko sysfs (fbo_send_lr_list).
 *
 * Supported reproducible (R1 == R2) targets:
 *   - ohos-aarch64  (HarmonyOS NEXT musl PIE, BTI + PAC-B, no external CRT)
 *   - linux-aarch64 (glibc PIE, _FORTIFY_SOURCE=3)
 *   - linux-x86_64  (glibc PIE, _FORTIFY_SOURCE=3)
 */
#define _POSIX_C_SOURCE 200809L
#define _GNU_SOURCE 1

#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <unistd.h>

#include "xring_k4_logic.h"

#define XR_FIEMAP_TOOL_VERSION  "1.0.0"
#define XR_FIEMAP_BATCH_EXTENTS 128U
#define XR_FIEMAP_MAX_EXTENTS   65536U
#define XR_FIEMAP_MAX_SYSFS_BUF 4096U
#define XR_FIEMAP_FLAG_SYNC     0x00000001U
#define XR_FIEMAP_EXTENT_LAST   0x00000001U

/* Portable Linux UAPI mirror of <linux/fiemap.h> for musl/glibc parity */
struct xr_uapi_fiemap_extent {
	uint64_t fe_logical;
	uint64_t fe_physical;
	uint64_t fe_length;
	uint64_t fe_reserved64[2];
	uint32_t fe_flags;
	uint32_t fe_reserved[3];
};

struct xr_uapi_fiemap {
	uint64_t fm_start;
	uint64_t fm_length;
	uint32_t fm_flags;
	uint32_t fm_mapped_extents;
	uint32_t fm_extent_count;
	uint32_t fm_reserved;
};

struct xr_uapi_fiemap_req {
	struct xr_uapi_fiemap hdr;
	struct xr_uapi_fiemap_extent exts[XR_FIEMAP_BATCH_EXTENTS];
};

XRING_STATIC_ASSERT(sizeof(struct xr_uapi_fiemap_extent) == 56U,
		    "fiemap_extent ABI must be 56B");
XRING_STATIC_ASSERT(sizeof(struct xr_uapi_fiemap) == 32U,
		    "fiemap header ABI must be 32B");

#define XR_FS_IOC_FIEMAP 0xC020660BUL
XRING_STATIC_ASSERT(_IOWR('f', 11, struct xr_uapi_fiemap) == XR_FS_IOC_FIEMAP,
		    "FS_IOC_FIEMAP must equal 0xC020660B");

struct xr_fiemap_opts {
	uint32_t block_size;
	uint64_t part_lba_offset;
	uint32_t max_ranges;
	uint32_t max_chunk;
	uint32_t max_extents;
	uint32_t min_battery;
	bool dry_run;
	bool sync_before_map;
	bool preload_mode;
	bool json_output;
	const char *sysfs_path;
	const char *battery_path;
};

static int parse_u64_strict(const char *s, uint64_t *out)
{
	char *end = NULL;
	unsigned long long v;
	int base = 10;

	if (!s || s[0] == '\0' || s[0] == '-' || s[0] == '+')
		return -EINVAL;
	if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
		if (s[2] == '\0')
			return -EINVAL;
		base = 16;
	}
	errno = 0;
	v = strtoull(s, &end, base);
	if (errno != 0 || !end || *end != '\0')
		return -EINVAL;
	*out = (uint64_t)v;
	return 0;
}

static int parse_u32_dec_strict(const char *s, uint32_t *out)
{
	char *end = NULL;
	unsigned long long v;

	if (!s || s[0] == '\0' || s[0] < '0' || s[0] > '9')
		return -EINVAL;
	errno = 0;
	v = strtoull(s, &end, 10);
	if (errno != 0 || !end || *end != '\0' || v > 0xFFFFFFFFULL)
		return -EINVAL;
	*out = (uint32_t)v;
	return 0;
}

static int parse_u32_strict(const char *s, uint32_t *out)
{
	uint64_t v = 0;
	int rc = parse_u64_strict(s, &v);

	if (rc != 0 || v > 0xFFFFFFFFULL)
		return -EINVAL;
	*out = (uint32_t)v;
	return 0;
}

static int cmp_raw_extent(const void *a, const void *b)
{
	const struct xring_k4_fiemap_raw_ext *ea = a;
	const struct xring_k4_fiemap_raw_ext *eb = b;

	if (ea->physical < eb->physical)
		return -1;
	if (ea->physical > eb->physical)
		return 1;
	if (ea->length < eb->length)
		return -1;
	if (ea->length > eb->length)
		return 1;
	return 0;
}

static int check_battery_guard(const char *bat_path, uint32_t min_pct)
{
	char buf[32];
	struct stat st;
	ssize_t n;
	uint32_t cap = 0;
	size_t len;
	int fd;

	if (min_pct == 0U)
		return 0;

	fd = open(bat_path, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
	if (fd < 0)
		return -errno;
	if (fstat(fd, &st) != 0) {
		int err = errno ? errno : EIO;
		close(fd);
		return -err;
	}
	if (!S_ISREG(st.st_mode)) {
		close(fd);
		return -EINVAL;
	}
	do {
		n = read(fd, buf, sizeof(buf) - 1U);
	} while (n < 0 && errno == EINTR);
	close(fd);
	if (n <= 0)
		return -EIO;
	len = (size_t)n;
	while (len > 0U && (buf[len - 1U] == '\n' || buf[len - 1U] == '\r' ||
			    buf[len - 1U] == ' ' || buf[len - 1U] == '\t'))
		len--;
	buf[len] = '\0';
	if (parse_u32_dec_strict(buf, &cap) != 0 || cap > 100U)
		return -EPROTO;
	if (cap < min_pct) {
		fprintf(stderr, "xr_ufs_fiemap: battery %u%% < min %u%%, aborted\n",
			cap, min_pct);
		return -EAGAIN;
	}
	return 0;
}

static int open_regular_readonly(const char *path, uint64_t *size_out)
{
	struct stat st;
	int fd;

	fd = open(path, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
	if (fd < 0)
		return -errno;
	if (fstat(fd, &st) != 0) {
		int err = errno ? errno : EIO;
		close(fd);
		return -err;
	}
	if (!S_ISREG(st.st_mode)) {
		close(fd);
		return -EINVAL;
	}
	if (st.st_size < 0) {
		close(fd);
		return -EOVERFLOW;
	}
	*size_out = (uint64_t)st.st_size;
	return fd;
}

static int collect_file_extents(const char *path,
				const struct xr_fiemap_opts *opts,
				struct xring_k4_fiemap_raw_ext **exts_io,
				uint32_t *count_io,
				uint32_t *cap_io,
				bool *truncated_io)
{
	uint64_t file_size = 0;
	uint64_t cursor = 0;
	struct xr_uapi_fiemap_req req;
	int fd;
	int rc = 0;

	fd = open_regular_readonly(path, &file_size);
	if (fd < 0)
		return fd;

	if (file_size == 0U) {
		close(fd);
		return 0;
	}

	while (cursor < file_size) {
		uint32_t i;
		bool saw_last = false;
		uint64_t next_cursor = cursor;

		memset(&req, 0, sizeof(req));
		req.hdr.fm_start = cursor;
		req.hdr.fm_length = file_size - cursor;
		req.hdr.fm_flags = opts->sync_before_map ? XR_FIEMAP_FLAG_SYNC : 0U;
		req.hdr.fm_extent_count = XR_FIEMAP_BATCH_EXTENTS;

#ifdef __OHOS__
		if (ioctl(fd, (int)XR_FS_IOC_FIEMAP, &req) < 0) {
#else
		if (ioctl(fd, (unsigned long)XR_FS_IOC_FIEMAP, &req) < 0) {
#endif
			rc = -errno;
			break;
		}
		if (req.hdr.fm_mapped_extents == 0U)
			break;
		if (req.hdr.fm_mapped_extents > XR_FIEMAP_BATCH_EXTENTS) {
			rc = -EPROTO;
			break;
		}

		for (i = 0U; i < req.hdr.fm_mapped_extents; i++) {
			const struct xr_uapi_fiemap_extent *fe = &req.exts[i];
			uint64_t ext_end;

			if (fe->fe_flags & XR_FIEMAP_EXTENT_LAST)
				saw_last = true;
			if (fe->fe_length > 0U &&
			    fe->fe_logical <= UINT64_MAX - fe->fe_length) {
				ext_end = fe->fe_logical + fe->fe_length;
				if (ext_end > next_cursor)
					next_cursor = ext_end;
			}
			if ((fe->fe_flags & XRING_K4_FIEMAP_SKIP_FLAGS) != 0U ||
			    fe->fe_length == 0U)
				continue;

			if (*count_io >= opts->max_extents) {
				*truncated_io = true;
				saw_last = true;
				break;
			}
			if (*count_io == *cap_io) {
				uint32_t new_cap = (*cap_io == 0U) ? 256U : (*cap_io * 2U);
				struct xring_k4_fiemap_raw_ext *grown;

				if (new_cap > opts->max_extents)
					new_cap = opts->max_extents;
				if (new_cap <= *cap_io || new_cap > XR_FIEMAP_MAX_EXTENTS) {
					rc = -ENOMEM;
					break;
				}
				grown = realloc(*exts_io, (size_t)new_cap * sizeof(*grown));
				if (!grown) {
					rc = -ENOMEM;
					break;
				}
				*exts_io = grown;
				*cap_io = new_cap;
			}

			(*exts_io)[*count_io].logical = fe->fe_logical;
			(*exts_io)[*count_io].physical = fe->fe_physical;
			(*exts_io)[*count_io].length = fe->fe_length;
			(*exts_io)[*count_io].flags = fe->fe_flags;
			(*count_io)++;
		}

		if (rc != 0 || saw_last)
			break;
		if (next_cursor <= cursor) {
			rc = -EPROTO;
			break;
		}
		cursor = next_cursor;
	}

	close(fd);
	return rc;
}

static int write_sysfs_payload(const char *sysfs_path, const char *payload, size_t len)
{
	struct stat st;
	ssize_t wr;
	int fd;

	if (!sysfs_path || !payload || len == 0U || len >= XR_FIEMAP_MAX_SYSFS_BUF)
		return -EINVAL;

	fd = open(sysfs_path, O_WRONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
	if (fd < 0)
		return -errno;
	if (fstat(fd, &st) != 0) {
		int err = errno ? errno : EIO;
		close(fd);
		return -err;
	}
	if (!S_ISREG(st.st_mode)) {
		close(fd);
		return -EINVAL;
	}
	do {
		wr = write(fd, payload, len);
	} while (wr < 0 && errno == EINTR);
	if (wr < 0) {
		int err = errno ? errno : EIO;
		close(fd);
		return -err;
	}
	if (close(fd) != 0)
		return -errno;
	if ((size_t)wr != len)
		return -EIO;
	return 0;
}

static void print_usage(FILE *fp)
{
	fprintf(fp,
		"Usage: xr_ufs_fiemap [OPTIONS] <file> [file...]\n"
		"Options:\n"
		"  --dry-run                Print formatted hex LBA list without writing sysfs (default)\n"
		"  --sysfs <path>           Write formatted hex LBA list to sysfs node (O_NOFOLLOW)\n"
		"  --block-size <bytes>     UFS logical block size, pow2 512..65536 (default: 4096)\n"
		"  --part-lba-offset <lba>  Partition start LBA added to each range (default: 0)\n"
		"  --max-ranges <n>         Max coalesced LBA pairs, 1..255 (default: 255)\n"
		"  --max-chunk <blocks>     Max blocks per range, 1..0xFFFFFF (default: 0xFFFFFF)\n"
		"  --max-extents <n>        Max raw FIEMAP extents, 1..65536 (default: 65536)\n"
		"  --preload                Enforce OS4 preload cap (0x10000 blocks total)\n"
		"  --no-sync                Do not pass FIEMAP_FLAG_SYNC to FS_IOC_FIEMAP\n"
		"  --min-battery <pct>      Require battery capacity >= pct before sysfs write (0..100)\n"
		"  --battery-path <path>    Override battery capacity sysfs path\n"
		"  --json                   Emit machine-readable JSON summary\n"
		"  --version                Print version and exit\n"
		"  --help                   Show this help and exit\n");
}

int main(int argc, char **argv)
{
	struct xr_fiemap_opts opts;
	struct xring_k4_fiemap_raw_ext *raw_exts = NULL;
	struct xring_k4_ufs_lba_range *ranges = NULL;
	char payload[XR_FIEMAP_MAX_SYSFS_BUF];
	uint32_t raw_count = 0U;
	uint32_t raw_cap = 0U;
	uint32_t range_count = 0U;
	uint64_t total_blocks = 0ULL;
	size_t written = 0U;
	bool ext_trunc = false;
	bool range_trunc = false;
	bool explicit_dry_run = false;
	int first_file = argc;
	int i;
	int rc;

	memset(&opts, 0, sizeof(opts));
	opts.block_size = 4096U;
	opts.max_ranges = XRING_K4_UFS_FBO_MAX_COUNT_BYTE;
	opts.max_chunk = XRING_K4_UFS_FBO_MAX_ENTRY_LEN;
	opts.max_extents = XR_FIEMAP_MAX_EXTENTS;
	opts.dry_run = true;
	opts.sync_before_map = true;
	opts.battery_path = "/sys/class/power_supply/battery/capacity";

	for (i = 1; i < argc; i++) {
		const char *arg = argv[i];

		if (strcmp(arg, "--") == 0) {
			first_file = i + 1;
			break;
		}
		if (arg[0] != '-') {
			first_file = i;
			break;
		}
		if (strcmp(arg, "--help") == 0 || strcmp(arg, "-h") == 0) {
			print_usage(stdout);
			return 0;
		}
		if (strcmp(arg, "--version") == 0) {
			printf("xr_ufs_fiemap %s\n", XR_FIEMAP_TOOL_VERSION);
			return 0;
		}
		if (strcmp(arg, "--dry-run") == 0) {
			opts.dry_run = true;
			explicit_dry_run = true;
		} else if (strcmp(arg, "--no-sync") == 0) {
			opts.sync_before_map = false;
		} else if (strcmp(arg, "--preload") == 0) {
			opts.preload_mode = true;
		} else if (strcmp(arg, "--json") == 0) {
			opts.json_output = true;
		} else if (strcmp(arg, "--sysfs") == 0 && i + 1 < argc) {
			opts.sysfs_path = argv[++i];
			if (!explicit_dry_run)
				opts.dry_run = false;
		} else if (strcmp(arg, "--battery-path") == 0 && i + 1 < argc) {
			opts.battery_path = argv[++i];
		} else if (strcmp(arg, "--block-size") == 0 && i + 1 < argc) {
			if (parse_u32_strict(argv[++i], &opts.block_size) != 0 ||
			    !xring_k4_is_valid_block_size(opts.block_size)) {
				fprintf(stderr, "xr_ufs_fiemap: invalid --block-size\n");
				return 2;
			}
		} else if (strcmp(arg, "--part-lba-offset") == 0 && i + 1 < argc) {
			if (parse_u64_strict(argv[++i], &opts.part_lba_offset) != 0) {
				fprintf(stderr, "xr_ufs_fiemap: invalid --part-lba-offset\n");
				return 2;
			}
		} else if (strcmp(arg, "--max-ranges") == 0 && i + 1 < argc) {
			if (parse_u32_strict(argv[++i], &opts.max_ranges) != 0 ||
			    opts.max_ranges == 0U ||
			    opts.max_ranges > XRING_K4_UFS_FBO_MAX_COUNT_BYTE) {
				fprintf(stderr, "xr_ufs_fiemap: invalid --max-ranges (1..255)\n");
				return 2;
			}
		} else if (strcmp(arg, "--max-chunk") == 0 && i + 1 < argc) {
			if (parse_u32_strict(argv[++i], &opts.max_chunk) != 0 ||
			    opts.max_chunk == 0U ||
			    opts.max_chunk > XRING_K4_UFS_FBO_MAX_ENTRY_LEN) {
				fprintf(stderr, "xr_ufs_fiemap: invalid --max-chunk\n");
				return 2;
			}
		} else if (strcmp(arg, "--max-extents") == 0 && i + 1 < argc) {
			if (parse_u32_strict(argv[++i], &opts.max_extents) != 0 ||
			    opts.max_extents == 0U ||
			    opts.max_extents > XR_FIEMAP_MAX_EXTENTS) {
				fprintf(stderr, "xr_ufs_fiemap: invalid --max-extents\n");
				return 2;
			}
		} else if (strcmp(arg, "--min-battery") == 0 && i + 1 < argc) {
			if (parse_u32_strict(argv[++i], &opts.min_battery) != 0 ||
			    opts.min_battery > 100U) {
				fprintf(stderr, "xr_ufs_fiemap: invalid --min-battery (0..100)\n");
				return 2;
			}
		} else {
			fprintf(stderr, "xr_ufs_fiemap: unknown or incomplete option: %s\n", arg);
			return 2;
		}
	}

	if (first_file >= argc) {
		print_usage(stderr);
		return 2;
	}

	if (!opts.dry_run && opts.min_battery > 0U) {
		rc = check_battery_guard(opts.battery_path, opts.min_battery);
		if (rc != 0) {
			fprintf(stderr, "xr_ufs_fiemap: battery check failed (%d: %s)\n",
				rc, strerror(-rc));
			return 3;
		}
	}

	for (i = first_file; i < argc; i++) {
		rc = collect_file_extents(argv[i], &opts, &raw_exts,
					  &raw_count, &raw_cap, &ext_trunc);
		if (rc != 0) {
			fprintf(stderr, "xr_ufs_fiemap: failed on '%s' (%d: %s)\n",
				argv[i], rc, strerror(-rc));
			free(raw_exts);
			return 1;
		}
	}

	if (raw_count > 1U)
		qsort(raw_exts, raw_count, sizeof(*raw_exts), cmp_raw_extent);

	ranges = calloc(opts.max_ranges, sizeof(*ranges));
	if (!ranges) {
		free(raw_exts);
		fprintf(stderr, "xr_ufs_fiemap: out of memory\n");
		return 1;
	}

	rc = xring_k4_fiemap_coalesce_to_lba(raw_exts, raw_count,
					     opts.block_size,
					     opts.part_lba_offset,
					     opts.max_chunk,
					     ranges, opts.max_ranges,
					     &range_count, &range_trunc);
	free(raw_exts);
	if (rc != 0) {
		free(ranges);
		fprintf(stderr, "xr_ufs_fiemap: coalesce failed (%d)\n", rc);
		return 1;
	}

	for (uint32_t r = 0U; r < range_count; r++)
		total_blocks += (uint64_t)ranges[r].length_blocks;

	if (opts.preload_mode && total_blocks > XRING_K4_UFS_FBO_PRELOAD_MAX_BLKS) {
		free(ranges);
		fprintf(stderr, "xr_ufs_fiemap: preload total_blocks=%llu exceeds 0x10000\n",
			(unsigned long long)total_blocks);
		return 4;
	}

	payload[0] = '\0';
	if (range_count > 0U) {
		uint32_t emitted = 0U;
		bool fmt_trunc = false;

		rc = xring_k4_fiemap_format_hex_list_fit(ranges, range_count,
							 payload, sizeof(payload),
							 &emitted, &written,
							 &fmt_trunc);
		if (rc != 0) {
			free(ranges);
			fprintf(stderr, "xr_ufs_fiemap: format hex list failed (%d)\n", rc);
			return 1;
		}
		if (fmt_trunc) {
			range_trunc = true;
			range_count = emitted;
			total_blocks = 0ULL;
			for (uint32_t r = 0U; r < range_count; r++)
				total_blocks += (uint64_t)ranges[r].length_blocks;
		}
	}
	free(ranges);

	if (!opts.dry_run && opts.sysfs_path && range_count > 0U) {
		rc = write_sysfs_payload(opts.sysfs_path, payload, written);
		if (rc != 0) {
			fprintf(stderr, "xr_ufs_fiemap: sysfs write '%s' failed (%d: %s)\n",
				opts.sysfs_path, rc, strerror(-rc));
			return 5;
		}
	}

	if (opts.json_output) {
		printf("{\"version\":\"%s\",\"files\":%d,\"raw_extents\":%u,"
		       "\"ranges\":%u,\"total_blocks\":%llu,\"block_size\":%u,"
		       "\"truncated\":%s,\"wrote_sysfs\":%s,\"payload_bytes\":%zu,"
		       "\"payload\":\"%s\"}\n",
		       XR_FIEMAP_TOOL_VERSION, argc - first_file, raw_count,
		       range_count, (unsigned long long)total_blocks, opts.block_size,
		       (ext_trunc || range_trunc) ? "true" : "false",
		       (!opts.dry_run && opts.sysfs_path && range_count > 0U) ? "true" : "false",
		       written, payload);
	} else if (written > 0U) {
		printf("%s\n", payload);
	}
	return 0;
}
