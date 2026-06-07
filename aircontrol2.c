#include "common.h"
#include <curl/curl.h>

/* Module-level state for AC2 session */
static CURL *g_curl = NULL;
static char g_cookie_file[MAX_PATH] = {0};
static char g_csrf_token[256] = {0};
static char g_base_url[MAX_URL_LEN] = {0};

/* Buffer for curl response */
typedef struct {
    char *data;
    size_t size;
    size_t capacity;
} CurlBuffer;

static size_t curl_write_cb(char *ptr, size_t size, size_t nmemb, void *userdata)
{
    CurlBuffer *buf = (CurlBuffer *)userdata;
    size_t total = size * nmemb;

    if (buf->size + total + 1 > buf->capacity) {
        buf->capacity = (buf->capacity + total) * 2;
        char *tmp = (char *)realloc(buf->data, buf->capacity);
        if (!tmp) return 0;
        buf->data = tmp;
    }

    memcpy(buf->data + buf->size, ptr, total);
    buf->size += total;
    buf->data[buf->size] = '\0';
    return total;
}

static CurlBuffer *curlbuf_new(void)
{
    CurlBuffer *b = (CurlBuffer *)calloc(1, sizeof(CurlBuffer));
    b->capacity = 4096;
    b->data = (char *)calloc(1, b->capacity);
    return b;
}

static void curlbuf_free(CurlBuffer *b)
{
    if (b) {
        free(b->data);
        free(b);
    }
}

/**
 * Extract a JSON string value by key (simple parser, no dependency on json lib).
 * Returns malloc'd string or NULL.
 */
static char *json_extract_string(const char *json, const char *key)
{
    char search[256];
    snprintf(search, sizeof(search), "\"%s\"", key);

    const char *p = strstr(json, search);
    if (!p) return NULL;

    p += strlen(search);
    /* Skip whitespace and colon */
    while (*p == ' ' || *p == '\t' || *p == ':') p++;
    if (*p != '"') return NULL;
    p++;  /* skip opening quote */

    const char *end = strchr(p, '"');
    if (!end) return NULL;

    size_t len = end - p;
    char *result = (char *)malloc(len + 1);
    memcpy(result, p, len);
    result[len] = '\0';
    return result;
}

/**
 * Login to AirControl2 REST API.
 * POST /api/v1/login with JSON body.
 */
bool ac2_login(const char *host, int port, const char *proto, const char *user, const char *pass,
               char *errbuf, size_t errlen)
{
    CURLcode res;
    long http_code;
    CurlBuffer *resp;
    char url[MAX_URL_LEN];
    char postdata[512];
    struct curl_slist *headers = NULL;

    /* Cleanup any previous session */
    ac2_logout();

    if (!host || !*host) {
        snprintf(errbuf, errlen, "AirControl2 host not configured");
        return false;
    }
    if (port <= 0) port = DEFAULT_AC2_PORT;
    if (!proto || !*proto) proto = DEFAULT_AC2_PROTO;

    snprintf(g_base_url, sizeof(g_base_url), "%s://%s:%d/api/v1", proto, host, port);

    /* Generate temp cookie file */
    char temp_path[MAX_PATH];
    GetTempPathA(MAX_PATH, temp_path);
    snprintf(g_cookie_file, sizeof(g_cookie_file), "%sac2_cookies_%lu.txt", temp_path, GetCurrentProcessId());

    /* Init curl */
    g_curl = curl_easy_init();
    if (!g_curl) {
        snprintf(errbuf, errlen, "Failed to initialize HTTP client");
        return false;
    }

    /* Build login request */
    snprintf(url, sizeof(url), "%s/login", g_base_url);
    snprintf(postdata, sizeof(postdata),
             "{\"username\":\"%s\",\"password\":\"%s\"}", user, pass);

    resp = curlbuf_new();
    headers = curl_slist_append(headers, "Content-Type: application/json");

    curl_easy_setopt(g_curl, CURLOPT_URL, url);
    curl_easy_setopt(g_curl, CURLOPT_POSTFIELDS, postdata);
    curl_easy_setopt(g_curl, CURLOPT_HTTPHEADER, headers);
    curl_easy_setopt(g_curl, CURLOPT_WRITEFUNCTION, curl_write_cb);
    curl_easy_setopt(g_curl, CURLOPT_WRITEDATA, resp);
    curl_easy_setopt(g_curl, CURLOPT_COOKIEJAR, g_cookie_file);
    curl_easy_setopt(g_curl, CURLOPT_COOKIEFILE, g_cookie_file);
    curl_easy_setopt(g_curl, CURLOPT_SSL_VERIFYPEER, 0L);
    curl_easy_setopt(g_curl, CURLOPT_SSL_VERIFYHOST, 0L);
    curl_easy_setopt(g_curl, CURLOPT_TIMEOUT, 15L);
    curl_easy_setopt(g_curl, CURLOPT_CONNECTTIMEOUT, 10L);

    res = curl_easy_perform(g_curl);
    curl_slist_free_all(headers);

    if (res != CURLE_OK) {
        snprintf(errbuf, errlen, "AC2 connection failed: %s", curl_easy_strerror(res));
        curlbuf_free(resp);
        ac2_logout();
        return false;
    }

    curl_easy_getinfo(g_curl, CURLINFO_RESPONSE_CODE, &http_code);

    if (http_code != 200) {
        snprintf(errbuf, errlen, "AC2 login failed (HTTP %ld)", http_code);
        curlbuf_free(resp);
        ac2_logout();
        return false;
    }

    /* Extract CSRF token */
    char *token = json_extract_string(resp->data, "csrfToken");
    if (token) {
    strncpy_s(g_csrf_token, sizeof(g_csrf_token), token, _TRUNCATE);
        free(token);
    }

    curlbuf_free(resp);

    /* Reset curl for reuse (keep cookies) */
    curl_easy_reset(g_curl);
    curl_easy_setopt(g_curl, CURLOPT_COOKIEFILE, g_cookie_file);
    curl_easy_setopt(g_curl, CURLOPT_COOKIEJAR, g_cookie_file);
    curl_easy_setopt(g_curl, CURLOPT_SSL_VERIFYPEER, 0L);
    curl_easy_setopt(g_curl, CURLOPT_SSL_VERIFYHOST, 0L);
    curl_easy_setopt(g_curl, CURLOPT_TIMEOUT, 30L);

    return true;
}

