#ifndef RKV_UTIL_LOG_H
#define RKV_UTIL_LOG_H

typedef enum {
    RKV_LOG_DEBUG, // 0
    RKV_LOG_INFO,
    RKV_LOG_WARN,
    RKV_LOG_ERROR,
} rkv_log_level;

void rkv_log_set_level(rkv_log_level level);
void rkv_log(rkv_log_level level, const char *fmt, ...);

void rkv_log_debug(const char *fmt, ...);
void rkv_log_info(const char *fmt, ...);
void rkv_log_warn(const char *fmt, ...);
void rkv_log_error(const char *fmt, ...);

#endif
