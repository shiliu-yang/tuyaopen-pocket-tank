#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include "pocket_tank.h"
#include "pocket_tank_cloud.h"
#include "pocket_tank_net.h"
#include "tal_api.h"
#include "tal_wifi.h"
#include "tkl_network.h"
#include "tkl_fs.h"
#include "update.h"
#include "wifi_nets.h"

#define NET_KV_KEY "tank_wifi"
#define NTP_EPOCH INT64_C(2208988800)
#define NTP_ERA INT64_C(4294967296)
#define NTP_MIN INT64_C(1704067200)

typedef enum { JOB_NONE, JOB_SCAN, JOB_CONNECT, JOB_CLOCK, JOB_DOWNLOAD, JOB_OFF } net_job_t;

typedef struct {
    net_job_t job;
    unsigned generation;
    wifi_names_t known;
    wifi_nets_t download_nets;
    pocket_tank_ota_offer_t offer;
    char ssid[NET_SSID_MAX + 1];
    char pass[NET_PASS_MAX + 1];
} request_t;

typedef struct {
    int status, error, count;
    net_ap_t ap[NET_SCAN_MAX];
    wifi_names_t seen;
    int64_t utc;
} result_t;

static THREAD_HANDLE worker;
static MUTEX_HANDLE lock;
static SEM_HANDLE ready;
static request_t pending;
static result_t result;
static wifi_nets_t saved;
static bool kv_ready;
static bool radio_on;
static int download_percent;

void pocket_tank_net_init(void)
{
    /* Device-local KV keeps Wi-Fi settings out of the removable SD card. */
    kv_ready = pocket_tank_kv_init();
    uint8_t *bytes = NULL;
    size_t length = 0;
    wifi_nets_clear(&saved);
    if (kv_ready && tal_kv_get(NET_KV_KEY, &bytes, &length) == OPRT_OK) {
        wifi_nets_from_bytes(&saved, bytes, length);
        tal_free(bytes);
    }
}

const wifi_nets_t *net_port_nets(void) { return &saved; }

static bool save_networks(const wifi_nets_t *next)
{
    if (!kv_ready || tal_kv_set(NET_KV_KEY, (const uint8_t *)next, sizeof(*next)) != OPRT_OK) return false;
    saved = *next;
    return true;
}

bool net_port_creds_set(const char *ssid, const char *pass)
{
    wifi_nets_t next = saved;
    if (!wifi_nets_add(&next, ssid, pass, NULL)) return false;
    wifi_nets_joined(&next, ssid, 0);
    return save_networks(&next);
}

bool net_port_creds_forget_one(const char *ssid)
{
    wifi_nets_t next = saved;
    return wifi_nets_forget_one(&next, ssid) && save_networks(&next);
}

bool net_port_creds_forget(void)
{
    wifi_nets_t empty;
    wifi_nets_clear(&empty);
    return saved.n == 0 || save_networks(&empty);
}

static void on_wifi_event(WF_EVENT_E event, void *context)
{
    (void)event;
    (void)context;
}

static bool open_radio(void)
{
    if (radio_on) return true;
    if (pocket_tank_cloud_wifi_managed()) {
        radio_on = true;
        return true;
    }
    if (tal_wifi_init(on_wifi_event) != OPRT_OK || tal_wifi_set_work_mode(WWM_STATION) != OPRT_OK) return false;
    radio_on = true;
    return true;
}

static void sort_ap(result_t *out, const net_ap_t *ap)
{
    int at = out->count;
    bool duplicate = false;
    for (int i = 0; i < out->count; ++i) {
        if (strcmp(out->ap[i].ssid, ap->ssid) == 0) {
            if (out->ap[i].rssi >= ap->rssi) return;
            at = i;
            duplicate = true;
            break;
        }
    }
    while (at > 0 && out->ap[at - 1].rssi < ap->rssi) {
        if (at < NET_SCAN_MAX) out->ap[at] = out->ap[at - 1];
        --at;
    }
    if (at == NET_SCAN_MAX) return;
    out->ap[at] = *ap;
    if (!duplicate && out->count < NET_SCAN_MAX) ++out->count;
}

static void scan_networks(result_t *out, const wifi_names_t *known)
{
    AP_IF_S *list = NULL;
    uint32_t count = 0;
    if (tal_wifi_all_ap_scan(&list, &count) != OPRT_OK) {
        out->error = NET_ERR_RADIO;
        return;
    }
    for (uint32_t i = 0; i < count; ++i) {
        const AP_IF_S *entry = &list[i];
        const size_t length = strnlen((const char *)entry->ssid, NET_SSID_MAX);
        if (length == 0) continue;
        net_ap_t ap = { .rssi = entry->rssi, .secured = entry->security != WAAM_OPEN };
        memcpy(ap.ssid, entry->ssid, length);
        if (wifi_names_has(known, ap.ssid)) wifi_names_add(&out->seen, ap.ssid);
        sort_ap(out, &ap);
    }
    if (list) tal_wifi_release_ap(list);
}

