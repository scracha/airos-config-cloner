#include "common.h"
#include <libssh2.h>

struct SSHSession {
    SOCKET sock;
    LIBSSH2_SESSION *session;
    char host[MAX_IP_LEN];
    int port;
};

static bool wsa_initialized = false;

static void ensure_wsa(void)
{
    if (!wsa_initialized) {
        WSADATA wsaData;
        WSAStartup(MAKEWORD(2, 2), &wsaData);
        wsa_initialized = true;
    }
}

/**
 * Connect to an AirOS device via SSH.
 * Configures legacy algorithms required by AirOS firmware.
 */
SSHSession *ssh_connect(const char *host, int port, const char *user, const char *pass,
                        char *errbuf, size_t errlen)
{
    SSHSession *s = NULL;
    SOCKET sock = INVALID_SOCKET;
    LIBSSH2_SESSION *session = NULL;
    int rc;

    ensure_wsa();

    if (port <= 0) port = DEFAULT_AIROS_PORT;
    if (!user || !*user) user = DEFAULT_AIROS_USER;
    if (!pass || !*pass) pass = DEFAULT_AIROS_PASS;

    /* Resolve host */
    struct addrinfo hints = {0}, *result = NULL;
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    char port_str[8];
    snprintf(port_str, sizeof(port_str), "%d", port);

    if (getaddrinfo(host, port_str, &hints, &result) != 0 || !result) {
        snprintf(errbuf, errlen, "Cannot resolve host: %s", host);
        return NULL;
    }

    /* Create socket and connect */
    sock = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (sock == INVALID_SOCKET) {
        snprintf(errbuf, errlen, "Socket creation failed");
        freeaddrinfo(result);
        return NULL;
    }

    /* Set connect timeout (15 seconds) */
    DWORD timeout = 15000;
    setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, (const char *)&timeout, sizeof(timeout));
    setsockopt(sock, SOL_SOCKET, SO_SNDTIMEO, (const char *)&timeout, sizeof(timeout));

    if (connect(sock, result->ai_addr, (int)result->ai_addrlen) != 0) {
        snprintf(errbuf, errlen, "Connection to %s:%d failed", host, port);
        closesocket(sock);
        freeaddrinfo(result);
        return NULL;
    }
    freeaddrinfo(result);

    /* Init libssh2 session */
    rc = libssh2_init(0);
    if (rc) {
        snprintf(errbuf, errlen, "libssh2_init failed: %d", rc);
        closesocket(sock);
        return NULL;
    }

    session = libssh2_session_init();
    if (!session) {
        snprintf(errbuf, errlen, "libssh2_session_init failed");
        closesocket(sock);
        return NULL;
    }

    /* Set preferred algorithms for AirOS compatibility */
    libssh2_session_method_pref(session, LIBSSH2_METHOD_KEX,
        "diffie-hellman-group14-sha1,diffie-hellman-group1-sha1,"
        "diffie-hellman-group14-sha256,diffie-hellman-group-exchange-sha256");
    libssh2_session_method_pref(session, LIBSSH2_METHOD_HOSTKEY,
        "ssh-rsa,ssh-dss,ecdsa-sha2-nistp256");
    libssh2_session_method_pref(session, LIBSSH2_METHOD_CRYPT_CS,
        "aes128-cbc,aes256-cbc,aes128-ctr,aes256-ctr,3des-cbc");
    libssh2_session_method_pref(session, LIBSSH2_METHOD_CRYPT_SC,
        "aes128-cbc,aes256-cbc,aes128-ctr,aes256-ctr,3des-cbc");

    /* Set timeout on the session (30 seconds) */
    libssh2_session_set_timeout(session, 30000);

    /* Perform SSH handshake */
    rc = libssh2_session_handshake(session, (libssh2_socket_t)sock);
    if (rc) {
        char *msg = NULL;
        libssh2_session_last_error(session, &msg, NULL, 0);
        snprintf(errbuf, errlen, "SSH handshake failed: %s", msg ? msg : "unknown");
        libssh2_session_free(session);
        closesocket(sock);
        return NULL;
    }

    /* Authenticate */
    rc = libssh2_userauth_password(session, user, pass);
    if (rc) {
        char *msg = NULL;
        libssh2_session_last_error(session, &msg, NULL, 0);
        snprintf(errbuf, errlen, "Authentication failed for %s@%s: %s", user, host, msg ? msg : "bad password");
        libssh2_session_disconnect(session, "Auth failed");
        libssh2_session_free(session);
        closesocket(sock);
        return NULL;
    }

    /* Allocate and return session */
    s = (SSHSession *)calloc(1, sizeof(SSHSession));
    s->sock = sock;
    s->session = session;
    strncpy_s(s->host, sizeof(s->host), host, _TRUNCATE);
    s->port = port;

    return s;
}

/**
 * Execute a command over SSH and return the output.
 * Caller must free() the returned string.
 */
char *ssh_exec(SSHSession *s, const char *command, int *exit_status, char *errbuf, size_t errlen)
{
    LIBSSH2_CHANNEL *channel;
    char *output = NULL;
    size_t output_len = 0;
    size_t output_cap = 4096;
    int rc;

    if (!s || !s->session) {
        snprintf(errbuf, errlen, "No active session");
        return NULL;
    }

    channel = libssh2_channel_open_session(s->session);
    if (!channel) {
        char *msg = NULL;
        libssh2_session_last_error(s->session, &msg, NULL, 0);
        snprintf(errbuf, errlen, "Channel open failed: %s", msg ? msg : "unknown");
        return NULL;
    }

    rc = libssh2_channel_exec(channel, command);
    if (rc) {
        snprintf(errbuf, errlen, "Command exec failed: %d", rc);
        libssh2_channel_free(channel);
        return NULL;
    }

    /* Read stdout */
    output = (char *)malloc(output_cap);
    if (!output) {
        snprintf(errbuf, errlen, "Memory allocation failed");
        libssh2_channel_free(channel);
        return NULL;
    }

    while (1) {
        char buf[4096];
        ssize_t nread = libssh2_channel_read(channel, buf, sizeof(buf));
        if (nread > 0) {
            if (output_len + nread + 1 > output_cap) {
                output_cap = output_cap * 2 + nread;
                char *tmp = (char *)realloc(output, output_cap);
                if (!tmp) {
                    free(output);
                    snprintf(errbuf, errlen, "Memory realloc failed");
                    libssh2_channel_free(channel);
                    return NULL;
                }
                output = tmp;
            }
            memcpy(output + output_len, buf, nread);
            output_len += nread;
        } else if (nread == 0) {
            break;
        } else if (nread == LIBSSH2_ERROR_EAGAIN) {
            Sleep(10);
            continue;
        } else {
            break;  /* error or EOF */
        }
    }
    output[output_len] = '\0';

    /* Get exit status */
    libssh2_channel_wait_eof(channel);
    libssh2_channel_wait_closed(channel);
    if (exit_status)
        *exit_status = libssh2_channel_get_exit_status(channel);

    libssh2_channel_free(channel);
    return output;
}

/**
 * Get the underlying libssh2 session handle (used by clone_logic for channel writes).
 */
LIBSSH2_SESSION *ssh_get_session_handle(SSHSession *s)
{
    if (!s) return NULL;
    return s->session;
}

/**
 * Disconnect and free SSH session.
 */
void ssh_disconnect(SSHSession *s)
{
    if (!s) return;

    if (s->session) {
        libssh2_session_disconnect(s->session, "Normal disconnect");
        libssh2_session_free(s->session);
    }
    if (s->sock != INVALID_SOCKET)
        closesocket(s->sock);

    free(s);
}
