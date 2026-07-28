#include <stdlib.h>
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <stdbool.h>

#include "esp_random.h"

#include "hkdf_sha256.h"
#include "jd_gatt_tls.h"
#include "lower_tls.h"
#include "upper_tls.h"
#include "common.h"
#include "joyinside_log.h"

static const char *TAG = "jd_gatt_tls";

#define USE_MBEDTLS_LIB

#ifdef USE_TINYCRYPT_LIB
#elif defined USE_MBEDTLS_LIB
#include <mbedtls/ecdh.h>
#include <mbedtls/ecp.h>
#include <mbedtls/ctr_drbg.h>
#include <mbedtls/entropy.h>
#endif

#define RANDOM_LEN (16)
#define INFO_LOGIN_KEY "gatt login key"
#define INFO_PROV_KEY "gatt provision key"
#define INFO_CLIENT_IV "client iv"
#define INFO_SERVER_IV "server iv"



typedef enum {
    HANDSHAKE_STATE_INIT,
    HANDSHAKE_STATE_RECV_HELLO,
    HANDSHAKE_STATE_FINISHED,
    HANDSHAKE_STATE_SKIPPED, //state for unencrypted msg
} gatt_handshake_state_t;

enum {
    UPPER_TRANS_MSG_SECRET_CLIENT_HELLO,
    UPPER_TRANS_MSG_SECRET_SERVER_HELLO,
    UPPER_TRANS_MSG_SECRET_CLIENT_FINISH,
    UPPER_TRANS_MSG_SECRET_SERVER_FINISH,
    UPPER_TRANS_MSG_APP_DATA,
    UPPER_TRANS_MSG_UNENCRYPTED_MSG,
    UPPER_TRANS_MSG_ECDH_CLIENT_HELLO,
    UPPER_TRANS_MSG_ECDH_SERVER_HELLO,
    UPPER_TRANS_MSG_ECDH_CLIENT_FINISH,
    UPPER_TRANS_MSG_ECDH_SERVER_FINISH,
} gatt_upper_trans_msg_type_t;

typedef struct {
    bool used;
    uint16_t conn_id;
    uint8_t state;
    uint8_t server_random[RANDOM_LEN];
    uint8_t client_random[RANDOM_LEN];
    uint8_t shared_key[SHARED_KEY_LEN];
    gatt_tls_ctx_t ctx;
    gatt_tls_cipher_t cipher;
} jd_gatt_tls_channel_t;

static uint8_t g_tls_base_key[16];
uint8_t local_public_key[64];
uint8_t local_private_key[32];

#define MAX_USER_OOB_LEN (32)
static uint8_t g_user_oob[MAX_USER_OOB_LEN];
static size_t g_user_oob_len;
static gatt_tls_oob_type_t g_user_oob_type;


static jd_gatt_tls_channel_t gatt_tls_channel[CONFIG_MAX_CONNECTION_COUNT];

#define MAX_NUMBER_OOB_VALUE (10000000)

static output_number g_output_number_cb;
static output_string g_output_string_cb;
static output_stop g_output_stop_cb;
static notify_user_input g_input_cb;

static int set_oob(const uint8_t *oob, size_t oob_len);

static int jd_platform_gen_random(uint8_t *dst, int len)
{
    uint8_t *p = (uint8_t *)dst;
    for (int i = 0; i < len; i++) {
        p[i] = random() & 0xff;
    }
    return 0;
}

static jd_gatt_tls_channel_t *get_gatt_tls_channel(uint16_t conn_id)
{
    for (int i = 0; i < CONFIG_MAX_CONNECTION_COUNT; i++) {
        if (gatt_tls_channel[i].used &&
            gatt_tls_channel[i].conn_id == conn_id) {
            return gatt_tls_channel + i;
        }
    }
    return NULL;
}

static void client_hello_recv(jd_gatt_tls_channel_t *channel, const uint8_t *random)
{
    joyinside_log_info(TAG, "");
    uint8_t buf[1 + RANDOM_LEN * 2 + GATT_TLS_ADDITION_LEN];

    uint32_t salt_len = 2 * RANDOM_LEN;
    uint8_t salt[2 * RANDOM_LEN + MAX_USER_OOB_LEN];

    jd_platform_gen_random(channel->server_random, RANDOM_LEN);
    memcpy(salt, random, RANDOM_LEN);
    memcpy(salt + RANDOM_LEN, channel->server_random, RANDOM_LEN);
    if (channel->ctx.type == GATT_TLS_TYPE_LOGIN &&
        g_user_oob_len > 0) { //only login need user salt
        memcpy(salt + 2 * RANDOM_LEN, g_user_oob, g_user_oob_len);
        salt_len += g_user_oob_len;
    }

    uint8_t *base_key;
    //init cipher context
    if (channel->ctx.type == GATT_TLS_TYPE_PROVISION) {
        base_key = g_tls_base_key;
        custom_hkdf_sha256(salt, salt_len, base_key, KEY_LEN, (const unsigned char *)INFO_PROV_KEY, strlen(INFO_PROV_KEY), channel->cipher.key, KEY_LEN);
    } else {
        // base_key = bt_mesh_get_dev_key();
        base_key = g_tls_base_key;
        custom_hkdf_sha256(salt, salt_len, base_key, KEY_LEN, (const unsigned char *)INFO_LOGIN_KEY, strlen(INFO_LOGIN_KEY), channel->cipher.key, KEY_LEN);
    }
    custom_hkdf_sha256(salt, salt_len, channel->cipher.key, KEY_LEN, (const unsigned char *)INFO_SERVER_IV, strlen(INFO_SERVER_IV), channel->cipher.local_base_iv, IV_LEN);
    custom_hkdf_sha256(salt, salt_len, channel->cipher.key, KEY_LEN, (const unsigned char *)INFO_CLIENT_IV, strlen(INFO_CLIENT_IV), channel->cipher.peer_base_iv, IV_LEN);
    channel->cipher.send_seq = 0;
#if 0
    joyinside_log_info(TAG, "client random: %s", bt_hex(random, RANDOM_LEN));
    joyinside_log_info(TAG, "server random: %s", bt_hex(channel->server_random, RANDOM_LEN));
    joyinside_log_info(TAG, "salt(%d): %s", salt_len, bt_hex(salt, salt_len));
    joyinside_log_info(TAG, "base key: %s", bt_hex(base_key, KEY_LEN));
    joyinside_log_info(TAG, "session key: %s", bt_hex(channel->cipher.key, KEY_LEN));
    joyinside_log_info(TAG, "local_base_iv: %s", bt_hex(channel->cipher.local_base_iv, IV_LEN));
    joyinside_log_info(TAG, "peer_base_iv: %s", bt_hex(channel->cipher.peer_base_iv, IV_LEN));
#endif
    //send server hello
    buf[TRANS_HEAD_LEN] = UPPER_TRANS_MSG_SECRET_SERVER_HELLO;                                                                //type
    memcpy(buf + TRANS_HEAD_LEN + UPPER_MSG_TYPE_LEN, channel->server_random, RANDOM_LEN);                                    //local random
    int rc = upper_tls_encrypt(&channel->cipher, random, RANDOM_LEN, buf + TRANS_HEAD_LEN + UPPER_MSG_TYPE_LEN + RANDOM_LEN); //seq+ciphertext+mic
    if (rc) {
        joyinside_log_err(TAG, "server hello encrypt failed, rc = %d", rc);
        return;
    }

    rc = lower_trans_send(channel->conn_id, buf + TRANS_HEAD_LEN, RANDOM_LEN * 2 + ENCYRPTED_UPPER_ADDITION_LEN);
    if (rc) {
        joyinside_log_err(TAG, "server hello send failed, rc = %d", rc);
        return;
    }
    channel->state = HANDSHAKE_STATE_RECV_HELLO;
}

