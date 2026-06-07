#include "common.h"
#include <stdarg.h>
#include <libssh2.h>

/* Forward declaration - access internal session for channel write */
extern LIBSSH2_SESSION *ssh_get_session_handle(SSHSession *s);

/**
 * Return a human-readable string for a CloneResult code.
 */
const char *clone_result_str(CloneResult r)
{
    switch (r) {
    case CLONE_OK:              return "Clone completed successfully";
    case CLONE_ERR_PING_SRC:   return "Source radio is not reachable (ping failed)";
    case CLONE_ERR_PING_DST:   return "Destination radio is not reachable (ping failed)";
    case CLONE_ERR_SSH_SRC:    return "SSH connection to source failed";
    case CLONE_ERR_SSH_DST:    return "SSH connection to destination failed";
    case CLONE_ERR_READ_CFG:   return "Failed to read config from source";
    case CLONE_ERR_WRITE_CFG:  return "Failed to write config to destination";
    case CLONE_ERR_PERSIST:    return "Failed to persist config on destination (cfgmtd -w)";
    case CLONE_ERR_REBOOT:     return "Failed to reboot destination";
    case CLONE_ERR_AC2_CONNECT: return "Failed to connect to AirControl2";
    case CLONE_ERR_AC2_NO_DEVICE: return "Device not found in AirControl2";
    case CLONE_ERR_AC2_NO_BACKUP: return "No config backup in AirControl2";
    case CLONE_ERR_CANCELLED:  return "Operation cancelled by user";
    default:                   return "Unknown error";
    }
}

static void log_msg(LogCallback cb, void *ud, const char *fmt, ...)
{
    char buf[MAX_LOG_LEN];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    if (cb) cb(buf, ud);
}

/**
 * Write config data to a remote file via SSH channel stdin.
 * Opens 'cat > /tmp/system.cfg.new' and pipes the config directly,
 * avoiding any shell escaping issues.
 * Then moves it into place as /tmp/system.cfg.
 */
static CloneResult write_config_via_channel(SSHSession *s, const char *config,
                                            LogCallback log_cb, void *userdata)
{
    LIBSSH2_SESSION *session = ssh_get_session_handle(s);
    LIBSSH2_CHANNEL *channel;
    char errbuf[512];
    int exit_status;

    if (!session) {
        log_msg(log_cb, userdata, "  FAILED - No SSH session handle");
        return CLONE_ERR_WRITE_CFG;
    }

    /* Open channel and run cat to write to temp file */
    channel = libssh2_channel_open_session(session);
    if (!channel) {
        log_msg(log_cb, userdata, "  FAILED - Could not open SSH channel for write");
        return CLONE_ERR_WRITE_CFG;
    }

    if (libssh2_channel_exec(channel, "cat > /tmp/system.cfg.new") != 0) {
        log_msg(log_cb, userdata, "  FAILED - Could not exec cat command");
        libssh2_channel_free(channel);
        return CLONE_ERR_WRITE_CFG;
    }

    /* Write config data to channel stdin */
    size_t config_len = strlen(config);
    size_t written = 0;

    while (written < config_len) {
        ssize_t nwritten = libssh2_channel_write(channel, config + written, config_len - written);
        if (nwritten > 0) {
            written += nwritten;
        } else if (nwritten == LIBSSH2_ERROR_EAGAIN) {
            Sleep(10);
            continue;
        } else {
            log_msg(log_cb, userdata, "  FAILED - Channel write error at byte %d/%d",
                    (int)written, (int)config_len);
            libssh2_channel_free(channel);
            return CLONE_ERR_WRITE_CFG;
        }
    }

    /* Close stdin (send EOF) */
    libssh2_channel_send_eof(channel);
    libssh2_channel_wait_eof(channel);
    libssh2_channel_wait_closed(channel);
    exit_status = libssh2_channel_get_exit_status(channel);
    libssh2_channel_free(channel);

    if (exit_status != 0) {
        log_msg(log_cb, userdata, "  FAILED - cat exited with status %d", exit_status);
        return CLONE_ERR_WRITE_CFG;
    }

    log_msg(log_cb, userdata, "  OK - Written %d bytes to /tmp/system.cfg.new", (int)config_len);

    /* Move into place */
    char *r = ssh_exec(s, "mv /tmp/system.cfg.new /tmp/system.cfg && echo WRITE_OK",
                       &exit_status, errbuf, sizeof(errbuf));
    if (!r || !strstr(r, "WRITE_OK")) {
        log_msg(log_cb, userdata, "  FAILED - Could not move config into place");
        free(r);
        return CLONE_ERR_WRITE_CFG;
    }
    free(r);
    log_msg(log_cb, userdata, "  OK - Config installed as /tmp/system.cfg");

    return CLONE_OK;
}

