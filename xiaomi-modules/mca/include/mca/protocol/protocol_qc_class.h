/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Clean-room MCA QC protocol class header reconstructed from
 * xiaomi-modules/mca/mca_protocol/protocol_qc/mca_protocol_qc_class.c
 * and OS4 disassembly (TYPEC_PORT_MAX=2, ops offsets 0x00..0x18).
 */
#ifndef _MCA_PROTOCOL_QC_CLASS_H_
#define _MCA_PROTOCOL_QC_CLASS_H_

#include <linux/platform_device.h>
#include <linux/types.h>
#include <mca/protocol/protocol_class.h>

#ifndef _MCA_TYPEC_PORT_ENUM_
#define _MCA_TYPEC_PORT_ENUM_
enum mca_typec_port_num {
	TYPEC_PORT_0 = 0,
	TYPEC_PORT_1 = 1,
	TYPEC_PORT_MAX = 2,
};
#endif

#define QC3_STEP_SIZE		200

enum mca_qc_volt_cmd {
	QC3_SINGLE_INCREMENT = 0,
	QC3_SINGLE_DECREMENT = 1,
	QC2_FORCE_5V = 2,
};

struct protocol_class_qc_ops {
	int (*protocol_qc_get_qc_type)(int *type, void *data);
	int (*protocol_qc_set_volt)(void *data, int volt);
	int (*protocol_qc_set_volt_cmd)(void *data, int hvdcp_cmd);
	int (*protocol_qc3_check_class_type)(int *type, void *data);
};

int protocol_class_qc3_check_class_type(unsigned int port_num, int *type);
int protocol_class_qc_get_qc_type(unsigned int port_num, int *type);
int protocol_class_qc_set_volt(unsigned int port_num, int volt);
int protocol_class_qc_set_volt_cmd(unsigned int port_num, int hvdcp_cmd);
int protocol_class_qc_register_ops(unsigned int port_num,
	struct protocol_class_qc_ops *ops, void *data);

#endif /* _MCA_PROTOCOL_QC_CLASS_H_ */