static bool current_request(unsigned generation)
{
    tal_mutex_lock(lock);
    const bool current = pending.generation == generation;
    tal_mutex_unlock(lock);
    return current;
}

static bool wifi_has_ip(void)
{
    WF_STATION_STAT_E state;
    return tal_wifi_station_get_status(&state) == OPRT_OK && state == WSS_GOT_IP;
}

static int connect_credentials(const char *ssid, const char *pass, unsigned generation)
{
    tal_wifi_station_disconnect();
    tal_system_sleep(150);
    if (!current_request(generation)) return NET_ERR_ABORTED;
    if (tal_wifi_station_connect((int8_t *)ssid, (int8_t *)pass) != OPRT_OK) return NET_ERR_RADIO;
    tal_system_sleep(200);
    const uint32_t start = tal_system_get_millisecond();
    while (tal_system_get_millisecond() - start < 15000 && current_request(generation)) {
        WF_STATION_STAT_E state;
        if (tal_wifi_station_get_status(&state) == OPRT_OK) {
            switch (state) {
            case WSS_GOT_IP: return NET_ERR_NONE;
            case WSS_PASSWD_WRONG: return NET_ERR_PASSWORD;
            case WSS_NO_AP_FOUND: return NET_ERR_NO_SIGNAL;
            case WSS_CONN_FAIL:
            case WSS_DHCP_FAIL: return NET_ERR_NO_NET;
            default: break;
            }
        }
        tal_system_sleep(150);
    }
    return current_request(generation) ? NET_ERR_NO_NET : NET_ERR_ABORTED;
}

static int connect_network(request_t *task)
{
    if (pocket_tank_cloud_wifi_managed() && wifi_has_ip() && task->ssid[0] == '\0') {
        return NET_ERR_NONE;
    }
    if (task->ssid[0] != '\0') {
        return connect_credentials(task->ssid, task->pass, task->generation);
    }
    int last_err = NET_ERR_NO_SIGNAL;
    for (int i = 0; i < task->download_nets.n && current_request(task->generation); ++i) {
        last_err = connect_credentials(task->download_nets.net[i].ssid,
                                       task->download_nets.net[i].pass,
                                       task->generation);
        if (last_err == NET_ERR_NONE) return NET_ERR_NONE;
    }
    return last_err;
}

static int64_t read_network_time(void)
{
    TUYA_IP_ADDR_T address;
    if (tkl_net_gethostbyname("pool.ntp.org", &address) != OPRT_OK) return 0;
    const int fd = tkl_net_socket_create(PROTOCOL_UDP);
    if (fd < 0) return 0;
    uint8_t request[48] = { 0x23 };
    uint8_t reply[48];
    for (size_t i = 40; i < sizeof(request); ++i) request[i] = tal_system_get_random(256);
    int64_t utc = 0;
    if (tkl_net_set_timeout(fd, 2600, TRANS_RECV) == OPRT_OK &&
        tkl_net_connect(fd, address, 123) == OPRT_OK &&
        tkl_net_send(fd, request, sizeof(request)) == sizeof(request) &&
        tkl_net_recv(fd, reply, sizeof(reply)) == sizeof(reply) &&
        (reply[0] & 0xc0) != 0xc0 && (reply[0] & 7) == 4 &&
        reply[1] > 0 && reply[1] < 16 && memcmp(reply + 24, request + 40, 8) == 0) {
        uint32_t seconds = (uint32_t)reply[40] << 24 | (uint32_t)reply[41] << 16 |
                           (uint32_t)reply[42] << 8 | reply[43];
        utc = (int64_t)seconds - NTP_EPOCH;
        if (utc < 0) utc += NTP_ERA;
        if (utc < NTP_MIN || utc >= INT64_C(4102444800)) utc = 0;
    }
    tkl_net_close(fd);
    return utc;
}