/**
 * Main clone operation: source -> destination via SSH.
 *
 * Steps:
 * 1. Ping source
 * 2. Ping destination
 * 3. SSH into source, read /tmp/system.cfg
 * 4. SSH into destination, backup existing config
 * 5. Write source config to destination via channel
 * 6. Persist config (cfgmtd -w -f /tmp/system.cfg)
 * 7. Reboot destination, disconnect source
 */
CloneResult clone_config(const CloneParams *params, LogCallback log_cb, void *userdata)
{
    char errbuf[512];
    SSHSession *src_session = NULL;
    SSHSession *dst_session = NULL;
    char *src_config = NULL;
    CloneResult result = CLONE_OK;
    int exit_status;

    /* Step 1: Ping source */
    log_msg(log_cb, userdata, "[1/7] Pinging source %s...", params->src_ip);
    if (!ping_host(params->src_ip, 3000)) {
        log_msg(log_cb, userdata, "  FAILED - Source %s is not reachable", params->src_ip);
        return CLONE_ERR_PING_SRC;
    }
    log_msg(log_cb, userdata, "  OK - Source is alive");

    /* Step 2: Ping destination */
    log_msg(log_cb, userdata, "[2/7] Pinging destination %s...", params->dst_ip);
    if (!ping_host(params->dst_ip, 3000)) {
        log_msg(log_cb, userdata, "  FAILED - Destination %s is not reachable", params->dst_ip);
        return CLONE_ERR_PING_DST;
    }
    log_msg(log_cb, userdata, "  OK - Destination is alive");

    /* Step 3: SSH into source and read config */
    log_msg(log_cb, userdata, "[3/7] Connecting to source %s:%d via SSH...",
            params->src_ip, params->src_port);
    src_session = ssh_connect(params->src_ip, params->src_port,
                              params->src_user, params->src_pass, errbuf, sizeof(errbuf));
    if (!src_session) {
        log_msg(log_cb, userdata, "  FAILED - %s", errbuf);
        return CLONE_ERR_SSH_SRC;
    }
    log_msg(log_cb, userdata, "  OK - Connected to source");

    log_msg(log_cb, userdata, "  Reading /tmp/system.cfg from source...");
    src_config = ssh_exec(src_session, "cat /tmp/system.cfg", &exit_status, errbuf, sizeof(errbuf));
    if (!src_config || exit_status != 0 || strlen(src_config) < 50) {
        log_msg(log_cb, userdata, "  FAILED - %s (exit=%d, len=%d)",
                errbuf[0] ? errbuf : "empty config", exit_status,
                src_config ? (int)strlen(src_config) : 0);
        ssh_disconnect(src_session);
        free(src_config);
        return CLONE_ERR_READ_CFG;
    }
    log_msg(log_cb, userdata, "  OK - Read %d bytes of config", (int)strlen(src_config));

    /* Step 4: SSH into destination */
    log_msg(log_cb, userdata, "[4/7] Connecting to destination %s:%d via SSH...",
            params->dst_ip, params->dst_port);
    dst_session = ssh_connect(params->dst_ip, params->dst_port,
                              params->dst_user, params->dst_pass, errbuf, sizeof(errbuf));
    if (!dst_session) {
        log_msg(log_cb, userdata, "  FAILED - %s", errbuf);
        ssh_disconnect(src_session);
        free(src_config);
        return CLONE_ERR_SSH_DST;
    }
    log_msg(log_cb, userdata, "  OK - Connected to destination");

    /* Step 5: Backup existing config on destination and write new config */
    log_msg(log_cb, userdata, "[5/7] Backing up destination config...");
    {
        char *r = ssh_exec(dst_session,
            "cp /tmp/system.cfg /tmp/system.cfg.pre_clone && echo BACKUP_OK",
            &exit_status, errbuf, sizeof(errbuf));
        if (r && strstr(r, "BACKUP_OK")) {
            log_msg(log_cb, userdata, "  OK - Backup saved as /tmp/system.cfg.pre_clone");
        } else {
            log_msg(log_cb, userdata, "  WARNING - Could not backup (new device?), continuing...");
        }
        free(r);
    }

    log_msg(log_cb, userdata, "  Writing source config to destination...");
    result = write_config_via_channel(dst_session, src_config, log_cb, userdata);
    if (result != CLONE_OK)
        goto cleanup;

    /* Step 6: Persist config to flash */
    log_msg(log_cb, userdata, "[6/7] Persisting config to flash (cfgmtd -w)...");
    {
        char *r = ssh_exec(dst_session,
            "cfgmtd -w -f /tmp/system.cfg && echo PERSIST_OK",
            &exit_status, errbuf, sizeof(errbuf));
        if (!r || !strstr(r, "PERSIST_OK")) {
            log_msg(log_cb, userdata, "  FAILED - cfgmtd write failed: %s",
                    r ? r : errbuf);
            free(r);
            result = CLONE_ERR_PERSIST;
            goto cleanup;
        }
        free(r);
        log_msg(log_cb, userdata, "  OK - Config persisted to flash");
    }

    /* Step 7: Reboot destination */
    log_msg(log_cb, userdata, "[7/7] Rebooting destination...");
    {
        char *r = ssh_exec(dst_session, "reboot &", &exit_status, errbuf, sizeof(errbuf));
        free(r);
        log_msg(log_cb, userdata, "  OK - Reboot command sent");
    }

cleanup:
    log_msg(log_cb, userdata, "Disconnecting from source...");
    ssh_disconnect(src_session);
    log_msg(log_cb, userdata, "Disconnecting from destination...");
    ssh_disconnect(dst_session);
    free(src_config);

    if (result == CLONE_OK) {
        log_msg(log_cb, userdata, "=== Clone completed successfully ===");
    }

    return result;
}

