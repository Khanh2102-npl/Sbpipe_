#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "test_common.h"

static int ready(int fd, short events, int timeout)
{
        struct pollfd p = { .fd = fd, .events = events };
        CHECK(poll(&p, 1, timeout) >= 0);
        return p.revents;
}

static void faults(int writing)
{
        long page = sysconf(_SC_PAGESIZE);
        char *p = mmap(NULL, 2 * page, PROT_READ | PROT_WRITE,
                       MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        CHECK(p != MAP_FAILED && mprotect(p + page, page, PROT_NONE) == 0);
        int fd = device(PATH0, O_RDWR | O_NONBLOCK);
        char in[CAP], out[CAP];
        for (int i = 0; i < CAP; ++i)
                in[i] = i;
        CHECK(write(fd, in, 65) == 65);
        if (writing) {
                ERROR(write(fd, p + page - 8, 64), EFAULT);
                ERROR(write(fd, p + page, 1), EFAULT);
        } else {
                ERROR(read(fd, p + page, 1), EFAULT);
                ERROR(read(fd, p + page - 8, 64), EFAULT);
        }
        CHECK(write(fd, in + 65, CAP - 65) == CAP - 65);
        CHECK(read(fd, out, CAP) == CAP && !memcmp(in, out, CAP));
        ERROR(read(fd, out, 1), EAGAIN);
        close(fd);
        munmap(p, 2 * page);
}

static void interrupt(int sig) { (void)sig; }

enum action { READ_DATA, READ_EOF, READ_SIGNAL, WRITE_SPACE, WRITE_SIGNAL, POLL_DATA, POLL_SPACE };

static void wait_sleeping(pid_t pid)
{
        char path[80], line[512];
        snprintf(path, sizeof(path), "/proc/%d/stat", pid);
        for (int i = 0; i < 2000; ++i) {
                FILE *fp = fopen(path, "r");
                CHECK(fp && fgets(line, sizeof(line), fp));
                fclose(fp);
                if (strrchr(line, ')')[2] == 'S')
                        return;
                usleep(1000);
        }
        CHECK(0 && "child did not block");
}

static void blocked(enum action action)
{
        char buf[CAP] = {0};
        int r = device(PATH0, O_RDONLY), w = device(PATH0, O_WRONLY);
        int full = action == WRITE_SPACE || action == WRITE_SIGNAL || action == POLL_SPACE;
        if (full)
                CHECK(write(w, buf, CAP) == CAP);
        pid_t pid = fork();
        CHECK(pid >= 0);
        if (!pid) {
                struct sigaction sa = { .sa_handler = interrupt };
                CHECK(sigaction(SIGUSR1, &sa, NULL) == 0);
                if (!full)
                        close(w);
                switch (action) {
                case READ_DATA: CHECK(read(r, buf, 1) == 1 && buf[0] == 'x'); break;
                case READ_EOF: CHECK(read(r, buf, 1) == 0); break;
                case READ_SIGNAL: ERROR(read(r, buf, 1), EINTR); break;
                case WRITE_SPACE: CHECK(write(w, buf, WIDTH) == WIDTH); break;
                case WRITE_SIGNAL: ERROR(write(w, buf, WIDTH), EINTR); break;
                case POLL_DATA: CHECK(ready(r, POLLIN, 3000) & POLLIN); break;
                case POLL_SPACE: CHECK(ready(w, POLLOUT, 3000) & POLLOUT); break;
                }
                _exit(0);
        }
        wait_sleeping(pid);
        switch (action) {
        case READ_DATA: case POLL_DATA: CHECK(write(w, "x", 1) == 1); break;
        case READ_EOF: close(w); w = -1; break;
        case READ_SIGNAL: case WRITE_SIGNAL: CHECK(kill(pid, SIGUSR1) == 0); break;
        case WRITE_SPACE:
                CHECK(read(r, buf, WIDTH - 1) == WIDTH - 1);
                CHECK(read(r, buf, 1) == 1);
                break;
        case POLL_SPACE: CHECK(read(r, buf, 1) == 1); break;
        }
        int status;
        CHECK(waitpid(pid, &status, 0) == pid && WIFEXITED(status) && WEXITSTATUS(status) == 0);
        if (w >= 0)
                close(w);
        while (read(r, buf, CAP) > 0) {}
        close(r);
}

static void reaped(pid_t pid)
{
        int status;
        CHECK(waitpid(pid, &status, 0) == pid && WIFEXITED(status) && !WEXITSTATUS(status));
}

static void ring(size_t cap)
{
        unsigned char *src = malloc(cap + 64), *dst = malloc(cap + 64);
        CHECK(src && dst);
        for (size_t i = 0; i < cap + 64; ++i) src[i] = i * 23;
        int fd = device(PATH0, O_RDWR | O_NONBLOCK);
        int other = device(PATH0, O_RDONLY | O_NONBLOCK);
        CHECK(write(fd, src, 7) == 7 && read(other, dst, 7) == 7);
        CHECK(write(fd, src, cap) == (ssize_t)cap);
        ERROR(write(fd, src, 1), EAGAIN);
        CHECK(read(other, dst, 31) == 31);
        CHECK(read(fd, dst + 31, 33) == 33);
        CHECK(write(fd, src + cap, 64) == 64);
        CHECK(read(other, dst + 64, cap) == (ssize_t)cap);
        CHECK(!memcmp(src, dst, cap + 64));
        ERROR(read(fd, dst, 1), EAGAIN);
        close(other); close(fd);
        free(src); free(dst);
}

static void stream(void)
{
        char buf[CAP] = {0}, out[CAP];
        for (int mode = 0; mode <= 1; ++mode) {
                int fd = device(PATH0, O_RDWR | (mode ? O_NONBLOCK : 0));
                ERROR(lseek(fd, 0, SEEK_SET), ESPIPE);
                for (int used = 0; used <= CAP; used += (used == 0 ? 1 : CAP - 1)) {
                        CHECK(write(fd, buf, used) == used);
                        CHECK(read(fd, out, 0) == 0 && write(fd, buf, 0) == 0);
                        CHECK(read(fd, out, used) == used && !memcmp(buf, out, used));
                }
                close(fd);
        }
}

static void eof(void)
{
        char buf[4];
        int r = device(PATH0, O_RDONLY | O_NONBLOCK);
        CHECK(read(r, buf, 1) == 0);
        int a = device(PATH0, O_RDWR), b = device(PATH0, O_WRONLY);
        close(b);
        ERROR(read(r, buf, 1), EAGAIN);
        CHECK(write(a, "end", 3) == 3);
        close(a);
        CHECK(read(r, buf, 4) == 3 && !memcmp(buf, "end", 3));
        CHECK(read(r, buf, 1) == 0);
        close(r);
        blocked(READ_EOF);
}

static void large_write(void)
{
        char buf[CAP + 10], out[CAP];
        int fd = device(PATH0, O_RDWR | O_NONBLOCK);
        memset(buf, 'x', sizeof(buf));
        CHECK(write(fd, buf, CAP - 7) == CAP - 7);
        memset(buf, 'y', sizeof(buf));
        CHECK(write(fd, buf, sizeof(buf)) == 7);
        CHECK(read(fd, out, CAP) == CAP);
        for (int i = 0; i < CAP; ++i) CHECK(out[i] == (i < CAP - 7 ? 'x' : 'y'));
        close(fd);
}

/* Each child has a distinct byte value. A complete n-byte read is one write. */
static void competing(size_t n)
{
        enum { repeats = 100 };
        int gate[2], counts[WORKERS] = {0};
        pid_t children[WORKERS];
        char data[WIDTH];
        int fd = device(PATH0, O_RDWR);
        CHECK(pipe(gate) == 0);
        for (int i = 0; i < WORKERS; ++i) {
                children[i] = fork();
                CHECK(children[i] >= 0);
                if (!children[i]) {
                        close(gate[1]);
                        CHECK(read(gate[0], data, 1) == 0);
                        memset(data, 'A' + i, n);
                        for (int j = 0; j < repeats; ++j) CHECK(write(fd, data, n) == (ssize_t)n);
                        _exit(0);
                }
        }
        close(gate[0]); close(gate[1]);
        for (int j = 0; j < repeats * WORKERS; ++j) {
                CHECK(read(fd, data, n) == (ssize_t)n);
                int i = data[0] - 'A';
                CHECK(i >= 0 && i < WORKERS);
                for (size_t k = 1; k < n; ++k) CHECK(data[k] == data[0]);
                counts[i]++;
        }
        for (int i = 0; i < WORKERS; ++i) {
                reaped(children[i]);
                CHECK(counts[i] == repeats);
        }
        close(fd);
}

static void atomic_boundary(int n, int space, int nonblock)
{
        int fd = device(PATH0, O_RDWR | (nonblock ? O_NONBLOCK : 0));
        char old[CAP], data[WIDTH], out[CAP];
        memset(old, 'a', CAP); memset(data, 'b', WIDTH);
        int used = CAP - space;
        CHECK(write(fd, old, used) == used);
        int added = n;
        if (space < n && nonblock) {
                ERROR(write(fd, data, n), EAGAIN);
                added = 0;
        } else if (space < n) {
                pid_t p = fork();
                CHECK(p >= 0);
                if (!p) {
                        CHECK(write(fd, data, n) == n);
                        _exit(0);
                }
                wait_sleeping(p);
                CHECK(read(fd, out, 1) == 1 && out[0] == 'a');
                used--;
                reaped(p);
        } else {
                CHECK(write(fd, data, n) == n);
        }
        CHECK(read(fd, out, CAP) == used + added);
        CHECK(!memcmp(out, old, used) && !memcmp(out + used, data, added));
        close(fd);
}

static void atomic_writes(void)
{
        const int sizes[] = {1, 63, 64};
        for (int i = 0; i < 3; ++i) {
                int n = sizes[i];
                for (int free_bytes = n - 1; free_bytes <= n + 1; ++free_bytes)
                        for (int mode = 0; mode < 2; ++mode)
                                atomic_boundary(n, free_bytes, mode);
                competing(n);
        }
        int fd = device(PATH0, O_RDWR);
        char old[CAP] = {0}, out[CAP];
        CHECK(write(fd, old, CAP - 63) == CAP - 63);
        pid_t p = fork();
        CHECK(p >= 0);
        if (!p) {
                struct sigaction sa = { .sa_handler = interrupt };
                CHECK(sigaction(SIGUSR1, &sa, NULL) == 0);
                memset(out, 'z', WIDTH);
                ERROR(write(fd, out, WIDTH), EINTR);
                _exit(0);
        }
        wait_sleeping(p);
        CHECK(kill(p, SIGUSR1) == 0);
        reaped(p);
        CHECK(read(fd, out, CAP) == CAP - 63 && !memcmp(out, old, CAP - 63));
        close(fd);
}

static void nonblocking(void)
{
        char buf[CAP] = {0};
        int fd = device(PATH0, O_RDWR | O_NONBLOCK);
        ERROR(read(fd, buf, 1), EAGAIN);
        CHECK(write(fd, buf, CAP) == CAP);
        ERROR(write(fd, buf, 1), EAGAIN);
        ERROR(write(fd, buf, CAP), EAGAIN);
        CHECK(read(fd, buf, CAP) == CAP);
        close(fd);
        fd = device(PATH0, O_RDONLY | O_NONBLOCK);
        CHECK(read(fd, buf, 1) == 0);
        close(fd);
}

static void polling(void)
{
        char buf[CAP] = {0};
        int fd = device(PATH0, O_RDWR | O_NONBLOCK);
        CHECK(ready(fd, POLLIN | POLLOUT, 0) == POLLOUT);
        CHECK(write(fd, buf, CAP - 1) == CAP - 1);
        CHECK(ready(fd, POLLIN | POLLOUT, 0) == (POLLIN | POLLOUT));
        ERROR(write(fd, buf, WIDTH), EAGAIN);
        CHECK(write(fd, buf, 1) == 1);
        CHECK(ready(fd, POLLIN | POLLOUT, 0) == POLLIN);
        CHECK(read(fd, buf, CAP) == CAP);
        close(fd);
        fd = device(PATH0, O_RDONLY);
        CHECK(ready(fd, POLLIN, 0) == 0);
        close(fd);
        blocked(POLL_DATA); blocked(POLL_SPACE);
}

static void lifetime(void)
{
        char byte;
        int control[2], r = device(PATH0, O_RDONLY | O_NONBLOCK);
        int w = device(PATH0, O_WRONLY), copy = dup(w);
        CHECK(copy >= 0 && pipe(control) == 0);
        close(w);
        pid_t p = fork();
        CHECK(p >= 0);
        if (!p) {
                close(control[1]); close(r);
                CHECK(read(control[0], &byte, 1) == 0);
                close(copy);
                _exit(0);
        }
        close(copy); close(control[0]);
        ERROR(read(r, &byte, 1), EAGAIN);
        close(control[1]);
        reaped(p);
        CHECK(read(r, &byte, 1) == 0);
        close(r);
}

static void isolation(void)
{
        char byte;
        int a = device(PATH0, O_RDWR), b = device(PATH1, O_RDWR | O_NONBLOCK);
        int done[2];
        CHECK(pipe(done) == 0);
        pid_t p = fork();
        CHECK(p >= 0);
        if (!p) {
                close(done[0]);
                CHECK(read(a, &byte, 1) == 1 && byte == 'a');
                CHECK(write(done[1], &byte, 1) == 1);
                _exit(0);
        }
        close(done[1]);
        wait_sleeping(p);
        CHECK(write(b, "b", 1) == 1 && read(b, &byte, 1) == 1 && byte == 'b');
        CHECK(ready(done[0], POLLIN, 100) == 0);
        CHECK(write(a, "a", 1) == 1);
        reaped(p);
        ERROR(read(b, &byte, 1), EAGAIN);
        close(done[0]); close(a); close(b);
}

int main(int argc, char **argv)
{
        if (argc < 2) return 2;
        test = argv[1];
        alarm(12);
        if (!strcmp(test, "TC03")) ring(CAP);
        else if (!strcmp(test, "TC04")) stream();
        else if (!strcmp(test, "TC05")) blocked(READ_DATA);
        else if (!strcmp(test, "TC06")) eof();
        else if (!strcmp(test, "TC07")) large_write();
        else if (!strcmp(test, "TC08")) blocked(WRITE_SPACE);
        else if (!strcmp(test, "TC09")) atomic_writes();
        else if (!strcmp(test, "TC10")) nonblocking();
        else if (!strcmp(test, "TC11")) { blocked(READ_SIGNAL); blocked(WRITE_SIGNAL); }
        else if (!strcmp(test, "TC12")) faults(1);
        else if (!strcmp(test, "TC13")) faults(0);
        else if (!strcmp(test, "TC14")) polling();
        else if (!strcmp(test, "TC15")) lifetime();
        else if (!strcmp(test, "TC16")) isolation();
        else if (!strcmp(test, "TC19") && argc == 3) {
                long cap = strtol(argv[2], NULL, 10);
                CHECK(cap >= WIDTH && cap <= 4096);
                ring(cap);
        } else return 2;
        return 0;
}