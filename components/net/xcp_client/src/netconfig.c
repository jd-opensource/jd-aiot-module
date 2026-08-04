#include <netinet/in.h>
#include <sys/socket.h>
#include <arpa/inet.h>

#include <sys/types.h>
#include <sys/select.h>
#include <pthread.h>
#include <stdio.h>
#include <errno.h>
#include <string.h>
#include <unistd.h>
#include <stdlib.h>

#include "netconfig.h"
#include "cJSON.h"
#include "joyinside_log.h"
static const char *TAG = "netconfig";
#include "mbedtls/base64.h"

#define NETCONFIG_IP_ADDR          "0.0.0.0"
#define NETCONFIG_PORT             22991
#define WAKEUP_INTERVAL            500

typedef struct {
    int fd;
    int productId;
    const char *did;
    netconfig_cb_t cb;
    void *user_data;
    pthread_t pid;
    int exit;
} netconfig_ctx_t;

static int tow_string_xor(char *s1, int l1,char *s2, int l2,char *result)
{
    //int l1 = strlen(s1);
    //int l2 = strlen(s2);
    int max = l1>l2?l1:l2;
    int min = l1>l2?l2:l1;
    char *ls = l1>l2?s1:s2;

    int i = 0;
    while(i < min) {
        result[i] = s1[i] ^ s2[i];
        i++;
    }
    while (i < max) {
        result[i] = ls[i];
        i++;
    }
    return max;
}


static int send_discovery_resp(netconfig_ctx_t *ctx, struct sockaddr_in *addr)
{
    const char *msg = "{\"id\":1, \"version\":\"2.0.0\",\"method\":\"discoveryResp\",\"timestamp\":0,\"params\":{\"productId\":%d,\"did\":\"%s\",\"protocol\":\"xcp\",\"bindstatus\":false}}";
    char buf[1024];
    int len = snprintf(buf, sizeof(buf), msg, ctx->productId, ctx->did);
    int ret = sendto(ctx->fd, buf, len, 0, (struct sockaddr*)addr, sizeof(struct sockaddr_in));
    joyinside_log_info(TAG, "send(%d), ret(%d):%s", len, ret, buf);
    if (ret != len) {
        joyinside_log_err(TAG, "udp(%d) send err(%d): %s", ctx->fd, ret, strerror(errno));
        return -1;
    }
    return 0;
}