static void client_finish_recv(jd_gatt_tls_channel_t *channel, const uint8_t *data, size_t len)
{
    uint8_t recv_random[RANDOM_LEN];
    uint8_t buf[LOWER_ADDITION_LEN + 2];
    uint8_t code;

    int rc = upper_tls_decrypt(&channel->cipher, data, len, recv_random);
    if (rc == 0) {
        if (!memcmp(recv_random, channel->server_random, RANDOM_LEN)) {
            channel->state = HANDSHAKE_STATE_FINISHED;
            code = HANDSHAKE_STATUS_SUCCESS;
        } else {
            joyinside_log_err(TAG, "loacal random check failed");
            code = HANDSHAKE_STATUS_SERVER_VERIFY_FAIL;
            channel->state = HANDSHAKE_STATE_INIT;
        }
    } else {
        code = HANDSHAKE_STATUS_SERVER_DECRYPT_FAIL;
        channel->state = HANDSHAKE_STATE_INIT;
        joyinside_log_err(TAG, "client finish decrypt failed, rc = %d", rc);
    }

    //send server hello
    buf[TRANS_HEAD_LEN] = UPPER_TRANS_MSG_SECRET_SERVER_FINISH; //type
    buf[TRANS_HEAD_LEN + 1] = code;

    rc = lower_trans_send(channel->conn_id, buf + TRANS_HEAD_LEN, 2);
    if (rc) {
        joyinside_log_err(TAG, "server finish send failed, rc = %d", rc);
    }

    if (channel->ctx.handshake_status_cb) {
        channel->ctx.handshake_status_cb(channel->conn_id, code);
    }

    if (code == HANDSHAKE_STATUS_SUCCESS) {
        if (channel->ctx.channel_established_cb) {
            channel->ctx.channel_established_cb(channel->conn_id, channel->ctx.mtu);
        }
    }
}

static void jd_gatt_server_tls_handshake_data_recv(jd_gatt_tls_channel_t *channel, const uint8_t *data, size_t len)
{
    uint8_t msg_type = data[0];
    switch (msg_type) {
    case UPPER_TRANS_MSG_SECRET_CLIENT_HELLO:
        if (channel->state != HANDSHAKE_STATE_INIT) {
            joyinside_log_warn(TAG, "recv client hello msg, but current state is %d, restart handshake", channel->state);
            if (channel->ctx.handshake_status_cb) {
                channel->ctx.handshake_status_cb(channel->conn_id, HANDSHAKE_STATUS_RESTART);
            }
        }

        if (len == RANDOM_LEN + UPPER_MSG_TYPE_LEN) {
            client_hello_recv(channel, data + UPPER_MSG_TYPE_LEN);
        } else {
            joyinside_log_err(TAG, "invalid client hello msg len %d", len);
        }
        break;

    case UPPER_TRANS_MSG_SECRET_CLIENT_FINISH:
        if (channel->state == HANDSHAKE_STATE_RECV_HELLO ||
            channel->state == HANDSHAKE_STATE_FINISHED) {
            if (len == ENCYRPTED_UPPER_ADDITION_LEN + RANDOM_LEN) {
                client_finish_recv(channel, data, len);
            } else {
                joyinside_log_err(TAG, "invalid client finish msg len %d", len);
            }
        } else {
            joyinside_log_err(TAG, "invalid state, recv client finish msg, but current state is %d", channel->state);
        }
        break;

    default:
        break;
    }
}

#if GATT_TLS_CLIENT_SUPPORT
static void client_hello_send(jd_gatt_tls_channel_t *channel)
{
    joyinside_log_info(TAG, "");
    uint8_t buf[1 + RANDOM_LEN + LOWER_ADDITION_LEN];

    jd_platform_gen_random(channel->client_random, RANDOM_LEN);

    //send client hello
    buf[TRANS_HEAD_LEN] = UPPER_TRANS_MSG_SECRET_CLIENT_HELLO; //type
    memcpy(buf + TRANS_HEAD_LEN + 1, channel->client_random, RANDOM_LEN);

    int rc = lower_trans_send(channel->conn_id, buf + TRANS_HEAD_LEN, 1 + RANDOM_LEN);
    if (rc) {
        joyinside_log_err(TAG, "client hello send failed, rc = %d", rc);
    }
}

