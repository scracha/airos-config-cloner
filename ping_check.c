#include "common.h"

/**
 * Ping a host using Windows ICMP API.
 * Returns true if at least one reply is received within timeout_ms.
 */
bool ping_host(const char *ip, int timeout_ms)
{
    HANDLE hIcmp;
    struct in_addr dest;
    DWORD ret;
    char reply_buf[sizeof(ICMP_ECHO_REPLY) + 32];
    
    if (timeout_ms <= 0) timeout_ms = 3000;

    if (inet_pton(AF_INET, ip, &dest) != 1) {
        /* Not a valid IP literal - try resolving as hostname */
        struct addrinfo hints = {0}, *result = NULL;
        hints.ai_family = AF_INET;
        if (getaddrinfo(ip, NULL, &hints, &result) != 0 || !result)
            return false;
        dest = ((struct sockaddr_in *)result->ai_addr)->sin_addr;
        freeaddrinfo(result);
    }

    hIcmp = IcmpCreateFile();
    if (hIcmp == INVALID_HANDLE_VALUE)
        return false;

    ret = IcmpSendEcho(hIcmp, dest.s_addr, "ping", 4,
                       NULL, reply_buf, sizeof(reply_buf), timeout_ms);

    IcmpCloseHandle(hIcmp);

    if (ret > 0) {
        PICMP_ECHO_REPLY pReply = (PICMP_ECHO_REPLY)reply_buf;
        return (pReply->Status == IP_SUCCESS);
    }

    return false;
}
