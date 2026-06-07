#ifndef COMMON_H
#define COMMON_H

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#include <icmpapi.h>
#include <wincrypt.h>
#include <shlobj.h>
#include <commctrl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <stdbool.h>

/* Max buffer sizes */
#define MAX_IP_LEN        64
#define MAX_USER_LEN      128
#define MAX_PASS_LEN      256
#define MAX_PORT_LEN      8
#define MAX_URL_LEN       512
#define MAX_CONFIG_SIZE   (256 * 1024)  /* 256KB for system.cfg */
#define MAX_LOG_LEN       4096

/* Default AirOS settings */
#define DEFAULT_AIROS_USER  "ubnt"
#define DEFAULT_AIROS_PASS  "ubnt"
#define DEFAULT_AIROS_PORT  22
#define DEFAULT_AC2_PORT    9082
#define DEFAULT_AC2_PROTO   "https"

/* Credential storage struct */
typedef struct {
    char airos_user[MAX_USER_LEN];
    char airos_pass[MAX_PASS_LEN];
    int  airos_port;
    char ac2_host[MAX_IP_LEN];
    char ac2_user[MAX_USER_LEN];
    char ac2_pass[MAX_PASS_LEN];
    int  ac2_port;
    char ac2_proto[8];  /* "http" or "https" */
} StoredCredentials;

/* Clone parameters (passed around between modules) */
typedef struct {
    char src_ip[MAX_IP_LEN];
    char dst_ip[MAX_IP_LEN];
    /* Source SSH credentials */
    char src_user[MAX_USER_LEN];
    char src_pass[MAX_PASS_LEN];
    int  src_port;
    /* Destination SSH credentials */
    char dst_user[MAX_USER_LEN];
    char dst_pass[MAX_PASS_LEN];
    int  dst_port;
    /* AirControl2 fallback */
    char ac2_host[MAX_IP_LEN];
    char ac2_user[MAX_USER_LEN];
    char ac2_pass[MAX_PASS_LEN];
    int  ac2_port;
    char ac2_proto[8];
} CloneParams;

/* Result/status codes */
typedef enum {
    CLONE_OK = 0,
    CLONE_ERR_PING_SRC,
    CLONE_ERR_PING_DST,
    CLONE_ERR_SSH_SRC,
    CLONE_ERR_SSH_DST,
    CLONE_ERR_READ_CFG,
    CLONE_ERR_WRITE_CFG,
    CLONE_ERR_PERSIST,
    CLONE_ERR_REBOOT,
    CLONE_ERR_AC2_CONNECT,
    CLONE_ERR_AC2_NO_DEVICE,
    CLONE_ERR_AC2_NO_BACKUP,
    CLONE_ERR_CANCELLED
} CloneResult;

/* Callback for GUI log updates */
typedef void (*LogCallback)(const char *msg, void *userdata);

/* ─── Module declarations ─────────────────────────────────────── */

/* ping_check.c */
bool ping_host(const char *ip, int timeout_ms);

/* credentials.c */
bool creds_save(const StoredCredentials *creds);
bool creds_load(StoredCredentials *creds);
bool creds_get_path(char *buf, size_t bufsize);

/* ssh_ops.c */
typedef struct SSHSession SSHSession;
SSHSession *ssh_connect(const char *host, int port, const char *user, const char *pass, char *errbuf, size_t errlen);
char *ssh_exec(SSHSession *session, const char *command, int *exit_status, char *errbuf, size_t errlen);
void ssh_disconnect(SSHSession *session);

/* aircontrol2.c */
bool ac2_login(const char *host, int port, const char *proto, const char *user, const char *pass, char *errbuf, size_t errlen);
char *ac2_get_device_config(const char *ip, char *errbuf, size_t errlen);
void ac2_logout(void);

/* clone_logic.c */
CloneResult clone_config(const CloneParams *params, LogCallback log_cb, void *userdata);
CloneResult clone_from_ac2(const CloneParams *params, LogCallback log_cb, void *userdata);
CloneResult clone_from_buffer(const CloneParams *params, const char *config_data, LogCallback log_cb, void *userdata);
const char *clone_result_str(CloneResult r);

/* gui.c */
int gui_run(HINSTANCE hInstance);

#endif /* COMMON_H */
