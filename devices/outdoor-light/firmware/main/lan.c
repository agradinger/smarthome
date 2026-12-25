#include "lan.h"

#include <errno.h>
#include <fcntl.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <string.h>
#include <unistd.h>

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "esp_check.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "lwip/inet.h"
#include "lwip/sockets.h"
#include "olp_lan_frame.h"
#include "olp_link.h"
#include "web.h"

#define TASK_STACK 4096       /* select(), accept(), recv() and log lines; buffers are in PSRAM (high-water mark logged) */
#define TASK_PRIO 3           /* below httpd and https_start (5), like olp_worker */
#define TICK_MS 1000          /* select() timeout: idle links are checked at least every second */
#define SEND_TIMEOUT_MS 1000  /* SO_SNDTIMEO and the total budget of one message (authenticated links only) */
#define START_POLL_US (1000 * 1000) /* how often the start timer looks for HTTPS */
#define KEEP_IDLE_S 30
#define KEEP_INTVL_S 10
#define KEEP_COUNT 3
#define LISTEN_RETRY_MS 10000
#define RX_CHUNK 1460         /* one TCP segment */

static const char *TAG = "lan";

/* One gateway link. used, fd, gen and broken change under lock (lan_send() runs in olp_worker); used, fd and gen
 * change only in the lan task, so the lan task reads them without the lock. */
typedef struct {
    bool used;
    bool broken;          /* a send failed: the socket is shut down, the lan task closes the link */
    int fd;
    uint32_t gen;
    int64_t auth_ms;      /* lan task only: accept(), or the last time the link was seen authenticated */
    SemaphoreHandle_t lock;
    lan_reasm_t *reasm;   /* lan task only; PSRAM */
} lan_link_t;

static lan_link_t s_links[LAN_LINKS_MAX];
static atomic_int s_count;
static uint32_t s_next_gen = 1; /* lan task only */
static uint8_t *s_rx;           /* lan task only; PSRAM */
static bool s_started;
static esp_timer_handle_t s_start_timer;
static bool s_stack_logged;     /* lan task only */

static int64_t now_ms(void)
{
    return esp_timer_get_time() / 1000;
}

/* ---------------------------------------------------------------- links (lan task) */

/* Stack use of the lan task, once at the listener start and once after the first link closed (real traffic). */
static void log_stack(const char *when)
{
    ESP_LOGI(TAG, "task stack %s: %u of %d bytes never used", when, (unsigned)uxTaskGetStackHighWaterMark(NULL),
             TASK_STACK);
}

static void link_close(int i, const char *why)
{
    lan_link_t *l = &s_links[i];
    xSemaphoreTake(l->lock, portMAX_DELAY);
    const int fd = l->fd;
    const uint32_t gen = l->gen;
    l->used = false;
    l->broken = false;
    l->fd = -1;
    xSemaphoreGive(l->lock);
    close(fd); /* lan_send() sees used == false from now on and never touches fd */
    lan_reasm_reset(l->reasm);
    atomic_fetch_sub(&s_count, 1);
    olp_link_peer_close(OLP_LINK_LAN, (uint16_t)i, gen); /* olp_worker wipes the session */
    ESP_LOGI(TAG, "gateway link %d: closed (%s), %d open", i, why, atomic_load(&s_count));
    if (!s_stack_logged) {
        s_stack_logged = true;
        log_stack("after the first link");
    }
}

static void set_opt(int fd, int level, int name, int value, const char *what)
{
    if (setsockopt(fd, level, name, &value, sizeof(value)) != 0) {
        ESP_LOGW(TAG, "socket option %s: errno %d", what, errno); /* the link works without it */
    }
}

