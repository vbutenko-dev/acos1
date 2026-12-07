#ifndef HW5_NET_H
#define HW5_NET_H

#include <stddef.h>
#include <stdint.h>

enum {
    MAX_PHILOSOPHERS = 64,
    MAX_TIME_MS = 86400000,
    PACKET_SIZE = 6,
    RETRY_MS = 200,
    PEER_TIMEOUT_MS = 5000,
    HEARTBEAT_MS = 1000,
};

enum {
    JOIN = 'J', HUNGRY = 'H', RELEASE = 'R',
    WAIT = 'W', THINK = 'T', EAT = 'E', FINISH = 'F',
    SUBSCRIBE = 'O', ACK = 'A', STOP = 'X',
};

typedef struct {
    unsigned char command, id;
    uint32_t seq;
} Message;

void Encode(unsigned char bytes[PACKET_SIZE], Message message);
Message Decode(const unsigned char bytes[PACKET_SIZE]);
int Number(const char *text, uint64_t max, uint64_t *value);
int BindSocket(const char *ip, const char *port);
int Connect(const char *ip, const char *port);
int ReceiveUntil(int fd, void *bytes, size_t capacity, long long deadline);
long long NowMs(void);

#endif
