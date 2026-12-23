#define _GNU_SOURCE
#include <errno.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "test_common.h"

enum { RECORD_SIZE = 64, STRESS_SECONDS = 60 };

struct record {
        uint32_t magic;
        uint32_t writer;
        uint32_t sequence;
        uint32_t checksum;
        unsigned char payload[48];
};

_Static_assert(sizeof(struct record) == RECORD_SIZE,
               "record must be 64 bytes");

static pthread_mutex_t read_lock = PTHREAD_MUTEX_INITIALIZER;
static atomic_uint writers_ready;
static atomic_bool stop_writers;
static atomic_uint_fast64_t records_read;
static atomic_uint_fast64_t records_written;

static uint32_t checksum(const struct record *r)
{
        return r->magic ^ r->writer ^ r->sequence ^ 0x9e3779b9U;
}

/*
 * Ghi trọn một record.
 * Record có kích thước 64 byte nên thuộc nhóm atomic write.
 */
static void write_record(int fd, const struct record *r)
{
        for (;;) {
                ssize_t n = write(fd, r, sizeof(*r));

                if (n == (ssize_t)sizeof(*r)) {
                        atomic_fetch_add(&records_written, 1);
                        return;
                }

                if (n < 0 && errno == EINTR)
                        continue;

                fprintf(stderr,
                        "FAIL TC17 write record: returned %zd errno=%d\n",
                        n, errno);
                exit(1);
        }
}

/*
 * Đọc một record.
 * Trả về:
 *   1: đọc đủ một record.
 *   0: EOF trước khi đọc byte nào.
 *   Lỗi: chương trình kết thúc.
 */
static int read_record(int fd, struct record *r)
{
        size_t done = 0;

        while (done < sizeof(*r)) {
                ssize_t n = read(fd, (char *)r + done,
                                 sizeof(*r) - done);

                if (n > 0) {
                        done += (size_t)n;
                        continue;
                }

                if (n < 0 && errno == EINTR)
                        continue;

                if (n == 0 && done == 0)
                        return 0;

                fprintf(stderr,
                        "FAIL TC17 read record: returned %zd, "
                        "received %zu/%zu bytes, errno=%d\n",
                        n, done, sizeof(*r), errno);
                exit(1);
        }

        return 1;
}

static void *writer_thread(void *arg)
{
        uint32_t id = (uint32_t)(uintptr_t)arg;
        int fd = device(PATH0, O_WRONLY);
        struct record r;

        atomic_fetch_add(&writers_ready, 1);

        uint32_t seq = 0;

        while (!atomic_load(&stop_writers)) {
                r.magic = 0x53425050U;
                r.writer = id;
                r.sequence = seq++;
                r.checksum = checksum(&r);

                memset(r.payload, (int)('A' + id),
                       sizeof(r.payload));

                write_record(fd, &r);
        }

        close(fd);
        return NULL;
}

static void *reader_thread(void *arg)
{
        (void)arg;

        int fd = device(PATH0, O_RDONLY);

        for (;;) {
                struct record r;
                int result;

                /*
                 * Một Reader đọc trọn record trước khi Reader khác
                 * được phép đọc tiếp.
                 */
                pthread_mutex_lock(&read_lock);
                result = read_record(fd, &r);
                pthread_mutex_unlock(&read_lock);

                if (result == 0)
                        break;

                CHECK(r.magic == 0x53425050U);
                CHECK(r.writer < WORKERS);
                CHECK(r.checksum == checksum(&r));

                for (size_t i = 0; i < sizeof(r.payload); ++i) {
                        CHECK(r.payload[i] ==
                              (unsigned char)('A' + r.writer));
                }

                atomic_fetch_add(&records_read, 1);
        }

        close(fd);
        return NULL;
}

int main(void)
{
        pthread_t writers[WORKERS];
        pthread_t readers[WORKERS];

        struct timespec start, deadline, end;

        test = "TC17";

        atomic_init(&writers_ready, 0);
        atomic_init(&stop_writers, false);
        atomic_init(&records_read, 0);
        atomic_init(&records_written, 0);

        printf("TC17: starting %d writers and %d readers\n",
               WORKERS, WORKERS);

        /* 1. Khởi động Writer trước. */
        for (uintptr_t i = 0; i < WORKERS; ++i) {
                CHECK(pthread_create(&writers[i], NULL,
                                     writer_thread, (void *)i) == 0);
        }

        /* 2. Đợi toàn bộ Writer mở thiết bị. */
        while (atomic_load(&writers_ready) < WORKERS)
                sched_yield();

        /* 3. Khởi động Reader. */
        for (uintptr_t i = 0; i < WORKERS; ++i) {
                CHECK(pthread_create(&readers[i], NULL,
                                     reader_thread, (void *)i) == 0);
        }

        /* 4. Bắt đầu tính thời gian stress 60 giây. */
        CHECK(clock_gettime(CLOCK_MONOTONIC, &start) == 0);

        deadline = start;
        deadline.tv_sec += STRESS_SECONDS;

        printf("TC17: stress running for %d seconds...\n",
               STRESS_SECONDS);
        fflush(stdout);

        while (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME,
                               &deadline, NULL) == EINTR) {
                /* Tiếp tục đợi đến deadline. */
        }

        /* 5. Yêu cầu Writer dừng. */
        atomic_store(&stop_writers, true);

        for (int i = 0; i < WORKERS; ++i)
                CHECK(pthread_join(writers[i], NULL) == 0);

        /*
         * Writer đã đóng file.
         * Reader tiếp tục lấy dữ liệu còn lại trong buffer,
         * sau đó nhận EOF và kết thúc.
         */
        for (int i = 0; i < WORKERS; ++i)
                CHECK(pthread_join(readers[i], NULL) == 0);

        CHECK(clock_gettime(CLOCK_MONOTONIC, &end) == 0);

        uint64_t written = atomic_load(&records_written);
        uint64_t read = atomic_load(&records_read);

        double elapsed =
                (double)(end.tv_sec - start.tv_sec) +
                (double)(end.tv_nsec - start.tv_nsec) / 1000000000.0;

        CHECK(written > 0);
        CHECK(read == written);

        printf("TC17 stress completed:\n");
        printf("  duration       : %.2f seconds\n", elapsed);
        printf("  writers        : %d\n", WORKERS);
        printf("  readers        : %d\n", WORKERS);
        printf("  records written: %llu\n",
               (unsigned long long)written);
        printf("  records read   : %llu\n",
               (unsigned long long)read);
        printf("  total bytes    : %llu\n",
               (unsigned long long)(read * RECORD_SIZE));

        printf("PASS TC17\n");

        return 0;
}