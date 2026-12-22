#pragma once
#include <stddef.h>
#include <stdarg.h>
#include <sys/types.h>
typedef struct _IO_FILE FILE;
extern FILE *const stdin, *const stdout, *const stderr;
#define SEEK_SET 0
#define SEEK_CUR 1
#define SEEK_END 2
#define EOF (-1)
#define BUFSIZ 1024
FILE *fopen(const char *, const char *);
int fclose(FILE *), fflush(FILE *), fseek(FILE *, long, int), fseeko(FILE *, off_t, int);
long ftell(FILE *);
off_t ftello(FILE *);
size_t fread(void *, size_t, size_t, FILE *), fwrite(const void *, size_t, size_t, FILE *);
char *fgets(char *, int, FILE *);
int fputs(const char *, FILE *), fputc(int, FILE *), putc(int, FILE *), putchar(int), puts(const char *);
int printf(const char *, ...), fprintf(FILE *, const char *, ...), sprintf(char *, const char *, ...);
int snprintf(char *, size_t, const char *, ...), sscanf(const char *, const char *, ...);
int vprintf(const char *, va_list), vfprintf(FILE *, const char *, va_list), vsprintf(char *, const char *, va_list);
int vsnprintf(char *, size_t, const char *, va_list);
int remove(const char *), rename(const char *, const char *);