static int server_hello_recv(jd_gatt_tls_channel_t *channel, const uint8_t *data, size_t len)
{
    joyinside_log_info(TAG, "");
    int rc;
    uint8_t buf[1 + RANDOM_LEN + GATT_TLS_ADDITION_LEN];
    uint32_t salt_len = 2 * RANDOM_LEN;
    uint8_t salt[2 * RANDOM_LEN]; // TODO: SUPPORT user oob?
    uint8_t *base_key;
    uint8_t recv_random[RANDOM_LEN];

    memcpy(channel->server_random, data + UPPER_MSG_TYPE_LEN, RANDOM_LEN);
    memcpy(salt, channel->client_random, RANDOM_LEN);
    memcpy(salt + RANDOM_LEN, channel->server_random, RANDOM_LEN);

    if (channel->ctx.type != GATT_TLS_TYPE_LOGIN) {
        joyinside_log_err(TAG, "client only support login now");
        return HANDSHAKE_STATUS_CLIENT_TYPE_NOT_SUPPORT;
    }

    //init cipher context
    base_key = g_tls_base_key;
    custom_hkdf_sha256(salt, salt_len, base_key, KEY_LEN, (const unsigned char *)INFO_LOGIN_KEY, strlen(INFO_LOGIN_KEY), channel->cipher.key, KEY_LEN);
    custom_hkdf_sha256(salt, salt_len, channel->cipher.key, KEY_LEN, (const unsigned char *)INFO_SERVER_IV, strlen(INFO_SERVER_IV), channel->cipher.peer_base_iv, IV_LEN);
    custom_hkdf_sha256(salt, salt_len, channel->cipher.key, KEY_LEN, (const unsigned char *)INFO_CLIENT_IV, strlen(INFO_CLIENT_IV), channel->cipher.local_base_iv, IV_LEN);
    channel->cipher.send_seq = 0;

    joyinside_log_info(TAG, "client random: %s", bt_hex(channel->client_random, RANDOM_LEN));
    joyinside_log_info(TAG, "server random: %s", bt_hex(channel->server_random, RANDOM_LEN));
    joyinside_log_info(TAG, "salt(%d): %s", salt_len, bt_hex(salt, salt_len));
    joyinside_log_info(TAG, "base key: %s", bt_hex(base_key, KEY_LEN));
    joyinside_log_info(TAG, "session key: %s", bt_hex(channel->cipher.key, KEY_LEN));
    joyinside_log_info(TAG, "local_base_iv: %s", bt_hex(channel->cipher.local_base_iv, IV_LEN));
    joyinside_log_info(TAG, "peer_base_iv: %s", bt_hex(channel->cipher.peer_base_iv, IV_LEN));

    rc = upper_tls_decrypt(&channel->cipher, data + RANDOM_LEN, len - RANDOM_LEN, recv_random);
    if (rc == 0) {
        if (memcmp(recv_random, channel->client_random, RANDOM_LEN)) {
            joyinside_log_err(TAG, "loacal random check failed");
            return HANDSHAKE_STATUS_CLIENT_VERIFY_FAIL;
        }
    } else {
        joyinside_log_err(TAG, "client finish decrypt failed, rc = %d", rc);
        return HANDSHAKE_STATUS_CLIENT_DECRYPT_FAIL;
    }

    //send client finish
    buf[TRANS_HEAD_LEN] = UPPER_TRANS_MSG_SECRET_CLIENT_FINISH;                                                              //type
    rc = upper_tls_encrypt(&channel->cipher, channel->server_random, RANDOM_LEN, buf + TRANS_HEAD_LEN + UPPER_MSG_TYPE_LEN); //seq+ciphertext+mic
    if (rc) {
        joyinside_log_err(TAG, "server hello encrypt failed, rc = %d", rc);
        return HANDSHAKE_STATUS_CLIENT_ENCRYPT_FAIL;
    }

    rc = lower_trans_send(channel->conn_id, buf + TRANS_HEAD_LEN, RANDOM_LEN + ENCYRPTED_UPPER_ADDITION_LEN);
    if (rc) {
        joyinside_log_err(TAG, "server hello send failed, rc = %d", rc);
        return HANDSHAKE_STATUS_CLIENT_SEND_FAIL;
    }
    channel->state = HANDSHAKE_STATE_RECV_HELLO;

    return HANDSHAKE_STATUS_SUCCESS;
}

static void jd_gatt_client_tls_handshake_data_recv(jd_gatt_tls_channel_t *channel, const uint8_t *data, size_t len)
{
    uint8_t msg_type = data[0];
    int code = HANDSHAKE_STATUS_SUCCESS;
    switch (msg_type) {
    case UPPER_TRANS_MSG_SECRET_SERVER_HELLO:
        if (channel->state != HANDSHAKE_STATE_INIT) {
            joyinside_log_warn(TAG, "recv server hello msg, but current state is %d, restart handshake", channel->state);
            code = HANDSHAKE_STATUS_CLIENT_UNEXPECT_MSG;
            break;
        }

        if (len == ENCYRPTED_UPPER_ADDITION_LEN + RANDOM_LEN * 2) {
            code = server_hello_recv(channel, data, len);
        } else {
            joyinside_log_err(TAG, "invalid server hello msg len %d", len);
            code = HANDSHAKE_STATUS_CLIENT_UNEXPECT_MSG;
        }
        break;

    case UPPER_TRANS_MSG_SECRET_SERVER_FINISH:
        if (channel->state == HANDSHAKE_STATE_RECV_HELLO) {
            if (len == UPPER_MSG_TYPE_LEN + 1) {
                uint8_t server_code = data[1];
                if (server_code == HANDSHAKE_STATUS_SUCCESS) {
                    channel->state = HANDSHAKE_STATE_FINISHED;
                }
                code = data[1];
            } else {
                joyinside_log_err(TAG, "invalid server finish msg len %d", len);
                code = HANDSHAKE_STATUS_CLIENT_UNEXPECT_MSG;
            }
        } else {
            joyinside_log_err(TAG, "invalid state, recv server finish msg, but current state is %d", channel->state);
            code = HANDSHAKE_STATUS_CLIENT_UNEXPECT_MSG;
        }
        break;

    default:
        break;
    }

    if (channel->ctx.handshake_status_cb) {
        channel->ctx.handshake_status_cb(channel->conn_id, code);
    }

    if (channel->state == HANDSHAKE_STATE_FINISHED) {
        if (channel->ctx.channel_established_cb) {
            channel->ctx.channel_established_cb(channel->conn_id, channel->ctx.mtu);
        }
    }
}
#endif

