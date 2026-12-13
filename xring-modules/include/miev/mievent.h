#ifndef _EVENT_MIEVENT_H_
#define _EVENT_MIEVENT_H_

#include <linux/module.h>
#include <linux/kernel.h>

#define FORMAT_COMMA_SIZE 1
#define FORMAT_COLON_SIZE 1
#define FORMAT_QUOTES_SIZE 2



/* mievent struct (layout verified against OS4 miev.ko: sizeof=0x20) */
struct misight_mievent {
	unsigned int eventid;
	int para_cnt;
	int used_size;
	time64_t time;
	char **buf_ptr;
};

#if IS_ENABLED(CONFIG_MIEV)
struct misight_mievent *cdev_tevent_alloc(unsigned int eventid);
int cdev_tevent_add_int(struct misight_mievent *event, const char *key,
			long value);
int cdev_tevent_add_str(struct misight_mievent *event, const char *key,
			const char *value);
int cdev_tevent_write(struct misight_mievent *event);
void cdev_tevent_destroy(struct misight_mievent *event);
#else
static inline struct misight_mievent *cdev_tevent_alloc(unsigned int eventid)
{
	return NULL;
}
static inline int cdev_tevent_add_int(struct misight_mievent *event, const char *key,
				      long value)
{
	return 0;
}
static inline int cdev_tevent_add_str(struct misight_mievent *event, const char *key,
				      const char *value)
{
	return 0;
}
static inline int cdev_tevent_write(struct misight_mievent *event)
{
	return 0;
}
static inline void cdev_tevent_destroy(struct misight_mievent *event)
{
}
#endif
#endif // _EVENT_MIEVENT_H_
