# SPDX-License-Identifier: GPL-2.0-only
# Standalone host build Makefile for xr_ufs_fiemap (use scripts/build_k4_batch_618.py
# for deterministic 3-target R1 == R2 cross builds).

CC ?= clang
CFLAGS ?= -std=c11 -O2 -Wall -Wextra -Werror -U_FORTIFY_SOURCE -D_FORTIFY_SOURCE=3 \
          -ffunction-sections -fdata-sections -fPIE -fno-ident -g0
LDFLAGS ?= -pie -Wl,--gc-sections -Wl,-z,relro,-z,now -Wl,-z,noexecstack -Wl,--build-id=none
INC := -I../../include

all: xr_ufs_fiemap

xr_ufs_fiemap: xr_ufs_fiemap.c ../../include/xring_k4_logic.h
	$(CC) $(CFLAGS) $(INC) xr_ufs_fiemap.c $(LDFLAGS) -o $@

clean:
	rm -f xr_ufs_fiemap

.PHONY: all clean