static void ecdh_generate_session_cipher(jd_gatt_tls_channel_t *channel)
{
    //uint8_t *base_key;
    uint32_t salt_len = 2 * RANDOM_LEN;
    uint8_t salt[2 * RANDOM_LEN + MAX_USER_OOB_LEN];

    memcpy(salt, channel->client_random, RANDOM_LEN);
    memcpy(salt + RANDOM_LEN, channel->server_random, RANDOM_LEN);
    if (g_user_oob_len > 0) {
        memcpy(salt + 2 * RANDOM_LEN, g_user_oob, g_user_oob_len);
        salt_len += g_user_oob_len;
        joyinside_log_info(TAG, "salt(%d)", g_user_oob_len);
        // joyinside_log_info(TAG, "salt(%d): %s", g_user_oob_len, bt_hex(g_user_oob, g_user_oob_len));
        for (int i = 0; i < g_user_oob_len; i++) {
            printf("%02x,", g_user_oob[i]);
        }
    }

    //init cipher context
    int rc = custom_hkdf_sha256(salt, salt_len, channel->shared_key, SHARED_KEY_LEN, (const unsigned char *)INFO_PROV_KEY, strlen(INFO_PROV_KEY), channel->cipher.key, KEY_LEN);
    if (rc != 0) {
        joyinside_log_err(TAG, "SHARED_KEY_LEN");
    }
    rc = custom_hkdf_sha256(salt, salt_len, channel->cipher.key, KEY_LEN, (const unsigned char *)INFO_SERVER_IV, strlen(INFO_SERVER_IV), channel->cipher.local_base_iv, IV_LEN);
    if (rc != 0) {
        joyinside_log_err(TAG, "INFO_SERVER_IV");
    }
    rc = custom_hkdf_sha256(salt, salt_len, channel->cipher.key, KEY_LEN, (const unsigned char *)INFO_CLIENT_IV, strlen(INFO_CLIENT_IV), channel->cipher.peer_base_iv, IV_LEN);
    if (rc != 0) {
        joyinside_log_err(TAG, "INFO_CLIENT_IV");
    }
    channel->cipher.send_seq = 0;

    // joyinside_log_info(TAG, "session key: %s", bt_hex(channel->cipher.key, KEY_LEN));
    // joyinside_log_info(TAG, "local_base_iv: %s", bt_hex(channel->cipher.local_base_iv, IV_LEN));
    // joyinside_log_info(TAG, "peer_base_iv: %s", bt_hex(channel->cipher.peer_base_iv, IV_LEN));
}

static void ecdh_server_hello_send(jd_gatt_tls_channel_t *channel)
{
    joyinside_log_info(TAG, "");
    int rc;
    uint8_t buf[UPPER_MSG_TYPE_LEN + PUBKEY_LEN + RANDOM_LEN + LOWER_ADDITION_LEN];

    //const uint8_t *local_pubkey = public_key;

    buf[TRANS_HEAD_LEN] = UPPER_TRANS_MSG_ECDH_SERVER_HELLO;                                            //type
    memcpy(buf + TRANS_HEAD_LEN + UPPER_MSG_TYPE_LEN, local_public_key, PUBKEY_LEN);                        //local pubkey
    memcpy(buf + TRANS_HEAD_LEN + UPPER_MSG_TYPE_LEN + PUBKEY_LEN, channel->server_random, RANDOM_LEN); //local random

    rc = lower_trans_send(channel->conn_id, buf + TRANS_HEAD_LEN, UPPER_MSG_TYPE_LEN + PUBKEY_LEN + RANDOM_LEN);
    if (rc) {
        joyinside_log_err(TAG, "ecdh server hello send failed, rc = %d", rc);
        return;
    }
    channel->state = HANDSHAKE_STATE_RECV_HELLO;
}

void gen_random_string(char string[], int string_len)
{
    int flag, i;
    uint8_t random;
    for (i = 0; i < string_len - 1; i++) {
        jd_platform_gen_random(&random, 1);
        flag = random % 3;
        jd_platform_gen_random(&random, 1);
        switch (flag) {
        case 0:
            string[i] = 'A' + random % 26;
            break;
        case 1:
            string[i] = 'a' + random % 26;
            break;
        case 2:
            string[i] = '0' + random % 10;
            break;
        default:
            string[i] = 'x';
            break;
        }
    }
}

#ifdef USE_MBEDTLS_LIB
int mbedtls_compute_shared_secret(const uint8_t public_key[64], 
                                  const uint8_t private_key[32], 
                                  uint8_t secret[32]) {
    int ret = 0;
    mbedtls_ecp_group grp;
    mbedtls_mpi z; // 共享密钥（大整数形式）
    mbedtls_mpi d; // 己方私钥
    mbedtls_ecp_point Q; // 对方公钥点
    mbedtls_entropy_context entropy;
    mbedtls_ctr_drbg_context ctr_drbg;

    unsigned char pub_key_full[65]; // 完整的65字节公钥格式

    // 1. 初始化所有结构
    mbedtls_ecp_group_init(&grp);
    mbedtls_mpi_init(&z);
    mbedtls_mpi_init(&d);
    mbedtls_ecp_point_init(&Q);

    mbedtls_entropy_init(&entropy);
    mbedtls_ctr_drbg_init(&ctr_drbg);

    // 2. 初始化随机数生成器
    char *pers = "create share key";
    ret = mbedtls_ctr_drbg_seed(&ctr_drbg, mbedtls_entropy_func, &entropy,
                                (const unsigned char *)pers, strlen(pers));

    // 2. 设置椭圆曲线为 secp256r1
    ret = mbedtls_ecp_group_load(&grp, MBEDTLS_ECP_DP_SECP256R1);
    if (ret != 0){
        joyinside_log_err(TAG, "mbedtls_ecp_group_load err: %d.", ret);
        goto cleanup;
    }

    // 3. 导入己方私钥（从你的 32 字节缓冲区）
    // 注意：这仅适用于从已有密钥导入，生产环境应使用随机生成的密钥[citation:10]
    ret = mbedtls_mpi_read_binary(&d, private_key, 32);
    if (ret != 0) {
        joyinside_log_err(TAG, "mbedtls_mpi_read_binary err: %d.", ret);
        goto cleanup;
    } 

    // 4. 导入对方公钥（需要转换为 Mbed TLS 期望的 65 字节格式：0x04 || X || Y）
    pub_key_full[0] = 0x04; // 未压缩点标识符
    memcpy(pub_key_full + 1, public_key, 64); // 拼接 X 和 Y 坐标
    ret = mbedtls_ecp_point_read_binary(&grp, &Q, pub_key_full, sizeof(pub_key_full));
    if (ret != 0) {
        joyinside_log_err(TAG, "mbedtls_ecp_point_read_binary err: %d.", ret);
        goto cleanup;
    } 
    // 5. 【核心】计算共享密钥 z = d * Q
    ret = mbedtls_ecdh_compute_shared(&grp, &z, &Q, &d, mbedtls_ctr_drbg_random, &ctr_drbg );
    if (ret != 0) {
        joyinside_log_err(TAG, "mbedtls_ecdh_compute_shared err: %d.", ret);
        goto cleanup;
    } 
    // 6. 将共享密钥（大整数）写回你的 32 字节缓冲区
    // 注意：mbedtls_mpi_write_binary 会写入大端序字节，且不会补零
    ret = mbedtls_mpi_write_binary(&z, secret, 32);
    if (ret != 0){
        joyinside_log_err(TAG, "mbedtls_mpi_write_binary err: %d.", ret);
        goto cleanup;
    } 
cleanup:
    // 7. 清理所有资源
    mbedtls_ecp_point_free(&Q);
    mbedtls_mpi_free(&d);
    mbedtls_mpi_free(&z);
    mbedtls_ecp_group_free(&grp);
    return ret;
}
#endif


