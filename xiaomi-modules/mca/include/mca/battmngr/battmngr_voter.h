/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Copyright (c) 2024 Xiaomi Technologies Co., Ltd.
 */
#ifndef __BATTMNGR_VOTER_H
#define __BATTMNGR_VOTER_H

#include <linux/debugfs.h>
#include <linux/errno.h>
#include <linux/kernel.h>
#include <linux/list.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/printk.h>
#include <linux/seq_file.h>
#include <linux/slab.h>
#include <linux/spinlock.h>
#include <linux/string.h>
#include <linux/types.h>

struct votable;

enum votable_type {
	VOTE_MIN = 0,
	VOTE_MAX = 1,
	VOTE_SET_ANY = 2,
	NUM_VOTABLE_TYPES = 3,
};

#define CHG_INIT_VOTER		"CHG_INIT_VOTER"
#define CHG_AWAKE_VOTER		"CHG_AWAKE_VOTER"
#define JEITA_VOTER		"JEITA_VOTER"
#define THERMAL_DAEMON_VOTER	"THERMAL_DAEMON_VOTER"

void lock_votable(struct votable *votable);
void unlock_votable(struct votable *votable);
bool is_override_vote_enabled_locked(struct votable *votable);
bool is_override_vote_enabled(struct votable *votable);
bool is_client_vote_enabled_locked(struct votable *votable, const char *client_str);
bool is_client_vote_enabled(struct votable *votable, const char *client_str);
int get_client_vote_locked(struct votable *votable, const char *client_str);
int get_client_vote(struct votable *votable, const char *client_str);
int get_effective_result_locked(struct votable *votable);
int get_effective_result(struct votable *votable);
const char *get_effective_client_locked(struct votable *votable);
const char *get_effective_client(struct votable *votable);
int vote(struct votable *votable, const char *client_str, bool enabled, int val);
int vote_override(struct votable *votable, const char *override_client,
		  bool enabled, int val);
int rerun_election(struct votable *votable);
struct votable *find_votable(const char *name);
struct votable *create_votable(const char *name,
			       int votable_type_pogo,
			       int (*callback)(struct votable *votable,
					       void *data,
					       int effective_result,
					       const char *effective_client),
			       void *data);
void destroy_votable(struct votable *votable);
void battmngr_voter_debugfs_exit(void);

#endif /* __BATTMNGR_VOTER_H */
