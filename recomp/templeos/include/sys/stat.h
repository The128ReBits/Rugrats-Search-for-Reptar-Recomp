#pragma once
#include <sys/types.h>
struct stat { off_t st_size; long st_mtime; int st_mode; };
int stat(const char *, struct stat *);