static bool http_get(int fd, const char *host, const char *path, unsigned port, uint32_t size)
{
    char line[256];
    const int length = snprintf(line, sizeof(line),
                                "GET %s HTTP/1.0\r\nHost: %s:%u\r\nConnection: close\r\n\r\n", path, host, port);
    if (length < 0 || length >= (int)sizeof(line) || tkl_net_send(fd, line, length) != length) return false;
    uint32_t content_length = 0;
    bool transfer_encoded = false;
    for (int index = 0; index < 32; ++index) {
        size_t used = 0;
        while (used + 1 < sizeof(line)) {
            if (tkl_net_recv(fd, line + used, 1) != 1) return false;
            if (line[used++] == '\n') break;
        }
        if (line[used - 1] != '\n') return false;
        line[used] = 0;
        if (index == 0) {
            int code;
            if (sscanf(line, "HTTP/1.%*d %d", &code) != 1 || code != 200) return false;
        } else if (strcmp(line, "\r\n") == 0) {
            return !transfer_encoded && content_length == size;
        } else if (strncasecmp(line, "Content-Length:", 15) == 0) {
            if (content_length || sscanf(line + 15, "%u", &content_length) != 1) return false;
        } else if (strncasecmp(line, "Transfer-Encoding:", 18) == 0) {
            transfer_encoded = true;
        }
    }
    return false;
}

static bool download_image(request_t *task)
{
    char authority[76], host[64], path[POCKET_TANK_OTA_URL_MAX];
    const char *url = task->offer.url;
    int consumed = 0;
    if (sscanf(url, "http://%75[^/]%n", authority, &consumed) != 1 || url[consumed] != '/') return false;
    if (strlen(url + consumed) >= sizeof(path)) return false;
    strcpy(path, url + consumed);
    unsigned port = 80;
    char extra;
    if (strchr(authority, ':')) {
        if (sscanf(authority, "%63[^:]:%u%c", host, &port, &extra) != 2 || port == 0 || port > 65535) return false;
    } else {
        if (strlen(authority) >= sizeof(host)) return false;
        strcpy(host, authority);
    }
    TUYA_IP_ADDR_T address;
    if (tkl_net_gethostbyname(host, &address) != OPRT_OK) return false;
    const int fd = tkl_net_socket_create(PROTOCOL_TCP);
    if (fd < 0) return false;
    bool ok = tkl_net_set_timeout(fd, 5000, TRANS_RECV) == OPRT_OK &&
              tkl_net_connect(fd, address, port) == OPRT_OK &&
              http_get(fd, host, path, port, task->offer.size);
    TUYA_FILE file = ok ? tkl_fopen(POCKET_TANK_OTA_DOWNLOAD, "wb") : NULL;
    uint8_t *bytes = file ? tal_malloc(2048) : NULL;
    ok = bytes != NULL;
    uint32_t done = 0;
    while (ok && done < task->offer.size) {
        if (!current_request(task->generation)) { ok = false; break; }
        const uint32_t left = task->offer.size - done;
        const int count = tkl_net_recv(fd, bytes, left < 2048 ? left : 2048);
        if (count <= 0 || tkl_fwrite(bytes, count, file) != count) { ok = false; break; }
        done += count;
        __atomic_store_n(&download_percent, (int)((uint64_t)done * 100 / task->offer.size), __ATOMIC_RELAXED);
    }
    if (bytes) tal_free(bytes);
    tkl_net_close(fd);
    if (file) {
        if (ok) ok = tkl_fsync(tkl_fileno(file)) == 0;
        ok = tkl_fclose(file) == 0 && ok;
    }
    if (!ok && file) tkl_fs_remove(POCKET_TANK_OTA_DOWNLOAD);
    return ok;
}

static void network_worker(void *context)
{
    static request_t task;
    static result_t next;
    (void)context;
    for (;;) {
        tal_semaphore_wait_forever(ready);
        tal_mutex_lock(lock);
        task = pending;
        pending.job = JOB_NONE;
        tal_mutex_unlock(lock);
        if (task.job == JOB_NONE) continue;
        memset(&next, 0, sizeof(next));
        next.status = NET_DONE;
        if (task.job == JOB_OFF) {
            if (radio_on && !pocket_tank_cloud_wifi_managed()) {
                tal_wifi_station_disconnect();
                tal_wifi_set_work_mode(WWM_POWERDOWN);
                radio_on = false;
            }
        } else if (!open_radio()) {
            next.error = NET_ERR_RADIO;
        } else if (task.job == JOB_SCAN) {
            scan_networks(&next, &task.known);
        } else if (task.job == JOB_CONNECT) {
            next.error = connect_network(&task);
        } else if (task.job == JOB_DOWNLOAD) {
            next.error = connect_network(&task);
            if (next.error == NET_ERR_NONE && !download_image(&task)) next.error = NET_ERR_DOWNLOAD;
        } else {
            next.utc = read_network_time();
            if (!next.utc) next.error = NET_ERR_NO_NET;
        }
        if (next.error != NET_ERR_NONE) next.status = NET_FAILED;
        tal_mutex_lock(lock);
        if (pending.generation == task.generation) result = next;
        tal_mutex_unlock(lock);
        memset(task.pass, 0, sizeof(task.pass));
        memset(&task.download_nets, 0, sizeof(task.download_nets));
    }
}