/**
 * Clone using AirControl2 backup as source (fallback when source is offline).
 * Retrieves the last known config from AC2, then pushes it to the destination.
 */
CloneResult clone_from_ac2(const CloneParams *params, LogCallback log_cb, void *userdata)
{
    char errbuf[512];
    SSHSession *dst_session = NULL;
    char *src_config = NULL;
    CloneResult result = CLONE_OK;
    int exit_status;

    /* Step 1: Connect to AirControl2 */
    log_msg(log_cb, userdata, "[1/5] Connecting to AirControl2 at %s://%s:%d...",
            params->ac2_proto, params->ac2_host, params->ac2_port);

    if (!ac2_login(params->ac2_host, params->ac2_port, params->ac2_proto,
                   params->ac2_user, params->ac2_pass, errbuf, sizeof(errbuf))) {
        log_msg(log_cb, userdata, "  FAILED - %s", errbuf);
        return CLONE_ERR_AC2_CONNECT;
    }
    log_msg(log_cb, userdata, "  OK - Connected to AirControl2");

    /* Step 2: Get config for source IP */
    log_msg(log_cb, userdata, "[2/5] Retrieving backup config for %s from AirControl2...",
            params->src_ip);
    src_config = ac2_get_device_config(params->src_ip, errbuf, sizeof(errbuf));
    ac2_logout();

    if (!src_config) {
        log_msg(log_cb, userdata, "  FAILED - %s", errbuf);
        return CLONE_ERR_AC2_NO_BACKUP;
    }
    log_msg(log_cb, userdata, "  OK - Retrieved %d bytes of config", (int)strlen(src_config));

    /* Step 3: Ping destination */
    log_msg(log_cb, userdata, "[3/5] Pinging destination %s...", params->dst_ip);
    if (!ping_host(params->dst_ip, 3000)) {
        log_msg(log_cb, userdata, "  FAILED - Destination is not reachable");
        free(src_config);
        return CLONE_ERR_PING_DST;
    }
    log_msg(log_cb, userdata, "  OK - Destination is alive");

    /* Step 4: SSH into destination and write config */
    log_msg(log_cb, userdata, "[4/5] Connecting to destination %s:%d via SSH...",
            params->dst_ip, params->dst_port);
    dst_session = ssh_connect(params->dst_ip, params->dst_port,
                              params->dst_user, params->dst_pass, errbuf, sizeof(errbuf));
    if (!dst_session) {
        log_msg(log_cb, userdata, "  FAILED - %s", errbuf);
        free(src_config);
        return CLONE_ERR_SSH_DST;
    }
    log_msg(log_cb, userdata, "  OK - Connected to destination");

    /* Backup existing config */
    {
        char *r = ssh_exec(dst_session, "cp /tmp/system.cfg /tmp/system.cfg.pre_clone",
                           &exit_status, errbuf, sizeof(errbuf));
        free(r);
    }

    /* Write config via channel (safe binary transfer) */
    log_msg(log_cb, userdata, "  Writing config to destination...");
    result = write_config_via_channel(dst_session, src_config, log_cb, userdata);
    if (result != CLONE_OK)
        goto cleanup;

    /* Step 5: Persist and reboot */
    log_msg(log_cb, userdata, "[5/5] Persisting and rebooting destination...");
    {
        char *r = ssh_exec(dst_session,
            "cfgmtd -w -f /tmp/system.cfg && echo PERSIST_OK",
            &exit_status, errbuf, sizeof(errbuf));
        if (!r || !strstr(r, "PERSIST_OK")) {
            log_msg(log_cb, userdata, "  FAILED - cfgmtd write failed");
            free(r);
            result = CLONE_ERR_PERSIST;
            goto cleanup;
        }
        free(r);

        r = ssh_exec(dst_session, "reboot &", &exit_status, errbuf, sizeof(errbuf));
        free(r);
        log_msg(log_cb, userdata, "  OK - Config persisted and reboot initiated");
    }

cleanup:
    ssh_disconnect(dst_session);
    free(src_config);

    if (result == CLONE_OK) {
        log_msg(log_cb, userdata, "=== Clone from AirControl2 backup completed ===");
    }

    return result;
}