static void accept_link(int lfd)
{
    struct sockaddr_in peer;
    socklen_t plen = sizeof(peer);
    const int fd = accept(lfd, (struct sockaddr *)&peer, &plen);
    if (fd < 0) {
        if (errno != EAGAIN && errno != EWOULDBLOCK) {
            ESP_LOGW(TAG, "accept: errno %d", errno);
        }
        return;
    }
    int slot = -1;
    for (int i = 0; i < LAN_LINKS_MAX && slot < 0; i++) {
        if (!s_links[i].used) {
            slot = i;
        }
    }
    if (slot < 0) {
        close(fd); /* not reached: the listener is only watched while a slot is free */
        return;
    }
    const int flags = fcntl(fd, F_GETFL, 0);
    if (flags >= 0 && (flags & O_NONBLOCK) != 0) {
        (void)fcntl(fd, F_SETFL, flags & ~O_NONBLOCK); /* blocking sends with SO_SNDTIMEO; reads use MSG_DONTWAIT */
    }
    set_opt(fd, IPPROTO_TCP, TCP_NODELAY, 1, "TCP_NODELAY");
    set_opt(fd, SOL_SOCKET, SO_KEEPALIVE, 1, "SO_KEEPALIVE");
    set_opt(fd, IPPROTO_TCP, TCP_KEEPIDLE, KEEP_IDLE_S, "TCP_KEEPIDLE");
    set_opt(fd, IPPROTO_TCP, TCP_KEEPINTVL, KEEP_INTVL_S, "TCP_KEEPINTVL");
    set_opt(fd, IPPROTO_TCP, TCP_KEEPCNT, KEEP_COUNT, "TCP_KEEPCNT");
    const struct timeval snd = { .tv_sec = SEND_TIMEOUT_MS / 1000, .tv_usec = (SEND_TIMEOUT_MS % 1000) * 1000 };
    if (setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &snd, sizeof(snd)) != 0) {
        ESP_LOGW(TAG, "socket option SO_SNDTIMEO: errno %d", errno); /* the send budget still ends a send */
    }

    lan_link_t *l = &s_links[slot];
    const uint32_t gen = s_next_gen++;
    lan_reasm_reset(l->reasm);
    l->auth_ms = now_ms();
    xSemaphoreTake(l->lock, portMAX_DELAY);
    l->fd = fd;
    l->gen = gen;
    l->broken = false;
    l->used = true;
    xSemaphoreGive(l->lock);
    atomic_fetch_add(&s_count, 1);
    if (olp_link_peer_open(OLP_LINK_LAN, (uint16_t)slot, gen) != ESP_OK) {
        link_close(slot, "no peer slot");
        return;
    }
    char ip[16];
    if (inet_ntoa_r(peer.sin_addr, ip, sizeof(ip)) == NULL) {
        strcpy(ip, "?");
    }
    ESP_LOGI(TAG, "gateway link %d: connected from %s, %d open", slot, ip, atomic_load(&s_count));
}

/* Data (or the end) on a link: complete messages go to olp_worker. */
static void link_read(int i)
{
    lan_link_t *l = &s_links[i];
    const ssize_t n = recv(l->fd, s_rx, RX_CHUNK, MSG_DONTWAIT);
    if (n == 0) {
        link_close(i, lan_reasm_busy(l->reasm) ? "ended mid-message" : "ended by the gateway");
        return;
    }
    if (n < 0) {
        if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) {
            return;
        }
        ESP_LOGW(TAG, "gateway link %d: receive errno %d", i, errno);
        link_close(i, "receive error");
        return;
    }
    size_t off = 0;
    while (off < (size_t)n) {
        size_t used = 0;
        const lan_reasm_result_t res = lan_reasm_push(l->reasm, s_rx + off, (size_t)n - off, &used);
        off += used;
        if (res == LAN_REASM_ERROR) {
            link_close(i, "invalid message length");
            return;
        }
        if (res == LAN_REASM_DONE) {
            size_t mlen = 0;
            const uint8_t *msg = lan_reasm_msg(l->reasm, &mlen);
            if (msg != NULL) {
                olp_link_submit(OLP_LINK_LAN, (uint16_t)i, l->gen, msg, mlen); /* copied; queue full: "busy" */
            }
        } else if (used == 0) {
            break; /* not reached: MORE takes every byte */
        }
    }
}

/* Close links whose send failed, and links that are not authenticated for LAN_IDLE_MS: after accept(), or after
 * their session ended (phone forgotten, or a new session.start whose phone never proved its key). */
static void link_housekeeping(void)
{
    for (int i = 0; i < LAN_LINKS_MAX; i++) {
        lan_link_t *l = &s_links[i];
        if (!l->used) {
            continue;
        }
        xSemaphoreTake(l->lock, portMAX_DELAY);
        const bool broken = l->broken;
        xSemaphoreGive(l->lock);
        if (broken) {
            link_close(i, "send failed");
        } else if (olp_link_authenticated(OLP_LINK_LAN, (uint16_t)i, l->gen)) {
            l->auth_ms = now_ms();
        } else if (now_ms() - l->auth_ms >= LAN_IDLE_MS) {
            link_close(i, "no session within 10 s");
        }
    }
}