static void ecdh_client_hello_recv(jd_gatt_tls_channel_t *channel, const uint8_t *pubkey, const uint8_t *random)
{
    joyinside_log_info(TAG, "ecdh_client_hello_recv");
    int rc;
    
#if defined USE_TINYCRYPT_LIB
    const struct uECC_Curve_t *p_curve = uECC_secp256r1();
   
    /* Copy remote key in little-endian for bt_dh_key_gen().
	 * X and Y halves are swapped independently.
	 */
    rc = uECC_valid_public_key(pubkey, p_curve);
    if (rc != 0) {
        joyinside_log_err(TAG, "invalid pub key");
        return;
    }
    rc = uECC_shared_secret(pubkey, local_private_key, channel->shared_key, p_curve);
    if (rc != TC_CRYPTO_SUCCESS) {
        joyinside_log_err(TAG, "uECC_shared_secret failed");
        return;
    }
#elif defined USE_MBEDTLS_LIB
    rc = mbedtls_compute_shared_secret(pubkey, local_private_key, channel->shared_key);
    if (rc != 0) {
        joyinside_log_err(TAG, "mbedtls_compute_shared_secret failed");
        return;
    }
#endif

    jd_platform_gen_random(channel->server_random, RANDOM_LEN);
    memcpy(channel->client_random, random, RANDOM_LEN);

    // joyinside_log_info(TAG, "client random: %s", bt_hex(random, RANDOM_LEN));
    // joyinside_log_info(TAG, "server random: %s", bt_hex(channel->server_random, RANDOM_LEN));
    // joyinside_log_info(TAG, "dh key: %s", bt_hex(channel->shared_key, SHARED_KEY_LEN));

    if (g_user_oob_type == GATT_TLS_OOB_TYPE_NO_OOB ||
        g_user_oob_type == GATT_TLS_OOB_TYPE_STATIC_OOB) {
        //
    } else if (g_user_oob_type == GATT_TLS_OOB_TYPE_OUTPUT_NUMBER) {
        if (g_output_number_cb) {
            uint32_t number;
            char str[MAX_USER_OOB_LEN] = {0x00};
            jd_platform_gen_random((uint8_t *)&number, sizeof(uint32_t));
            number %= MAX_NUMBER_OOB_VALUE;
            sprintf(str, "%ld", number);
            set_oob((uint8_t *)str, strlen(str));
            g_output_number_cb(number);
        }
    } else if (g_user_oob_type == GATT_TLS_OOB_TYPE_OUTPUT_ALPHANUMERICS) {
        if (g_output_string_cb) {
            char str[MAX_USER_OOB_LEN];
            gen_random_string(str, 6);
            str[6] = '\0';
            set_oob((uint8_t *)str, 6);
            g_output_string_cb(str);
        }
    } else if (g_user_oob_type == GATT_TLS_OOB_TYPE_INPUT_PUSH ||
               g_user_oob_type == GATT_TLS_OOB_TYPE_INPUT_NUMBER ||
               g_user_oob_type == GATT_TLS_OOB_TYPE_INPUT_ALPHANUMERICS) {
        if (g_input_cb) {
            g_input_cb(channel);
        }
        return;
    } else {
        return;
    }

    ecdh_server_hello_send(channel);
    ecdh_generate_session_cipher(channel);
}

static void ecdh_server_finish_send(jd_gatt_tls_channel_t *channel, uint8_t code)
{
    joyinside_log_info(TAG, "");
    uint8_t buf[1 + RANDOM_LEN + GATT_TLS_ADDITION_LEN];
    int rc;

    //send server hello
    buf[TRANS_HEAD_LEN] = UPPER_TRANS_MSG_ECDH_SERVER_FINISH; //type

    if (code == HANDSHAKE_STATUS_SUCCESS) {
        memcpy(buf + TRANS_HEAD_LEN + UPPER_MSG_TYPE_LEN, channel->server_random, RANDOM_LEN);                                       //local random
        int rc = upper_tls_encrypt(&channel->cipher, channel->client_random, RANDOM_LEN, buf + TRANS_HEAD_LEN + UPPER_MSG_TYPE_LEN); //seq+ciphertext+mic
        if (rc) {
            joyinside_log_err(TAG, "server hello encrypt failed, rc = %d", rc);
            return;
        }

        rc = lower_trans_send(channel->conn_id, buf + TRANS_HEAD_LEN, RANDOM_LEN + ENCYRPTED_UPPER_ADDITION_LEN);
        if (rc) {
            joyinside_log_err(TAG, "server hello send failed, rc = %d", rc);
            return;
        }
        channel->state = HANDSHAKE_STATE_FINISHED;

        if (channel->ctx.channel_established_cb) {
            channel->ctx.channel_established_cb(channel->conn_id, channel->ctx.mtu);
        }
    } else {
        buf[TRANS_HEAD_LEN + 1] = code;
        rc = lower_trans_send(channel->conn_id, buf + TRANS_HEAD_LEN, 2);
        if (rc) {
            joyinside_log_err(TAG, "server finish send failed, rc = %d", rc);
        }
    }
}

