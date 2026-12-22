#pragma once   /* plat.h names these types; there are no threads here (libc_tos.c) */
typedef int pthread_mutex_t, pthread_cond_t;
#define PTHREAD_MUTEX_INITIALIZER 0
#define PTHREAD_COND_INITIALIZER 0