static int open_listener(void)
{
    const int fd = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (fd < 0) {
        ESP_LOGE(TAG, "socket: errno %d", errno);
        return -1;
    }
    set_opt(fd, SOL_SOCKET, SO_REUSEADDR, 1, "SO_REUSEADDR");
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(LAN_PORT);
    addr.sin_addr.s_addr = htonl(INADDR_ANY); /* station only: normal mode never runs the hotspot */
    if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0 || listen(fd, 1) != 0) {
        ESP_LOGE(TAG, "port %d: errno %d", LAN_PORT, errno);
        close(fd);
        return -1;
    }
    const int flags = fcntl(fd, F_GETFL, 0);
    if (flags < 0 || fcntl(fd, F_SETFL, flags | O_NONBLOCK) != 0) {
        ESP_LOGW(TAG, "listener not non-blocking: errno %d", errno); /* select() reports it ready anyway */
    }
    return fd;
}

static void lan_task(void *arg)
{
    (void)arg;
    int lfd = -1; /* created by the start timer only once HTTPS runs */
    for (;;) {
        if (lfd < 0) {
            lfd = open_listener();
            if (lfd < 0) {
                vTaskDelay(pdMS_TO_TICKS(LISTEN_RETRY_MS));
                continue;
            }
            ESP_LOGI(TAG, "gateway links: listening on TCP port %d", LAN_PORT);
            log_stack("at the listener start");
        }
        fd_set rd;
        FD_ZERO(&rd);
        int maxfd = -1;
        const bool listen_now = atomic_load(&s_count) < LAN_LINKS_MAX; /* all links open: accept nothing */
        if (listen_now) {
            FD_SET(lfd, &rd);
            maxfd = lfd;
        }
        for (int i = 0; i < LAN_LINKS_MAX; i++) {
            if (s_links[i].used) {
                FD_SET(s_links[i].fd, &rd);
                if (s_links[i].fd > maxfd) {
                    maxfd = s_links[i].fd;
                }
            }
        }
        struct timeval tv = { .tv_sec = TICK_MS / 1000, .tv_usec = 0 };
        const int n = select(maxfd + 1, &rd, NULL, NULL, &tv);
        if (n < 0) {
            /* not expected (only this task closes these sockets): start over with fresh sockets */
            ESP_LOGE(TAG, "select: errno %d, reopening", errno);
            for (int i = 0; i < LAN_LINKS_MAX; i++) {
                if (s_links[i].used) {
                    link_close(i, "select failed");
                }
            }
            close(lfd);
            lfd = -1;
            vTaskDelay(pdMS_TO_TICKS(TICK_MS));
            continue;
        }
        if (n > 0) {
            for (int i = 0; i < LAN_LINKS_MAX; i++) {
                if (s_links[i].used && FD_ISSET(s_links[i].fd, &rd)) {
                    link_read(i);
                }
            }
            if (listen_now && FD_ISSET(lfd, &rd)) {
                accept_link(lfd);
            }
        }
        link_housekeeping();
    }
}

/* ---------------------------------------------------------------- olp_worker */