static void ecdh_client_finish_recv(jd_gatt_tls_channel_t *channel, const uint8_t *data, size_t len)
{
    joyinside_log_info(TAG, "");
    uint8_t recv_random[RANDOM_LEN];
    uint8_t code;

    if (g_user_oob_type == GATT_TLS_OOB_TYPE_OUTPUT_NUMBER &&
        g_user_oob_type == GATT_TLS_OOB_TYPE_OUTPUT_ALPHANUMERICS &&
        g_output_stop_cb) {
        g_output_stop_cb();
    }

    int rc = upper_tls_decrypt(&channel->cipher, data, len, recv_random);
    if (rc == 0) {
        if (!memcmp(recv_random, channel->server_random, RANDOM_LEN)) {
            channel->state = HANDSHAKE_STATE_FINISHED;
            code = HANDSHAKE_STATUS_SUCCESS;
        } else {
            joyinside_log_err(TAG, "loacal random check failed");
            code = HANDSHAKE_STATUS_SERVER_VERIFY_FAIL;
            channel->state = HANDSHAKE_STATE_INIT;
        }
    } else {
        code = HANDSHAKE_STATUS_SERVER_DECRYPT_FAIL;
        channel->state = HANDSHAKE_STATE_INIT;
        joyinside_log_err(TAG, "client finish decrypt failed, rc = %d", rc);
    }

    if (channel->ctx.handshake_status_cb) {
        channel->ctx.handshake_status_cb(channel->conn_id, code);
    }
    ecdh_server_finish_send(channel, code);
}

static void ecdh_handshake_data_recv(jd_gatt_tls_channel_t *channel, const uint8_t *data, size_t len)
{
    uint8_t msg_type = data[0];
    switch (msg_type) {
    case UPPER_TRANS_MSG_ECDH_CLIENT_HELLO:
        if (channel->state != HANDSHAKE_STATE_INIT) {
            joyinside_log_warn(TAG, "recv ecdh client hello msg, but current state is %d, restart handshake", channel->state);
            if (channel->ctx.handshake_status_cb) {
                channel->ctx.handshake_status_cb(channel->conn_id, HANDSHAKE_STATUS_RESTART);
            }
        }

        if (channel->ctx.role == GATT_TLS_ROLE_SERVER &&
            len == UPPER_MSG_TYPE_LEN + PUBKEY_LEN + RANDOM_LEN) {
            ecdh_client_hello_recv(channel, data + UPPER_MSG_TYPE_LEN, data + UPPER_MSG_TYPE_LEN + PUBKEY_LEN);
        } else {
            joyinside_log_err(TAG, "invalid ecdh client hello msg len %d", len);
        }
        break;

    case UPPER_TRANS_MSG_ECDH_CLIENT_FINISH:
        if (channel->state == HANDSHAKE_STATE_RECV_HELLO) {
            if (channel->ctx.role == GATT_TLS_ROLE_SERVER &&
                len == ENCYRPTED_UPPER_ADDITION_LEN + RANDOM_LEN) {
                ecdh_client_finish_recv(channel, data, len);
            } else {
                joyinside_log_err(TAG, "invalid client finish msg len %d", len);
            }
        } else {
            joyinside_log_err(TAG, "invalid state, recv client finish msg, but current state is %d", channel->state);
        }
        break;

    default:
        break;
    }
}

static inline void jd_gatt_tls_app_data_recv(jd_gatt_tls_channel_t *channel, const uint8_t *data, size_t len)
{
    channel->ctx.recv_cb(channel->conn_id, data, len);
}

static bool is_unencrypted_app_msg(uint8_t cmd)
{
    if (cmd == JD_DEV_MODEL_CMD_FACTORY_TEST_CMD ||
        cmd == JD_DEV_MODEL_CMD_FACTORY_TEST_STATUS) {
        return true;
    }
    return false;
}

void upper_trans_recv(int conn_id, const uint8_t *data, size_t len)
{
    joyinside_log_info(TAG, "conn id: %d, recv(%d):", conn_id, len);
    joyinside_log_printf_hex(JOYINSIDE_LOG_LEVEL_DEBUG, (void *)data, len);
    jd_gatt_tls_channel_t *channel = get_gatt_tls_channel(conn_id);
    if (!channel) {
        joyinside_log_warn(TAG, "can not find avaliable channel");
        return;
    }

    uint8_t upper_msg_type = data[0];
    if (UPPER_TRANS_MSG_APP_DATA == upper_msg_type) {
        if (channel->state == HANDSHAKE_STATE_FINISHED) {
            size_t decrypt_len = len - ENCYRPTED_UPPER_ADDITION_LEN;
            uint8_t *decrypt_buf = malloc(decrypt_len);
            if (!decrypt_buf) {
                joyinside_log_err(TAG, "OOM at %s:%d", __func__, __LINE__);
                return;
            }

            int rc = upper_tls_decrypt(&channel->cipher, data, len, decrypt_buf);
            if (rc == 0) {
                jd_gatt_tls_app_data_recv(channel, decrypt_buf, decrypt_len);
            } else {
                joyinside_log_err(TAG, "decrypt failed, rc = %d", rc);
            }
            free(decrypt_buf);
        } else {
            joyinside_log_err(TAG, "secure gatt channel has not beed established");
        }
    } else if (upper_msg_type == UPPER_TRANS_MSG_UNENCRYPTED_MSG) {
        uint8_t cmd = data[1];
        /* condition for enter unencrypted msg state
        1. in handshake init state
        2. recv unecrypted app msg  */
        if ((channel->state == HANDSHAKE_STATE_INIT && is_unencrypted_app_msg(cmd)) ||
            channel->state == HANDSHAKE_STATE_SKIPPED) {
            if (channel->ctx.handshake_status_cb) {
                channel->ctx.handshake_status_cb(channel->conn_id, HANDSHAKE_STATUS_SKIPPED);
            }
            channel->state = HANDSHAKE_STATE_SKIPPED;
            jd_gatt_tls_app_data_recv(channel, data + UPPER_MSG_TYPE_LEN, len - UPPER_MSG_TYPE_LEN);
        } else {
            joyinside_log_err(TAG, "invalid unencrypted msg type: %d", upper_msg_type);
        }
    } else if (channel->ctx.role == GATT_TLS_ROLE_SERVER &&
               (upper_msg_type == UPPER_TRANS_MSG_SECRET_CLIENT_HELLO || upper_msg_type == UPPER_TRANS_MSG_SECRET_CLIENT_FINISH)) {
        jd_gatt_server_tls_handshake_data_recv(channel, data, len);
    } else if (channel->ctx.role == GATT_TLS_ROLE_SERVER &&
               (upper_msg_type == UPPER_TRANS_MSG_ECDH_CLIENT_HELLO || upper_msg_type == UPPER_TRANS_MSG_ECDH_CLIENT_FINISH)) {
        ecdh_handshake_data_recv(channel, data, len);
#if GATT_TLS_CLIENT_SUPPORT
    } else if (channel->ctx.role == GATT_TLS_ROLE_CLIENT &&
               (upper_msg_type == UPPER_TRANS_MSG_SECRET_SERVER_HELLO || upper_msg_type == UPPER_TRANS_MSG_SECRET_SERVER_FINISH)) {
        jd_gatt_client_tls_handshake_data_recv(channel, data, len);
#endif
    } else {
        joyinside_log_err(TAG, "unknown upper transport msg type: %d for role: %d", upper_msg_type, channel->ctx.role);
    }
}

