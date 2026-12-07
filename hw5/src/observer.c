#include "net.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

static int Observe(int fd) {
    const unsigned char subscription = SUBSCRIBE;
    unsigned char bytes[1024];
    long long nextSubscribe = 0;
    long long deadline = NowMs() + PEER_TIMEOUT_MS;
    long long now;

    while ((now = NowMs()) < deadline) {
        if (now >= nextSubscribe) {
            ssize_t sent = send(fd, &subscription, 1, 0);
            if (sent < 0 && errno == EINTR) continue;
            if (sent != 1) break;
            nextSubscribe = now + HEARTBEAT_MS;
        }
        long long until = nextSubscribe < deadline ? nextSubscribe : deadline;
        int size = ReceiveUntil(fd, bytes, sizeof(bytes), until);
        if (size < 0) break;
        if (size == 0) continue;
        deadline = NowMs() + PEER_TIMEOUT_MS;
        if (size == 1 && bytes[0] == ACK) continue;

        int ending = bytes[0] == STOP;
        size_t length = (size_t)(size - ending);
        if (fwrite(bytes + ending, 1, length, stdout) != length || fflush(stdout) == EOF) {
            perror("stdout");
            break;
        }
        if (ending) return 0;
    }
    return 1;
}

int main(int argc, char **argv) {
    if (argc != 3) {
        printf("Использование: %s IP PORT\n", argv[0]);
        return argc == 2 && strcmp(argv[1], "-h") == 0 ? 0 : 2;
    }

    int fd = Connect(argv[1], argv[2]);
    if (fd < 0) {
        perror("connect");
        return 1;
    }
    int result = Observe(fd);
    if (result) fputs("Наблюдатель: связь потеряна\n", stderr);
    close(fd);
    return result;
}
