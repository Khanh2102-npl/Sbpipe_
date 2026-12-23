#ifndef SBPIPE_TEST_COMMON_H
#define SBPIPE_TEST_COMMON_H

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>

#define CHECK(expr) do { if (!(expr)) { \
        fprintf(stderr, "FAIL %s line %d: %s (errno=%d)\n", test, __LINE__, #expr, errno); \
        exit(1); } } while (0)
#define ERROR(call, code) CHECK((call) == -1 && errno == (code))
#define PATH0 "/dev/sbpipe0"
#define PATH1 "/dev/sbpipe1"
enum { CAP = 131, WIDTH = 64, WORKERS = 4 };
static const char *test;

static inline int device(const char *path, int flags)
{
        int fd = open(path, flags);
        CHECK(fd >= 0);
        return fd;
}

#endif#ifndef SBPIPE_TEST_COMMON_H
#define SBPIPE_TEST_COMMON_H

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>

#define CHECK(expr) do { if (!(expr)) { \
        fprintf(stderr, "FAIL %s line %d: %s (errno=%d)\n", test, __LINE__, #expr, errno); \
        exit(1); } } while (0)
#define ERROR(call, code) CHECK((call) == -1 && errno == (code))
#define PATH0 "/dev/sbpipe0"
#define PATH1 "/dev/sbpipe1"
enum { CAP = 131, WIDTH = 64, WORKERS = 4 };
static const char *test;

static inline int device(const char *path, int flags)
{
        int fd = open(path, flags);
        CHECK(fd >= 0);
        return fd;
}

#endif