static int esp32_rng(uint8_t *dest, unsigned size) {
    if (dest == NULL) {
        return 0;
    }

    while (size > 0) {
        uint32_t random_val = esp_random();
        uint32_t bytes_to_copy = (size > 4) ? 4 : size;
        memcpy(dest, &random_val, bytes_to_copy);
        dest += bytes_to_copy;
        size -= bytes_to_copy;
    }
    return 1;
}

int jd_gatt_tls_init(void)
{
    joyinside_log_info(TAG, "jd_gatt_tls_init called - tracking memory allocation");

#ifdef USE_TINYCRYPT_LIB
    uECC_set_rng(esp32_rng);
    if (uECC_make_key(public_key, private_key, &curve_secp256r1) != TC_CRYPTO_SUCCESS) {
        joyinside_log_err(TAG, ">>> uECC_make_key failed");
    }
    return 0;
#elif defined USE_MBEDTLS_LIB
    int ret = 0;
    mbedtls_ecp_group grp;
    mbedtls_mpi d;           // 私钥
    mbedtls_ecp_point Q;     // 公钥点
    mbedtls_entropy_context entropy;
    mbedtls_ctr_drbg_context ctr_drbg;
    const char *pers = "ecc_keygen_example";
    size_t olen; // 用于接收输出长度

    joyinside_log_info(TAG, "jd_gatt_tls_init: allocating mbedtls contexts");
    mbedtls_ecp_group_init(&grp);
    mbedtls_mpi_init(&d);
    mbedtls_ecp_point_init(&Q);
    mbedtls_entropy_init(&entropy);
    mbedtls_ctr_drbg_init(&ctr_drbg);

    // 2. 初始化随机数生成器
    ret = mbedtls_ctr_drbg_seed(&ctr_drbg, mbedtls_entropy_func, &entropy,
                                (const unsigned char *)pers, strlen(pers));
    if (ret != 0) {
        joyinside_log_err(TAG, "mbedtls_ctr_drbg_seed err: %d", ret);
        goto cleanup;
    }

    // 3. 加载 secp256r1 曲线参数到密钥对结构中
    ret = mbedtls_ecp_group_load(&grp, MBEDTLS_ECP_DP_SECP256R1);
    if (ret != 0) {
        joyinside_log_err(TAG, "mbedtls_ecp_group_load err: %d", ret);
        goto cleanup;
    }

    // 4. 生成密钥对（私钥 d 和公钥点 Q）
    ret = mbedtls_ecp_gen_keypair(&grp, &d, &Q,
                                  mbedtls_ctr_drbg_random, &ctr_drbg);
    if (ret != 0) {
        joyinside_log_err(TAG, "mbedtls_ecp_gen_keypair err: %d", ret);
        goto cleanup;
    }

    // 5. 导出私钥 (32字节大端序)
    // 注意：确保 private_key 缓冲区至少有 mbedtls_mpi_size(&keypair.d) 字节
    ret = mbedtls_mpi_write_binary(&d, local_private_key, sizeof(local_private_key));
    if (ret != 0) {
        joyinside_log_err(TAG, "mbedtls_mpi_write_binary err: %d", ret);
        goto cleanup;
    }

    // 7. 导出公钥：将点Q写入二进制格式，然后去掉开头的0x04标识符
    unsigned char pub_buf[65]; // 65 = 1(标识符) + 32(X) + 32(Y)
    ret = mbedtls_ecp_point_write_binary(&grp, &Q,
                                         MBEDTLS_ECP_PF_UNCOMPRESSED,
                                         &olen, pub_buf, sizeof(pub_buf));
    if (ret != 0 || olen != 65 || pub_buf[0] != 0x04) {
        // 检查输出长度和格式是否正确
        ret = -1;
        joyinside_log_err(TAG, "mbedtls_ecp_point_write_binary err: %d", ret);
        goto cleanup;
    }
    // 拷贝X和Y坐标到输出缓冲区，跳过第一个字节(0x04)
    memcpy(local_public_key, pub_buf + 1, 64); // 64 = 32(X) + 32(Y)

    printf("ECC secp256r1 keypair generated and formatted successfully.\n");

cleanup:
    // 8. 清理资源
    mbedtls_ecp_group_free(&grp);
    mbedtls_mpi_free(&d);
    mbedtls_ecp_point_free(&Q);
    mbedtls_ctr_drbg_free(&ctr_drbg);
    mbedtls_entropy_free(&entropy);
    return ret;
#endif
}

int jd_gatt_tls_deinit(void)
{
    joyinside_log_info(TAG, "jd_gatt_tls_deinit: releasing mbedtls contexts and global keys");
    // 这里可以添加具体的mbedtls上下文释放逻辑
    // 由于原代码中mbedtls上下文是局部变量，主要泄漏可能来自全局密钥缓冲区
    memset(local_private_key, 0, sizeof(local_private_key));
    memset(local_public_key, 0, sizeof(local_public_key));
    joyinside_log_info(TAG, "jd_gatt_tls_deinit: global keys cleared");
    return 0;
}

int jd_gatt_tls_set_base_key(uint8_t key[KEY_LEN])
{
    memcpy(g_tls_base_key, key, KEY_LEN);
    return 0;
}

int jd_gatt_tls_set_user_salt(uint8_t *user_salt, size_t user_salt_len)
{
    return set_oob(user_salt, user_salt_len);
}

int jd_gatt_tls_set_oob_type(gatt_tls_oob_type_t oob_type)
{
    g_user_oob_type = oob_type;
    return 0;
}

int jd_gatt_tls_get_current_oob_type(void)
{
    return g_user_oob_type;
}

static int set_oob(const uint8_t *oob, size_t oob_len)
{
    if (!oob || oob_len == 0) {
        g_user_oob_len = 0;
        return 0;
    } else {
        memcpy(g_user_oob, oob, oob_len);
        g_user_oob_len = oob_len;
    }

    return 0;
}