/**
 * Clone from an in-memory config buffer (loaded from file).
 * Skips source ping/SSH entirely — just pushes config_data to the destination.
 */
CloneResult clone_from_buffer(const CloneParams *params, const char *config_data,
                              LogCallback log_cb, void *userdata)
{
    char errbuf[512];
    SSHSession *dst_session = NULL;
    CloneResult result = CLONE_OK;
    int exit_status;

    if (!config_data || strlen(config_data) < 50) {
        log_msg(log_cb, userdata, "FAILED - Loaded config is empty or too short");
        return CLONE_ERR_READ_CFG;
    }

    log_msg(log_cb, userdata, "[1/4] Using config from file (%d bytes)", (int)strlen(config_data));

    /* Step 2: Ping destination */
    log_msg(log_cb, userdata, "[2/4] Pinging destination %s...", params->dst_ip);
    if (!ping_host(params->dst_ip, 3000)) {
        log_msg(log_cb, userdata, "  FAILED - Destination %s is not reachable", params->dst_ip);
        return CLONE_ERR_PING_DST;
    }
    log_msg(log_cb, userdata, "  OK - Destination is alive");

    /* Step 3: SSH into destination */
    log_msg(log_cb, userdata, "[3/4] Connecting to destination %s:%d via SSH...",
            params->dst_ip, params->dst_port);
    dst_session = ssh_connect(params->dst_ip, params->dst_port,
                              params->dst_user, params->dst_pass, errbuf, sizeof(errbuf));
    if (!dst_session) {
        log_msg(log_cb, userdata, "  FAILED - %s", errbuf);
        return CLONE_ERR_SSH_DST;
    }
    log_msg(log_cb, userdata, "  OK - Connected to destination");

    /* Backup existing config */
    {
        char *r = ssh_exec(dst_session,
            "cp /tmp/system.cfg /tmp/system.cfg.pre_clone && echo BACKUP_OK",
            &exit_status, errbuf, sizeof(errbuf));
        if (r && strstr(r, "BACKUP_OK")) {
            log_msg(log_cb, userdata, "  OK - Backup saved as /tmp/system.cfg.pre_clone");
        } else {
            log_msg(log_cb, userdata, "  WARNING - Could not backup (new device?), continuing...");
        }
        free(r);
    }

    /* Write config */
    log_msg(log_cb, userdata, "  Writing file config to destination...");
    result = write_config_via_channel(dst_session, config_data, log_cb, userdata);
    if (result != CLONE_OK)
        goto cleanup;

    /* Step 4: Persist and reboot */
    log_msg(log_cb, userdata, "[4/4] Persisting config and rebooting destination...");
    {
        char *r = ssh_exec(dst_session,
            "cfgmtd -w -f /tmp/system.cfg && echo PERSIST_OK",
            &exit_status, errbuf, sizeof(errbuf));
        if (!r || !strstr(r, "PERSIST_OK")) {
            log_msg(log_cb, userdata, "  FAILED - cfgmtd write failed: %s",
                    r ? r : errbuf);
            free(r);
            result = CLONE_ERR_PERSIST;
            goto cleanup;
        }
        free(r);

        r = ssh_exec(dst_session, "reboot &", &exit_status, errbuf, sizeof(errbuf));
        free(r);
        log_msg(log_cb, userdata, "  OK - Config persisted and reboot initiated");
    }

cleanup:
    ssh_disconnect(dst_session);

    if (result == CLONE_OK) {
        log_msg(log_cb, userdata, "=== Clone from file completed successfully ===");
    }

    return result;
}
