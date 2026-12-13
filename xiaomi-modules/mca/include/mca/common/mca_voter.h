/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Clean-room MCA votable header reconstructed from
 * xiaomi-modules/mca/mca_common/mca_voter.c and OS4 mca_common.ko disassembly.
 */
#ifndef _MCA_COMMON_MCA_VOTER_H_
#define _MCA_COMMON_MCA_VOTER_H_

#include <linux/debugfs.h>
#include <linux/errno.h>
#include <linux/init.h>
#include <linux/kernel.h>
#include <linux/list.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/seq_file.h>
#include <linux/slab.h>
#include <linux/spinlock.h>
#include <linux/string.h>
#include <linux/types.h>

struct mca_votable;

enum mca_vote_type {
	MCA_VOTE_MIN = 0,
	MCA_VOTE_MAX = 1,
	MCA_VOTE_OR = 2,
	MCA_VOTE_AND = 3,
	NUM_VOTABLE_TYPES,
};

void mca_lock_votable(struct mca_votable *votable);
void mca_unlock_votable(struct mca_votable *votable);
bool mca_is_override_vote_enabled_locked(struct mca_votable *votable);
bool mca_is_override_vote_enabled(struct mca_votable *votable);
bool mca_is_client_vote_enabled_locked(struct mca_votable *votable, const char *client_str);
bool mca_is_client_vote_enabled(struct mca_votable *votable, const char *client_str);
int mca_get_client_vote_locked(struct mca_votable *votable, const char *client_str);
int mca_get_client_vote(struct mca_votable *votable, const char *client_str);
int mca_get_effective_result_locked(struct mca_votable *votable);
int mca_get_effective_result(struct mca_votable *votable);
const char *mca_get_effective_client_locked(struct mca_votable *votable);
const char *mca_get_effective_client(struct mca_votable *votable);
int mca_vote(struct mca_votable *votable, const char *client_str, bool enabled, int val);
int mca_vote_override(struct mca_votable *votable, const char *override_client, bool enabled, int val);
int mca_rerun_election(struct mca_votable *votable);
struct mca_votable *mca_find_votable(const char *name);
struct mca_votable *mca_create_votable(const char *name, int votable_type,
	int (*callback)(struct mca_votable *votable, void *data,
		int effective_result, const char *effective_client),
	int default_value, void *data);
void mca_destroy_votable(struct mca_votable *votable);

#endif /* _MCA_COMMON_MCA_VOTER_H_ */
