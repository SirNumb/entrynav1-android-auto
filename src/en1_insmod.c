/* Minimal ARM Linux module loader using init_module(2) syscall. */
#include <stdio.h>
#include <stdlib.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <errno.h>
#include <string.h>

int main(int argc, char **argv) {
    if (argc < 2) {
        fprintf(stderr, "usage: en1_insmod <file.ko> [params]\n");
        return 1;
    }
    int fd = open(argv[1], O_RDONLY);
    if (fd < 0) {
        fprintf(stderr, "en1_insmod: open %s: %s\n", argv[1], strerror(errno));
        return 1;
    }
    struct stat st;
    if (fstat(fd, &st) < 0) {
        fprintf(stderr, "en1_insmod: fstat %s: %s\n", argv[1], strerror(errno));
        close(fd);
        return 1;
    }
    void *buf = malloc((size_t)st.st_size);
    if (!buf) {
        close(fd);
        return 1;
    }
    ssize_t off = 0;
    while (off < st.st_size) {
        ssize_t n = read(fd, (char *)buf + off, (size_t)(st.st_size - off));
        if (n <= 0) {
            fprintf(stderr, "en1_insmod: read %s failed\n", argv[1]);
            free(buf);
            close(fd);
            return 1;
        }
        off += n;
    }
    close(fd);
    const char *params = (argc >= 3) ? argv[2] : "";
    long r = syscall(SYS_init_module, buf, (unsigned long)st.st_size, params);
    free(buf);
    if (r != 0) {
        fprintf(stderr, "en1_insmod: %s failed: %s\n", argv[1], strerror(errno));
        return 1;
    }
    return 0;
}
