#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/mutex.h>

#include <linux/netfilter.h>
#include <linux/netfilter_ipv4.h>
#include <linux/ip.h>
#include <linux/udp.h>
#include <linux/icmp.h>

#include <net/netfilter/nf_conntrack.h>

#include "miicmpfilter.h"
#include "miicmpfilter_nl.h"

#define DRIVER_NAME "miicmpfilter"
#define DRIVER_VERSION "1.0"

static DEFINE_MUTEX(miicmpfilter_lock);
static bool net_registered = false;
static bool net_exiting = false;
static unsigned int hook_func(void *priv, struct sk_buff *skb, const struct nf_hook_state *state)
{
	u_int16_t dport = 0;
	const char *interface = NULL;
	char unreached_ip[16] = { 0 };
	struct iphdr _iph, *ip_header = NULL;
	struct icmphdr _icmph, *icmp_header = NULL;
	struct iphdr _inner_iph, *inner_ip = NULL;
	struct udphdr _udph, *udp_header = NULL;
	int net_off;
	unsigned int outer_ihl, icmp_off, inner_off, inner_ihl, udp_off;

	if (skb == NULL || skb->dev == NULL)
		return NF_ACCEPT;

	interface = skb->dev->name;
	if (strcmp(interface, "wlan0") != 0 &&
	    strcmp(interface, "wlan1") != 0)
		return NF_ACCEPT;

	net_off = skb_network_offset(skb);
	if (net_off < 0)
		return NF_ACCEPT;

	ip_header = skb_header_pointer(skb, net_off, sizeof(_iph), &_iph);
	if (!ip_header || ip_header->ihl < 5 || ip_header->protocol != IPPROTO_ICMP)
		return NF_ACCEPT;

	outer_ihl = ip_header->ihl * 4;
	icmp_off = (unsigned int)net_off + outer_ihl;
	icmp_header = skb_header_pointer(skb, icmp_off, sizeof(_icmph), &_icmph);
	if (!icmp_header || icmp_header->type != ICMP_DEST_UNREACH)
		return NF_ACCEPT;

	inner_off = icmp_off + sizeof(*icmp_header);
	inner_ip = skb_header_pointer(skb, inner_off, sizeof(_inner_iph), &_inner_iph);
	if (!inner_ip || inner_ip->ihl < 5 || inner_ip->protocol != IPPROTO_UDP)
		return NF_ACCEPT;

	inner_ihl = inner_ip->ihl * 4;
	udp_off = inner_off + inner_ihl;
	udp_header = skb_header_pointer(skb, udp_off, sizeof(_udph), &_udph);
	if (!udp_header)
		return NF_ACCEPT;

	dport = ntohs(udp_header->dest);

	scnprintf(unreached_ip, sizeof(unreached_ip), "%pI4", &ip_header->saddr);
	send_nl_msg(dport, unreached_ip, interface);
	return NF_ACCEPT;
}

static struct nf_hook_ops miicmpfilter_hook[] = {
	{
		.hook = hook_func,
		.pf = PF_INET,
		.hooknum = NF_INET_POST_ROUTING,
		.priority = NF_IP_PRI_FIRST,
	},
};

bool register_net_hook(void)
{
	int ret = 0;

	mutex_lock(&miicmpfilter_lock);
	if (net_exiting) {
		mutex_unlock(&miicmpfilter_lock);
		return false;
	}
	if (net_registered)
	{
		mutex_unlock(&miicmpfilter_lock);
		printk (KERN_INFO "MIICMPFILTER: net hook is already registered");
		return true;
	}

	ret = nf_register_net_hooks(&init_net, miicmpfilter_hook, ARRAY_SIZE(miicmpfilter_hook));
	if (ret)
	{
		mutex_unlock(&miicmpfilter_lock);
		printk (KERN_ERR "MIICMPFILTER: Cannot register netfilter");
		return false;
	}

	net_registered = true;
	mutex_unlock(&miicmpfilter_lock);
	printk(KERN_INFO "MIICMPFILTER: register_net_hook");
	return true;
}

bool unregister_net_hook(void)
{
	mutex_lock(&miicmpfilter_lock);
	if (!net_registered)
	{
		mutex_unlock(&miicmpfilter_lock);
		printk (KERN_INFO "MIICMPFILTER: net hook is already unregistered");
		return true;
	}

	nf_unregister_net_hooks(&init_net, miicmpfilter_hook, ARRAY_SIZE(miicmpfilter_hook));
	net_registered = false;
	mutex_unlock(&miicmpfilter_lock);
	printk(KERN_INFO "MIICMPFILTER: unregister_net_hook");
	return true;
}

static int miicmpfilter_module_init(void)
{
	if (!register_genl_family())
		return -1;

	net_registered = false;
	printk(KERN_INFO "MIICMPFILTER: init");
	return 0;
}

static void miicmpfilter_module_exit(void)
{
	/* Block new net hook registrations and drain softirq hooks before genl unreg */
	mutex_lock(&miicmpfilter_lock);
	net_exiting = true;
	if (net_registered) {
		nf_unregister_net_hooks(&init_net, miicmpfilter_hook, ARRAY_SIZE(miicmpfilter_hook));
		net_registered = false;
	}
	mutex_unlock(&miicmpfilter_lock);
	unregister_genl_family();
	printk(KERN_INFO "MIICMPFILTER: exit");
}

module_init(miicmpfilter_module_init);
module_exit(miicmpfilter_module_exit);
MODULE_LICENSE("GPL v2");
MODULE_AUTHOR("Deshou Lin <lindeshou@xiaomi.com>");
MODULE_DESCRIPTION("icmp unreach module using netfilter hooks");
MODULE_ALIAS_RTNL_LINK(DRIVER_NAME);
MODULE_VERSION(DRIVER_VERSION);