static bool ensure_worker(void)
{
    if (worker) return true;
    if (!lock && tal_mutex_create_init(&lock) != OPRT_OK) return false;
    if (!ready && tal_semaphore_create_init(&ready, 0, 1) != OPRT_OK) return false;
    THREAD_CFG_T config = { .stackDepth = 4096, .priority = THREAD_PRIO_2, .thrdname = "tank_wifi" };
    return tal_thread_create_and_start(&worker, NULL, NULL, network_worker, NULL, &config) == OPRT_OK;
}

static void queue_job(net_job_t job, const char *ssid, const char *pass, const pocket_tank_ota_offer_t *offer)
{
    if (!ensure_worker()) {
        result.status = NET_FAILED;
        result.error = NET_ERR_RADIO;
        return;
    }
    tal_mutex_lock(lock);
    pending = (request_t){ .job = job, .generation = pending.generation + 1 };
    for (int i = 0; job == JOB_SCAN && i < saved.n; ++i) wifi_names_add(&pending.known, saved.net[i].ssid);
    if (job == JOB_DOWNLOAD) pending.download_nets = saved;
    if (ssid) snprintf(pending.ssid, sizeof(pending.ssid), "%s", ssid);
    if (pass) snprintf(pending.pass, sizeof(pending.pass), "%s", pass);
    if (offer) pending.offer = *offer;
    result.status = NET_BUSY;
    result.error = NET_ERR_NONE;
    tal_mutex_unlock(lock);
    tal_semaphore_post(ready);
}

static int status(void)
{
    if (!worker) return result.status;
    tal_mutex_lock(lock);
    const int state = result.status;
    tal_mutex_unlock(lock);
    return state;
}

void net_port_scan_start(void) { queue_job(JOB_SCAN, NULL, NULL, NULL); }
int net_port_scan_state(void) { return status(); }

int net_port_scan_results(net_ap_t *out, int max)
{
    if (!worker) return 0;
    tal_mutex_lock(lock);
    int count = result.count < max ? result.count : max;
    memcpy(out, result.ap, count * sizeof(*out));
    tal_mutex_unlock(lock);
    return count;
}

int net_port_scan_saved(const wifi_names_t *tried, char *ssid, char *pass)
{
    if (!worker) return -1;
    tal_mutex_lock(lock);
    int index = wifi_nets_next(&saved, &result.seen, tried);
    tal_mutex_unlock(lock);
    if (index >= 0) {
        strcpy(ssid, saved.net[index].ssid);
        strcpy(pass, saved.net[index].pass);
    }
    return index;
}

void net_port_connect_start(const char *ssid, const char *pass) { queue_job(JOB_CONNECT, ssid, pass, NULL); }
int net_port_connect_state(void) { return status(); }
void net_port_check_start(void) { queue_job(JOB_CLOCK, NULL, NULL, NULL); }
int net_port_check_state(const update_manifest_t **manifest)
{
    *manifest = NULL;
    return status();
}
int64_t pocket_tank_net_utc(void)
{
    if (!worker) return 0;
    tal_mutex_lock(lock);
    const int64_t utc = result.utc;
    tal_mutex_unlock(lock);
    return utc;
}
void net_port_off(void) { if (worker) queue_job(JOB_OFF, NULL, NULL, NULL); }
bool pocket_tank_net_download(const pocket_tank_ota_offer_t *offer)
{
    if (!offer || strncmp(offer->url, "http://", 7) != 0) return false;
    const bool reuse_cloud_wifi = pocket_tank_cloud_wifi_managed() && wifi_has_ip();
    if (!reuse_cloud_wifi && !saved.n) return false;
    __atomic_store_n(&download_percent, 0, __ATOMIC_RELAXED);
    queue_job(JOB_DOWNLOAD, NULL, NULL, offer);
    return true;
}

int pocket_tank_net_download_status(int *percent)
{
    *percent = __atomic_load_n(&download_percent, __ATOMIC_RELAXED);
    return status();
}

void net_port_abort(void) { net_port_off(); }
void net_port_install_start(void) {}
int net_port_install_state(int *percent) { *percent = 0; return NET_FAILED; }
int net_port_fail_reason(void)
{
    if (!worker) return result.error;
    tal_mutex_lock(lock);
    const int error = result.error;
    tal_mutex_unlock(lock);
    return error;
}
