#include <linux/kernel.h>
#include <stdarg.h>
#include "laylaos_glue.h"

#undef printk
int printk(const char *fmt, ...);
int npf_vsnprintf(char *buffer, size_t bufsz, char const *format, va_list vlist);


void _dev_printk(const char *level, const struct device *dev, const char *fmt, ...)
{
    printk("[ath9k LOG] ");
    va_list args;
    va_start(args, fmt);
    vprintk(fmt, args);
    va_end(args);
    //printk("\n");
}

void _dev_err(const struct device *dev, const char *fmt, ...)
{
    printk("[ath9k ERROR] ");
    va_list args;
    va_start(args, fmt);
    vprintk(fmt, args);
    va_end(args);
    //printk("\n");
}

void _dev_warn(const struct device *dev, const char *fmt, ...)
{
    printk("[ath9k WARNING] ");
    va_list args;
    va_start(args, fmt);
    vprintk(fmt, args);
    va_end(args);
    //printk("\n");
}

void _dev_info(const struct device *dev, const char *fmt, ...)
{
    printk("[ath9k INFO] ");
    va_list args;
    va_start(args, fmt);
    vprintk(fmt, args);
    va_end(args);
    //printk("\n");
}

void netdev_err(const struct net_device *dev, const char *fmt, ...)
{
    printk("[ath9k netdev ERR] ");
    va_list args;
    va_start(args, fmt);
    vprintk(fmt, args);
    va_end(args);
    //printk("\n");
}

void netdev_info(const struct net_device *dev, const char *fmt, ...)
{
    printk("[ath9k netdev INFO] ");
    va_list args;
    va_start(args, fmt);
    vprintk(fmt, args);
    va_end(args);
    //printk("\n");
}

int _printk(const char *fmt, ...)
{
    int i;
    va_list args;
    va_start(args, fmt);
    i = vprintk(fmt, args); 
    va_end(args);
    return i;
}

int printf(const char *fmt, ...)
{
    int i;
    va_list args;
    va_start(args, fmt);
    i = vprintk(fmt, args); 
    va_end(args);
    return i;
}

int snprintf(char *buf, size_t size, const char *fmt, ...)
{
    va_list args;
    va_start(args, fmt);
    int res = npf_vsnprintf(buf, size, fmt, args);
    va_end(args);
    return res;
}

int scnprintf(char *buf, size_t size, const char *fmt, ...)
{
    va_list args;
    va_start(args, fmt);
    int res = npf_vsnprintf(buf, size, fmt, args);
    va_end(args);

    return (res >= size) ? (size - 1) : res;
}

int sprintf(char *buf, const char *fmt, ...)
{
    va_list args;
    va_start(args, fmt);
    int res = npf_vsnprintf(buf, 4096, fmt, args); // Use a safe default buffer bound
    va_end(args);
    return res;
}

int sscanf(const char *buf, const char *fmt, ...)
{
    return 0;
}

void setbuf(void *stream, char *buf)
{
    return;
}

int __printk_ratelimit(const char *func)
{
    return 1; 
}

int ___ratelimit(struct ratelimit_state *rs, const char *func)
{
    return 1;
}