/**
 * Get the last known config for a device by IP from AirControl2.
 *
 * Strategy:
 * 1. GET /devices to find device by IP (stored as long integer)
 * 2. GET /devices/{id}/config to retrieve stored configuration
 *
 * Returns malloc'd config string or NULL.
 */
char *ac2_get_device_config(const char *ip, char *errbuf, size_t errlen)
{
    char url[MAX_URL_LEN];
    CurlBuffer *resp;
    CURLcode res;
    long http_code;
    char *config = NULL;

    if (!g_curl) {
        snprintf(errbuf, errlen, "Not logged in to AirControl2");
        return NULL;
    }

    /* Step 1: Get all devices and find by IP */
    snprintf(url, sizeof(url), "%s/devices", g_base_url);

    resp = curlbuf_new();
    curl_easy_setopt(g_curl, CURLOPT_URL, url);
    curl_easy_setopt(g_curl, CURLOPT_HTTPGET, 1L);
    curl_easy_setopt(g_curl, CURLOPT_WRITEFUNCTION, curl_write_cb);
    curl_easy_setopt(g_curl, CURLOPT_WRITEDATA, resp);

    res = curl_easy_perform(g_curl);
    if (res != CURLE_OK) {
        snprintf(errbuf, errlen, "AC2 device list failed: %s", curl_easy_strerror(res));
        curlbuf_free(resp);
        return NULL;
    }

    curl_easy_getinfo(g_curl, CURLINFO_RESPONSE_CODE, &http_code);
    if (http_code != 200) {
        snprintf(errbuf, errlen, "AC2 device list HTTP %ld", http_code);
        curlbuf_free(resp);
        return NULL;
    }

    /* Convert target IP to long for matching */
    struct in_addr addr;
    if (inet_pton(AF_INET, ip, &addr) != 1) {
        snprintf(errbuf, errlen, "Invalid IP address: %s", ip);
        curlbuf_free(resp);
        return NULL;
    }
    unsigned long target_ip_long = ntohl(addr.s_addr);

    /* Simple search for the IP as long integer in JSON response.
     * AirControl2 stores IPs as signed 32-bit integers. We search for
     * the numeric value in the "ip" property field. */
    char ip_search[64];
    snprintf(ip_search, sizeof(ip_search), "\"ip\":%lu", target_ip_long);

    char *device_pos = strstr(resp->data, ip_search);
    if (!device_pos) {
        /* Also try with space after colon */
        snprintf(ip_search, sizeof(ip_search), "\"ip\": %lu", target_ip_long);
        device_pos = strstr(resp->data, ip_search);
    }

    if (!device_pos) {
        snprintf(errbuf, errlen, "Device with IP %s not found in AirControl2", ip);
        curlbuf_free(resp);
        return NULL;
    }

    /* Walk backwards to find "deviceId" or "id" for this device */
    char *device_id_str = NULL;
    char *p = device_pos;

    /* Search backward for "deviceId" */
    while (p > resp->data) {
        if (strncmp(p, "\"deviceId\"", 10) == 0 || strncmp(p, "\"id\"", 4) == 0) {
            /* Extract the number after the colon */
            char *colon = strchr(p, ':');
            if (colon) {
                colon++;
                while (*colon == ' ') colon++;
                /* Read digits */
                char id_buf[32] = {0};
                int i = 0;
                while (colon[i] >= '0' && colon[i] <= '9' && i < 30) {
                    id_buf[i] = colon[i];
                    i++;
                }
                if (i > 0) {
                    device_id_str = _strdup(id_buf);
                }
            }
            break;
        }
        p--;
    }

    curlbuf_free(resp);

    if (!device_id_str) {
        snprintf(errbuf, errlen, "Could not determine device ID for %s", ip);
        return NULL;
    }

    /* Step 2: Get device config backup
     * Try: GET /devices/{id}/config (common AC2 backup endpoint) */
    snprintf(url, sizeof(url), "%s/devices/%s/config", g_base_url, device_id_str);

    resp = curlbuf_new();
    curl_easy_setopt(g_curl, CURLOPT_URL, url);
    curl_easy_setopt(g_curl, CURLOPT_HTTPGET, 1L);
    curl_easy_setopt(g_curl, CURLOPT_WRITEFUNCTION, curl_write_cb);
    curl_easy_setopt(g_curl, CURLOPT_WRITEDATA, resp);

    res = curl_easy_perform(g_curl);
    if (res != CURLE_OK) {
        snprintf(errbuf, errlen, "AC2 config fetch failed: %s", curl_easy_strerror(res));
        curlbuf_free(resp);
        free(device_id_str);
        return NULL;
    }

    curl_easy_getinfo(g_curl, CURLINFO_RESPONSE_CODE, &http_code);

    if (http_code == 200 && resp->size > 0) {
        /* Check if response looks like a valid AirOS config (key=value pairs) */
        if (strstr(resp->data, "netconf.") || strstr(resp->data, "radio.") ||
            strstr(resp->data, "wireless.") || strstr(resp->data, "httpd.")) {
            config = _strdup(resp->data);
        } else {
            /* Response might be JSON-wrapped - try to extract "config" field */
            char *cfg = json_extract_string(resp->data, "config");
            if (cfg) {
                config = cfg;
            } else {
                snprintf(errbuf, errlen, "AC2 returned data but not recognizable as AirOS config");
            }
        }
    } else if (http_code == 404) {
        /* Try alternative endpoint: /devices/{id}/backup */
        snprintf(url, sizeof(url), "%s/devices/%s/backup", g_base_url, device_id_str);

        curlbuf_free(resp);
        resp = curlbuf_new();
        curl_easy_setopt(g_curl, CURLOPT_URL, url);
        curl_easy_setopt(g_curl, CURLOPT_WRITEFUNCTION, curl_write_cb);
        curl_easy_setopt(g_curl, CURLOPT_WRITEDATA, resp);

        res = curl_easy_perform(g_curl);
        if (res == CURLE_OK) {
            curl_easy_getinfo(g_curl, CURLINFO_RESPONSE_CODE, &http_code);
            if (http_code == 200 && resp->size > 0) {
                config = _strdup(resp->data);
            }
        }

        if (!config) {
            snprintf(errbuf, errlen, "No config backup found for device %s (ID %s)", ip, device_id_str);
        }
    } else {
        snprintf(errbuf, errlen, "AC2 config fetch HTTP %ld", http_code);
    }

    curlbuf_free(resp);
    free(device_id_str);
    return config;
}

/**
 * Logout and cleanup AC2 session.
 */
void ac2_logout(void)
{
    if (g_curl) {
        curl_easy_cleanup(g_curl);
        g_curl = NULL;
    }
    if (g_cookie_file[0]) {
        DeleteFileA(g_cookie_file);
        g_cookie_file[0] = '\0';
    }
    g_csrf_token[0] = '\0';
    g_base_url[0] = '\0';
}