static int device_setup(netconfig_ctx_t *ctx, cJSON *msg, struct sockaddr_in *addr)
{
    cJSON *id = cJSON_GetObjectItem(msg, "id");
    if (id == NULL) {
        joyinside_log_warn(TAG, "no field id");
        return 0;
    }
    cJSON *params = cJSON_GetObjectItem(msg, "params");
    if (params == NULL) {
        joyinside_log_err(TAG, "no field params");
        return 0;
    }

    cJSON *ssid = cJSON_GetObjectItem(params, "ssid");
    if (ssid == NULL || !cJSON_IsString(ssid)) {
        joyinside_log_err(TAG, "no field ssid");
        return 0;
    }

    cJSON *psk = cJSON_GetObjectItem(params, "psk");
    if (ssid == NULL || !cJSON_IsString(psk)) {
        joyinside_log_err(TAG, "no field psk");
        return 0;
    }

    cJSON *psk64 = cJSON_GetObjectItem(params, "psk64");
    if (psk64 == NULL || !cJSON_IsString(psk64)) {
        joyinside_log_err(TAG, "no field psk64");
        psk64 = NULL;
    }

    cJSON *domianUrl = cJSON_GetObjectItem(params, "domianUrl");
    if (domianUrl == NULL || !cJSON_IsString(domianUrl)) {
        joyinside_log_err(TAG, "no field domianUrl");
        domianUrl = NULL;
    }

    {
        const char *ack = "{\"id\":%d,\"version\":\"2.0.0\",\"method\":\"ack\",\"timestamp\":0}";
        char buf[512];
        int _id = cJSON_GetNumberValue(id);
        int len = snprintf(buf, sizeof(buf), ack, _id);
        int ret = sendto(ctx->fd, buf, len, 0, (struct sockaddr*)addr, sizeof(struct sockaddr_in));
        if (ret != len) {
            joyinside_log_err(TAG, "udp(%d) send err(%d): %s", ctx->fd, ret, strerror(errno));
            return -1;
        }
    }

    int ret;
    unsigned int psk_len_material = 0;
    char psk_material[64] = {0x00};

    char *psk_ = cJSON_GetStringValue(psk);
    char *psk64_ = psk64 ? cJSON_GetStringValue(psk64) : NULL;

#define FIX_STRING "aciga"
#define FIX_STRING_LEN 5

    if(psk64_ && (strcmp(psk64_, psk_) != 0)) {
        ret = mbedtls_base64_decode((uint8_t *)psk_material, sizeof(psk_material), &psk_len_material, (uint8_t *)psk64_, strlen(psk64_));
        if (ret != 0) {
            joyinside_log_err(TAG, "mbedtls_base64_decode psk64 fail");
            return -1;
        }
    } else {
        /* 明文 PSK 分支: 配网是外部输入, 必须按缓冲区容量截断并 NUL 终止。
           psk_material[64] 容纳 WPA PSK 最长 63 字节 + NUL; 超长视为非法配网参数。 */
        psk_len_material = strlen(psk_);
        if (psk_len_material >= sizeof(psk_material)) {
            joyinside_log_err(TAG, "psk too long (%u >= %u)",
                               psk_len_material, (unsigned)sizeof(psk_material));
            return -1;
        }
        memcpy(psk_material, psk_, psk_len_material);
        psk_material[psk_len_material] = '\0';
    }

    char psk_real[128] = {0x00};
    int psk_len = 0;

    if (psk_) {
        psk_len = tow_string_xor(psk_material, psk_len_material, FIX_STRING, FIX_STRING_LEN, psk_real);
        psk_real[psk_len] = '\0';
        psk_len += tow_string_xor(cJSON_GetStringValue(ssid), strlen(cJSON_GetStringValue(ssid)), psk_real, psk_len, psk_real);
        psk_real[psk_len] = '\0';
    }

    char ssid_buf[128];
    size_t ssid_len;
    ret = mbedtls_base64_decode((uint8_t *)ssid_buf, sizeof(ssid_buf), &ssid_len, (uint8_t *)cJSON_GetStringValue(ssid), strlen(cJSON_GetStringValue(ssid)));
    if (ret != 0) {
        joyinside_log_err(TAG, "mbedtls_base64_decode ssid fail");
        return -1;
    }
    ssid_buf[ssid_len] = 0;

    if (ctx->cb)
        ctx->cb(ctx->user_data, domianUrl? cJSON_GetStringValue(domianUrl): NULL, ssid_buf, psk_real, msg);

    return 0;
}

static int udp_process(netconfig_ctx_t *ctx)
{
    int fd = ctx->fd;

    struct sockaddr_in source_addr;
    socklen_t addrLen = sizeof(source_addr);

    char buf[2048];
    int len = recvfrom(fd, buf, sizeof(buf) - 1, MSG_DONTWAIT, (struct sockaddr *)&source_addr, &addrLen);
    if (len == 0) {
        return 0;
    } else if (len < 0) {
        if (errno == EINTR) {
            joyinside_log_info(TAG, "udp recv EINTR caught");
            return 0;
        }
        joyinside_log_err(TAG, "udp(%d) recv err(%s)", fd, strerror(errno));
        return -1;
    }

    buf[len] = 0;
    joyinside_log_info(TAG, "udp recv[%s:%d](%d): %s",  inet_ntoa(source_addr.sin_addr), ntohs(source_addr.sin_port), len, buf);
    cJSON *msg = cJSON_ParseWithLength(buf, len);
    if (msg == NULL) {
        joyinside_log_err(TAG, "cJSON parse fail");
        return 0;
    }

    int ret = 0;
    cJSON *method = cJSON_GetObjectItem(msg, "method");
    if (method == NULL) {
        joyinside_log_warn(TAG, "msg has no filed method, ignore!");
        goto end;
    }

    if (!strcmp(cJSON_GetStringValue(method), "discoveryReq")) {
        ret = send_discovery_resp(ctx, &source_addr);
    } else if (!strcmp(cJSON_GetStringValue(method), "deviceSetup")) {
        ret = device_setup(ctx, msg, &source_addr);
    }

end:
    cJSON_Delete(msg);
    return ret;
}