esp_err_t lan_send(uint16_t conn, uint32_t gen, const uint8_t *msg, size_t len)
{
    uint8_t hdr[LAN_FRAME_HDR_LEN];
    if (conn >= LAN_LINKS_MAX || msg == NULL || !lan_frame_header(len, hdr)) {
        return ESP_ERR_INVALID_ARG;
    }
    lan_link_t *l = &s_links[conn];
    if (l->lock == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    const size_t total = LAN_FRAME_HDR_LEN + len;
    uint8_t *frame = heap_caps_malloc(total, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (frame == NULL) {
        return ESP_ERR_NO_MEM;
    }
    memcpy(frame, hdr, LAN_FRAME_HDR_LEN);
    memcpy(frame + LAN_FRAME_HDR_LEN, msg, len);

    /* Only an authenticated link (its phone proved its key) may make olp_worker wait, up to 1 s once: then it is
     * closed. Any other link must take the frame at once; a full send buffer closes it, so a peer without a valid
     * session can never stall the worker. */
    const bool may_wait = olp_link_authenticated(OLP_LINK_LAN, conn, gen);
    esp_err_t err = ESP_OK;
    xSemaphoreTake(l->lock, portMAX_DELAY);
    if (!l->used || l->gen != gen || l->broken) {
        err = ESP_ERR_INVALID_STATE; /* gone, or a later link in this slot */
    } else {
        const int64_t start = now_ms();
        size_t sent = 0;
        while (sent < total) {
            const ssize_t n = send(l->fd, frame + sent, total - sent, may_wait ? 0 : MSG_DONTWAIT);
            if (n > 0) {
                sent += (size_t)n;
                if (!may_wait && sent < total) {
                    err = ESP_ERR_TIMEOUT; /* not taken at once */
                    break;
                }
            } else if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
                err = ESP_ERR_TIMEOUT; /* SO_SNDTIMEO: the gateway does not take data */
                break;
            } else if (!(n < 0 && errno == EINTR)) {
                err = ESP_FAIL;
                break;
            }
            if (sent < total && now_ms() - start >= SEND_TIMEOUT_MS) {
                err = ESP_ERR_TIMEOUT;
                break;
            }
        }
        if (err != ESP_OK) {
            /* a partly sent frame breaks the stream: end the link, the lan task closes it */
            l->broken = true;
            (void)shutdown(l->fd, SHUT_RDWR);
        }
    }
    xSemaphoreGive(l->lock);
    heap_caps_free(frame);
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        ESP_LOGW(TAG, "gateway link %u: send failed (%s), closing", conn, esp_err_to_name(err));
    }
    return err;
}

int lan_link_count(void)
{
    return atomic_load(&s_count);
}

/* ---------------------------------------------------------------- start */

/* Buffers, locks and the task. Runs once HTTPS runs, in the esp_timer task (never blocks). */
static esp_err_t start_now(void)
{
    s_rx = heap_caps_malloc(RX_CHUNK, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    ESP_RETURN_ON_FALSE(s_rx != NULL, ESP_ERR_NO_MEM, TAG, "receive buffer");
    for (int i = 0; i < LAN_LINKS_MAX; i++) {
        s_links[i].fd = -1;
        s_links[i].reasm = heap_caps_calloc(1, sizeof(lan_reasm_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        ESP_RETURN_ON_FALSE(s_links[i].reasm != NULL, ESP_ERR_NO_MEM, TAG, "reassembly buffer");
        s_links[i].lock = xSemaphoreCreateMutex();
        ESP_RETURN_ON_FALSE(s_links[i].lock != NULL, ESP_ERR_NO_MEM, TAG, "link lock");
    }
    /* xTaskCreate takes the stack from internal RAM */
    ESP_RETURN_ON_FALSE(xTaskCreate(lan_task, "lan", TASK_STACK, NULL, TASK_PRIO, NULL) == pdPASS, ESP_ERR_NO_MEM,
                        TAG, "task");
    return ESP_OK;
}

/* Periodic: once HTTPS runs (also after a later live Wi-Fi change in Bluetooth-only mode), start the links. Until
 * then nothing of the LAN link takes memory, and nothing ever competes with the HTTPS start. */
static void start_timer_cb(void *arg)
{
    (void)arg;
    if (!web_is_running()) {
        return;
    }
    (void)esp_timer_stop(s_start_timer);
    const esp_err_t err = start_now();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "gateway links not started: %s", esp_err_to_name(err)); /* Bluetooth, HTTPS and OTA work on */
    }
}

esp_err_t lan_start(void)
{
    ESP_RETURN_ON_FALSE(!s_started, ESP_ERR_INVALID_STATE, TAG, "already started");
    const esp_timer_create_args_t args = { .callback = start_timer_cb, .name = "lan_start" };
    ESP_RETURN_ON_ERROR(esp_timer_create(&args, &s_start_timer), TAG, "timer");
    const esp_err_t err = esp_timer_start_periodic(s_start_timer, START_POLL_US);
    if (err != ESP_OK) {
        (void)esp_timer_delete(s_start_timer);
        s_start_timer = NULL;
        ESP_LOGE(TAG, "timer start: %s", esp_err_to_name(err));
        return err;
    }
    s_started = true;
    return ESP_OK;
}
