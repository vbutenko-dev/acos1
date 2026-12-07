#include "net.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

// Передаём поля по байтам: у структуры могут быть байты выравнивания.
void Encode(unsigned char bytes[PACKET_SIZE], Message message) {
    bytes[0] = message.command;
    bytes[1] = message.id;
    uint32_t number = htonl(message.seq);
    memcpy(bytes + 2, &number, sizeof(number));
}

Message Decode(const unsigned char bytes[PACKET_SIZE]) {
    uint32_t number;
    memcpy(&number, bytes + 2, sizeof(number));
    return (Message){bytes[0], bytes[1], ntohl(number)};
}

int Number(const char *text, uint64_t max, uint64_t *value) {
    if (*text < '0' || *text > '9') return 0;
    char *end;
    errno = 0;
    unsigned long long result = strtoull(text, &end, 10);
    if (errno || *end || result > max) return 0;
    *value = result;
    return 1;
}

static int OpenSocket(const char *ip, const char *port, struct sockaddr_in *address) {
    uint64_t number;
    struct in_addr host;
    if (!Number(port, 65535, &number) || number == 0 || inet_pton(AF_INET, ip, &host) != 1) {
        errno = EINVAL;
        return -1;
    }
    *address = (struct sockaddr_in){
        .sin_family = AF_INET,
        .sin_port = htons((uint16_t)number),
        .sin_addr = host,
    };
    return socket(AF_INET, SOCK_DGRAM, 0);
}

static int CloseOnError(int fd) {
    int saved = errno;
    close(fd);
    errno = saved;
    return -1;
}

int BindSocket(const char *ip, const char *port) {
    struct sockaddr_in address;
    int fd = OpenSocket(ip, port, &address);
    if (fd < 0) return -1;
    if (bind(fd, (struct sockaddr *)&address, sizeof(address)) != 0 ||
        fcntl(fd, F_SETFL, O_NONBLOCK) == -1) return CloseOnError(fd);
    return fd;
}

int Connect(const char *ip, const char *port) {
    struct sockaddr_in address;
    int fd = OpenSocket(ip, port, &address);
    if (fd < 0) return -1;
    if (connect(fd, (struct sockaddr *)&address, sizeof(address)) != 0) return CloseOnError(fd);
    return fd;
}

long long NowMs(void) {
    struct timespec time;
    clock_gettime(CLOCK_MONOTONIC, &time);
    return (long long)time.tv_sec * 1000 + time.tv_nsec / 1000000;
}

// 0 — истёк срок, -1 — ошибка. Пустая датаграмма пропускается.
int ReceiveUntil(int fd, void *bytes, size_t capacity, long long deadline) {
    struct pollfd socket = {.fd = fd, .events = POLLIN};
    for (;;) {
        long long remaining = deadline - NowMs();
        if (remaining <= 0) return 0;
        int ready = poll(&socket, 1, (int)remaining);
        if (ready < 0 && errno == EINTR) continue;
        if (ready <= 0) return ready;
        if (NowMs() >= deadline) return 0;
        ssize_t size = recv(fd, bytes, capacity, 0);
        if (size == 0 || (size < 0 && errno == EINTR)) continue;
        return (int)size;
    }
}