static int udp_create_bind(const char *ip, int port)
{
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) {
        joyinside_log_err(TAG, "socket err(%s)", strerror(errno));
        return -1;
    }

    struct sockaddr_in saddr = {0};
    saddr.sin_family = AF_INET;
    saddr.sin_addr.s_addr = ip ? inet_addr(ip) : htonl(INADDR_ANY);
    saddr.sin_port = htons(port);

    if (bind(fd, (struct sockaddr*)&saddr, sizeof(saddr)) < 0) {
        joyinside_log_err(TAG, "bind err(%s)", strerror(errno));
        return -1;
    }

    joyinside_log_info(TAG, "Create udp server(%s:%d) succes", ip, port);
    return fd;
}

static int udp_wait_data(int fd, int timeout_ms)
{
    fd_set read_fds;
    FD_ZERO(&read_fds);
    FD_SET(fd, &read_fds);

    struct timeval tv;
    tv.tv_sec = timeout_ms / 1000;
    tv.tv_usec = (timeout_ms % 1000) * 1000;

    int ret = select(fd + 1, &read_fds, NULL, NULL, timeout_ms == 0 ? NULL : &tv);

    if (ret < 0) {
        if (errno == EINTR) {
            joyinside_log_info(TAG, "select EINTR be caught");
            return 0;
        }

        joyinside_log_err(TAG, "select-read error: %s", strerror(errno));
        return -1;
    }

    return ret;
}

static void *net_config_thread(void *param)
{
    netconfig_ctx_t *ctx = (netconfig_ctx_t *)param;

    while (!ctx->exit) {
        if (ctx->fd < 0) {
            ctx->fd = udp_create_bind(NETCONFIG_IP_ADDR, NETCONFIG_PORT);
            if (ctx->fd < 0) {
                joyinside_log_warn(TAG, "cannot create udp server!");
                usleep(WAKEUP_INTERVAL * 1000);
                continue;
            }
        } else {
            int ret = udp_wait_data(ctx->fd, WAKEUP_INTERVAL);
            if (ret > 0) {
                ret = udp_process(ctx);
            }
            if (ret < 0) {
                joyinside_log_err(TAG, "udp server error, close fd and recreate");
                close(ctx->fd);
                ctx->fd = -1;
            }
        }
    }

    if (ctx->fd >= 0)
        close(ctx->fd);

    free(ctx);
    pthread_detach(pthread_self());
    return NULL;
}

void *net_config_start(const char *did, int productId, netconfig_cb_t cb, void *user_data)
{
    int fd = udp_create_bind(NETCONFIG_IP_ADDR, NETCONFIG_PORT);
    if (fd < 0) {
        joyinside_log_err(TAG, "create udp server fail!");
        return NULL;
    }

    netconfig_ctx_t *ctx = malloc(sizeof(netconfig_ctx_t));
    ctx->fd = fd;
    ctx->productId = productId;
    ctx->did = did;
    ctx->cb = cb;
    ctx->user_data = user_data;
    ctx->exit = 0;

    int ret = pthread_create(&ctx->pid, NULL, net_config_thread, ctx);
    if (ret != 0) {
        joyinside_log_err(TAG, "pthread_create err(%s)", strerror(errno));
        close(fd);
        free(ctx);
        return NULL;
    }

    return ctx;
}

void *net_config_stop(void *p)
{
    if (p == NULL)
        return NULL;

    netconfig_ctx_t *ctx = (netconfig_ctx_t *)p;
    ctx->exit = 1;
    return NULL;
}