int jd_gatt_tls_set_static_oob(const uint8_t *oob, size_t oob_len)
{
    return set_oob(oob, oob_len);
}

int jd_gatt_tls_connect(int conn_id, const gatt_tls_ctx_t *ctx)
{
    int rc = -1;
    jd_gatt_tls_channel_t *channel = NULL;

    if (!ctx ||
        !ctx->send_cb ||
        !ctx->recv_cb) {
        joyinside_log_err(TAG, "invalid parameter");
        goto exit;
    }

    for (int i = 0; i < CONFIG_MAX_CONNECTION_COUNT; i++) {
        if (!gatt_tls_channel[i].used) {
            channel = gatt_tls_channel + i;
            break;
        }
    }

    if (!channel) {
        joyinside_log_err(TAG, "can not find avaliable channel");
        goto exit;
    }

    memcpy(&channel->ctx, ctx, sizeof(*ctx));

    rc = lower_trans_open(conn_id, ctx->mtu, ctx->send_cb);
    if (rc) {
        goto exit;
    }

    channel->conn_id = conn_id;
    channel->used = true;
    channel->state = HANDSHAKE_STATE_INIT;

#if GATT_TLS_CLIENT_SUPPORT
    if (channel->ctx.role == GATT_TLS_ROLE_CLIENT) {
        client_hello_send(channel);
    }
#endif

exit:
    return rc;
}

int jd_gatt_tls_disconnect(int conn_id)
{
    jd_gatt_tls_channel_t *channel = get_gatt_tls_channel(conn_id);
    if (!channel) {
        joyinside_log_warn(TAG, "can not find avaliable channel");
        return -1;
    }

    joyinside_log_info(TAG, "jd_gatt_tls_disconnect: conn_id=%d", conn_id);
    lower_trans_close(conn_id);
    channel->used = false;

    if (channel->ctx.channel_destroyed_cb) {
        channel->ctx.channel_destroyed_cb(conn_id);
    }
    return 0;
}

int jd_gatt_tls_send(int conn_id, const uint8_t *data, size_t len)
{
    int rc = -1;
    uint8_t *ciphertext_pos;
    uint8_t cmd = data[0];

    joyinside_log_printf_hex(JOYINSIDE_LOG_LEVEL_DEBUG, data, len);
    // joyinside_log_info(TAG, "send data(%d): %s", len, bt_hex(data, len));

    jd_gatt_tls_channel_t *channel = get_gatt_tls_channel(conn_id);
    if (!channel) {
        joyinside_log_warn(TAG, "can not find avaliable channel");
        return -1;
    }

    size_t size = len + GATT_TLS_ADDITION_LEN;
    uint8_t *buf = malloc(size);
    if (!buf) {
        joyinside_log_err(TAG, "OOM at %s:%d", __func__, __LINE__);
        goto exit;
    }

    if (channel->state == HANDSHAKE_STATE_SKIPPED) {
        if (is_unencrypted_app_msg(cmd) ||
            cmd == JD_DEV_MODEL_CMD_ACK) { //ack can send for unencrypted app msg
            buf[TRANS_HEAD_LEN] = UPPER_TRANS_MSG_UNENCRYPTED_MSG;
            memcpy(buf + TRANS_HEAD_LEN + UNENCYRPTED_UPPER_HEAD_LEN, data, len);
            rc = lower_trans_send(conn_id, buf + TRANS_HEAD_LEN, len + UNENCYRPTED_UPPER_HEAD_LEN);
        }
    } else {
        ciphertext_pos = buf + TRANS_HEAD_LEN + UPPER_MSG_TYPE_LEN; //pointer to beginning of seq field
        if (channel->state == HANDSHAKE_STATE_FINISHED) {
            buf[TRANS_HEAD_LEN] = UPPER_TRANS_MSG_APP_DATA;
            rc = upper_tls_encrypt(&channel->cipher, data, len, ciphertext_pos);
            if (rc == 0) {
                rc = lower_trans_send(conn_id, buf + TRANS_HEAD_LEN, len + ENCYRPTED_UPPER_ADDITION_LEN);
            } else {
                joyinside_log_err(TAG, "app data encrypt failed, rc = %d", rc);
            }
        } else {
            joyinside_log_err(TAG, "secure gatt channel has not beed established");
        }
    }

exit:
    free(buf);
    return rc;
}

void jd_gatt_tls_recv(int conn_id, const uint8_t *data, size_t len)
{
    lower_trans_recv(conn_id, data, len);
}

int jd_gatt_tls_register_output_number_callback(output_number output_number_cb, output_stop output_stop_cb)
{
    g_output_number_cb = output_number_cb;
    g_output_stop_cb = output_stop_cb;
    return 0;
}

int jd_gatt_tls_register_output_string_callback(output_string output_string_cb, output_stop output_stop_cb)
{
    g_output_string_cb = output_string_cb;
    g_output_stop_cb = output_stop_cb;
    return 0;
}

int jd_gatt_tls_register_input_callback(notify_user_input input_cb)
{
    g_input_cb = input_cb;
    return 0;
}

int jd_gatt_tls_input_string(void *cipher_ctx, const char *str)
{
    if (!cipher_ctx || !str || strlen(str) > MAX_USER_OOB_LEN) {
        return -1;
    }

    jd_gatt_tls_channel_t *channel = (jd_gatt_tls_channel_t *)cipher_ctx;

    set_oob((uint8_t *)str, strlen(str));
    ecdh_server_hello_send(channel);
    ecdh_generate_session_cipher(channel);
    return 0;
}

int jd_gatt_tls_input_number(void *cipher_ctx, uint32_t num)
{
    if (!cipher_ctx) {
        return -1;
    }

    jd_gatt_tls_channel_t *channel = (jd_gatt_tls_channel_t *)cipher_ctx;

    char str[MAX_USER_OOB_LEN];
    sprintf(str, "%ld", num);
    set_oob((uint8_t *)str, strlen(str));
    ecdh_server_hello_send(channel);
    ecdh_generate_session_cipher(channel);
    return 0;
}

int jd_gatt_tls_input_key_push(void *cipher_ctx)
{
    if (!cipher_ctx) {
        return -1;
    }

    jd_gatt_tls_channel_t *channel = (jd_gatt_tls_channel_t *)cipher_ctx;

    set_oob(NULL, 0);
    ecdh_server_hello_send(channel);
    ecdh_generate_session_cipher(channel);
    return 0;
}

int jd_gatt_tls_finish()
{
    return 0;
}
