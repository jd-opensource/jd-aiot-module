/*
 * SPDX-FileCopyrightText: 2025-2026 JD.com, Inc.
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * This file is part of the JoyInside ESP32-S3 firmware.
 * See the LICENSE and NOTICE files in the project root for details.
 */

#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <strings.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"

#include "joyinside_log.h"
#include "joyinside_err.h"
#include "joyinside_time.h"
#include "joyinside_timer.h"
#include "audio.h"
#include "audio_message.h"

#include "ringbuf.h"

#include "esp_http_client.h"   // 有声书 MP3 拉流
#include "esp_crt_bundle.h"    // https(360buyimg) TLS 用 IDF 内置证书 bundle

#include "joyinside_book.h"

#include "joyinside_global.h"

#include "board.h"

#define BOOK_PING_TIMEOUT (2*1000)

struct book_info {
    char *id;
    char *chapter_id;
    char *url;
    int total_length;
    uint64_t play_start_time;   //ms
    uint64_t play_end_time;
    audio_message_t *msg;

    ringbuf_handle_t rb;
    bool running;

    int file_download_len;
    int file_play_len;
    int file_total_len;

    EventGroupHandle_t event;

    bool in_process;

    joyinside_timer_t *ping_timer;
};

#define BOOK_EVENT_PLAY_BIT         (1 << 0)
#define BOOK_EVENT_DOWNLOAD_BIT     (1 << 1)

static struct book_info *_g_book = NULL;

#define BOOK_RB_SIZE (1024*1024)

int audio_book_play(audio_message_t *msg, char *id, char *chapter_id, char *audio_url, int total_length, int progress)
{
    if (!_g_book) {
        return -1;
    }
    _g_book->msg = msg;

    bool n = true;
    if (_g_book->id && id && 
        _g_book->chapter_id && chapter_id &&
        _g_book->url && audio_url &&
        (strcmp(_g_book->id, id) == 0) && 
        (strcmp(_g_book->chapter_id, chapter_id) == 0) &&
        (strcmp(_g_book->url, audio_url) == 0)
    ) {
        n = false;
    } 
    if (n) {
        joyinside_book_play_stop();
        joyinside_book_download_stop();        
        rb_reset(_g_book->rb);
        _g_book->file_download_len = 0;
        _g_book->file_total_len = 0;
        _g_book->file_play_len = 0;
        if (_g_book->id) {
            free(_g_book->id);
        }
        if (_g_book->chapter_id) {
            free(_g_book->chapter_id);
        }
        if (_g_book->url) {
            free(_g_book->url);
        }
        _g_book->id = id?strdup(id):NULL;
        _g_book->chapter_id = chapter_id?strdup(chapter_id):NULL;
        _g_book->url = audio_url?strdup(audio_url):NULL;

        joyinside_log_info("Start to play: %s-%s, at: %s", 
                        _g_book->id?_g_book->id:"NULL",
                        _g_book->chapter_id?_g_book->chapter_id:"NULL", 
                        _g_book->url?_g_book->url:"NULL"
                    );

    } else {
        if (_g_book->file_play_len >= _g_book->file_total_len) {
            _g_book->file_total_len = 0;
            _g_book->file_download_len = 0;
            _g_book->file_play_len = 0;
        }
    }
    if (progress == 0) {
        _g_book->file_play_len = 0;
    }
    _g_book->total_length = total_length;

    if (audio_message_book_play(_g_book->msg, _g_book->id, _g_book->chapter_id) != 0) {
        joyinside_log_err("audio_message_book_play send error.");
    }
    joyinside_book_download_start();
    joyinside_timer_reset(_g_book->ping_timer, BOOK_PING_TIMEOUT);
    //joyinside_book_play_start();   

    _g_book->in_process = true;

    return JOYINSIDE_ERR_OK;
}

int audio_book_stop()
{
     joyinside_log_debug(">>>joyinside book stop, send the stop messaget.");

    joyinside_book_download_stop();
    joyinside_book_play_stop();

    _g_book->in_process = false;
    joyinside_timer_stop(_g_book->ping_timer);
    
    char *chapter_id = _g_book->chapter_id;
    char *id = _g_book->id;

    if (_g_book->play_end_time == 0) {
        _g_book->play_end_time = joyinside_get_timestamp_ms();
    }

    int progress = (_g_book->play_end_time - _g_book->play_start_time) / 1000 ;
    if (progress > _g_book->total_length) {
        progress = _g_book->total_length;
    }
    bool finish = false;
    if (_g_book->file_play_len != 0 && _g_book->file_total_len != 0 && 
        _g_book->file_play_len == _g_book->file_total_len) {
        finish = true;
    }

    if (audio_message_book_stop(_g_book->msg, id, chapter_id, progress, finish) != 0) {
        joyinside_log_err("audio_message_book_stop send error.");
    }
    rb_reset(_g_book->rb);
    _g_book->play_start_time = _g_book->play_end_time = 0;

    return 0;
}

int audio_wakeup_book_continue()
{
    if (_g_book->file_play_len != 0 && _g_book->file_total_len != 0 && 
        _g_book->file_play_len == _g_book->file_total_len) {
        //play end, do nothing
        return 0;
    }
    joyinside_book_download_start();
    joyinside_book_play_start();

    return 0;
}


void joyinside_book_download_start()
{
    if (_g_book && _g_book->event) {
        joyinside_log_debug(">>>>>> Set the download bits.");
        xEventGroupSetBits(_g_book->event, BOOK_EVENT_DOWNLOAD_BIT);
    }
    return;
}

void joyinside_book_download_stop()
{
    if (_g_book && _g_book->event) {
        xEventGroupClearBits(_g_book->event, BOOK_EVENT_DOWNLOAD_BIT);
    }
    return;
}

bool joyinside_book_is_download()
{
    if (!_g_book || !_g_book->event) {
        return false;
    }
    EventBits_t bits = xEventGroupGetBits(_g_book->event);
    if ((bits & BOOK_EVENT_DOWNLOAD_BIT) != 0) {
        return true;
    }
    return false;
}

#define BOOK_DL_READ_BUF   (4*1024)
static void book_download_task(void *args)
{
    char *buf = malloc(BOOK_DL_READ_BUF);
    if (!buf) {
        joyinside_log_err("OOM at alloc %d", BOOK_DL_READ_BUF);
        vTaskDeleteWithCaps(NULL);
        return;
    }
    int ret = -1, retry_count = 0;
    uint64_t st = 0, tt = 0, et = 0;
    esp_http_client_config_t cfg = {
            .url               = NULL,
            .timeout_ms        = 15000,
            .buffer_size       = BOOK_DL_READ_BUF,
            .crt_bundle_attach = esp_crt_bundle_attach,    // 用 IDF 证书 bundle 校验 https(360buyimg)
            .keep_alive_enable = false,                    // 每段一条连接
        };
    while(_g_book->running) {

        xEventGroupWaitBits(_g_book->event, 
                BOOK_EVENT_DOWNLOAD_BIT, pdFALSE, pdFALSE, portMAX_DELAY);
        
        joyinside_log_debug("Start to download file: %s.", _g_book->url?_g_book->url:"NULL");
        if (!_g_book->url) {
            joyinside_log_err("Not find the download url, clear the download bits.");
            xEventGroupClearBits(_g_book->event, BOOK_EVENT_DOWNLOAD_BIT);
            continue;
        }
        cfg.url = _g_book->url;

        ret = -1;
        retry_count = 0;
        st = joyinside_get_timestamp_ms();
        joyinside_log_info("book download start(%d): %s.", _g_book->file_play_len, _g_book->url?_g_book->url:"NULL");

        rb_reset(_g_book->rb);
        _g_book->file_download_len = _g_book->file_play_len;

    retry:
        esp_http_client_handle_t client = esp_http_client_init(&cfg);    
        if (_g_book->file_download_len > 0) {
            char range[40];
            snprintf(range, sizeof(range), "bytes=%ld-", _g_book->file_download_len);
            esp_http_client_set_header(client, "Range", range);
        }

        if (esp_http_client_open(client, 0) != ESP_OK) {
            joyinside_log_warn("esp_http_client_open failed.");
            goto cleanup;
        }

        int64_t clen = esp_http_client_fetch_headers(client);

        int status = esp_http_client_get_status_code(client);
        if (status < 200 || status >= 300) {
            joyinside_log_warn("<BOOK-NET> http status=%d (from=%ld)", status, _g_book->file_download_len);
            goto cleanup;
        }

        // ★续传必须命中 206: 服务端忽略 Range 从头发(200)会与已下字节错位, 判失败让外层放弃。
        if (_g_book->file_download_len > 0 && status != 206) {
            joyinside_log_warn("<BOOK-NET> resume expected 206 but got %d, abort", status);
            goto cleanup;
        }

        //int64_t clen = esp_http_client_fetch_headers(client);
        if (clen <= 0) {   // 无 Content-Length(chunked/未知): 判失败
            joyinside_log_warn("<BOOK-NET> no Content-Length (clen=%lld), abort", (long long)clen);
            goto cleanup;
        }
        if (_g_book->file_total_len <= 0) {
            _g_book->file_total_len = clen;
        }

        int r = 0, wl = 0;
        while ( _g_book->running  && _g_book->file_download_len < _g_book->file_total_len) {
            EventBits_t dbits = xEventGroupGetBits(_g_book->event);
            if ((dbits & BOOK_EVENT_DOWNLOAD_BIT) == 0) {
                joyinside_log_info("Book download stop.");
                ret = 0;
                break;
            }
            r = esp_http_client_read(client, buf, BOOK_DL_READ_BUF);
            if (r < 0) { 
                joyinside_log_err(">>>>read error.");
                goto cleanup;                       // 读错误/超时
            } else if (r == 0) {                                  // 连接结束: 数据齐=干净下完; 否则=中途断开
                ret = esp_http_client_is_complete_data_received(client) ? 0 : -1;
                break;
            } else {
                wl = 0;
                while (wl < r) {
                    ret = rb_write(_g_book->rb, buf + wl, r - wl, pdMS_TO_TICKS(30));
                    if (ret > 0) {
                        wl += ret;
                    } else if (ret == RB_TIMEOUT) {
                        joyinside_log_debug(">>book write ringbuffer timeout.");
                        continue;
                    } else if (ret == 0) {
                        joyinside_log_debug("Not buffer in the ringbuffer, wait 300ms.");
                        vTaskDelay(pdMS_TO_TICKS(300));
                        continue;
                    } else {
                        break;
                    } 
                }
                if (wl != r) {
                    joyinside_log_warn("book write ringbuffer error, need write: %d, but realy write %d", r, wl);
                    ret = -1;
                    break;
                } else {
                    _g_book->file_download_len += r;
                    if (_g_book->file_download_len >= clen/2||
                        _g_book->file_download_len >= BOOK_RB_SIZE/3) {
                            joyinside_book_play_start();
                    }
                    if (_g_book->file_download_len % (1024*100) == 0) {
                        uint64_t tt = joyinside_get_timestamp_ms();
                        joyinside_log_debug(">>>>>>>>> downlaod: total: %d, cur: %d, speed: %.2f KB/s", 
                            _g_book->file_total_len, _g_book->file_download_len, (_g_book->file_download_len/1024.0)/((tt-st)/1000.0));
                    }
                }
            }
        }
        joyinside_log_debug("book downlaod end.");

    cleanup:
        joyinside_log_debug("book downlaod task cleanup.");

        esp_http_client_close(client);
        esp_http_client_cleanup(client);
        
        if ( ret != 0 && _g_book->file_download_len != _g_book->file_total_len && retry_count ++ < 3) {
            joyinside_log_warn("book mp3 not download all data(%d/%d), retry(%d).", 
                _g_book->file_download_len, _g_book->file_total_len, retry_count);
            goto retry;
        }
        rb_done_write(_g_book->rb);    
        joyinside_log_debug("downlaod task end.");
        uint64_t et = joyinside_get_timestamp_ms();

        joyinside_log_info(" book download end time: %dms, speed: %.2f KB/s", et-st, (_g_book->file_download_len/1024.0)/((et-st)/1000.0));
        xEventGroupClearBits(_g_book->event, BOOK_EVENT_DOWNLOAD_BIT);
    }
    free(buf);
    vTaskDeleteWithCaps(NULL);
    return;

}

void joyinside_book_play_start()
{
    if (_g_book && _g_book->event) {
        xEventGroupSetBits(_g_book->event, BOOK_EVENT_PLAY_BIT);
    }
    return;
}

void joyinside_book_play_stop()
{
    if (_g_book && _g_book->event) {
        xEventGroupClearBits(_g_book->event, BOOK_EVENT_PLAY_BIT);
        rb_reset(_g_book->rb);
    }
    return;
}

bool joyinside_book_is_playing()
{
   if (!_g_book || !_g_book->event) {
        return false;
    }
    EventBits_t bits = xEventGroupGetBits(_g_book->event);
    if ((bits & BOOK_EVENT_PLAY_BIT) != 0) {
        return true;
    }
    return false;
}

bool joyinside_book_is_process()
{
    return _g_book?_g_book->in_process:false;
}

extern int joyinside_cloud_tts_rb_size();

static void book_audio_play_task(void *)
{
#define BUF_SIZE 512
    char *buf = malloc(BUF_SIZE);
    if (!buf) {
        joyinside_log_err("OOM at alloc buf in book play task.");
        vTaskDeleteWithCaps(NULL);
        return;
    }
    int rlen = 0, play_count = 0;
    while( _g_book->running ) {
        xEventGroupWaitBits(_g_book->event, 
                BOOK_EVENT_PLAY_BIT, pdFALSE, pdFALSE, portMAX_DELAY);        
        memset(buf, 0x00, BUF_SIZE);
        if (joyinside_cloud_tts_rb_size() > 4) {
            vTaskDelay(pdMS_TO_TICKS(20));
            continue;
        }

        rlen = rb_read(_g_book->rb, buf, BUF_SIZE, pdMS_TO_TICKS(30));
        if (rlen > 0) {
            if (_g_book->play_start_time <= 0) {
                _g_book->play_start_time = joyinside_get_timestamp_ms();
                _g_book->play_end_time = 0;
            }
            if (audio_enable_get() && speaker_enable_get()) {
                board_enable_output(true);
            }
            app_audio_play((uint8_t *)buf, rlen);
            _g_book->file_play_len += rlen;
            if ((_g_book->file_play_len % (1024*100)) == 0 || rlen != BUF_SIZE) {
                joyinside_log_debug("audio book play count: %d", _g_book->file_play_len);
            }
            if (_g_book->file_play_len == _g_book->file_total_len) {
                _g_book->play_end_time = joyinside_get_timestamp_ms();
                xEventGroupClearBits(_g_book->event, BOOK_EVENT_PLAY_BIT);
                audio_book_stop();
                joyinside_log_debug(">>>>>> audio book play end. mute the speaker output.");
                board_enable_output(false);
            } 
        } else {
            if (rb_bytes_filled(_g_book->rb) <= 0) {
                xEventGroupClearBits(_g_book->event, BOOK_EVENT_PLAY_BIT);
            } else {
                joyinside_log_debug(">>>>>>>>>> rb_bytes_filled(_g_book->rb): %d", rb_bytes_filled(_g_book->rb));
            }
        }
    }
    joyinside_log_err("joyinside book play task stop.");
    vTaskDeleteWithCaps(NULL);
    return;
}

int joyinside_book_finish()
{
    if (!_g_book) {
        return JOYINSIDE_ERR_NOT_INIT;
    }
    _g_book->running = false;
    rb_destroy(_g_book->rb);

    vEventGroupDelete(_g_book->event);

    if (_g_book->ping_timer) {
        joyinside_timer_free(_g_book->ping_timer);
    }
    free(_g_book);
    return JOYINSIDE_OK;
}

static void joyinside_ping_timer_func(joyinside_timer_t *t, void *arg)
{
    if (!joyinside_cloud_is_connected()) {
        joyinside_cloud_connect();
    } else {
        joyinside_book_ping();
    }
    joyinside_timer_reset(t, 2000);
}

int joyinside_book_init()
{   
    int ret = JOYINSIDE_OK;
    if (_g_book) {
        return JOYINSIDE_ERR_BUSY;
    }
    _g_book = heap_caps_malloc(sizeof(struct book_info), MALLOC_CAP_SPIRAM);
    if (!_g_book) {
        return JOYINSIDE_ERR_NO_MEM;
    }
    memset(_g_book, 0x00, sizeof(struct book_info));
    _g_book->running = true;
    _g_book->rb = rb_create(BOOK_RB_SIZE, 1);
    if (!_g_book->rb) {
        joyinside_log_err(">>Create book ringbuf error.\n");
        free(_g_book);
        ret = JOYINSIDE_ERR_NO_MEM;
        goto joyinside_book_init_end;
    }
    _g_book->event = xEventGroupCreate();
    if (!_g_book->event) {
        joyinside_log_err("afe_event create error.");
        ret = JOYINSIDE_ERR_NO_MEM;
        goto joyinside_book_init_end;
    }

    _g_book->ping_timer = joyinside_timer_create("book_p", 0, joyinside_ping_timer_func, NULL);
    if (!_g_book->ping_timer) {
        joyinside_log_err("book ping timer create error.");
        ret = JOYINSIDE_ERR_NO_MEM;
        goto joyinside_book_init_end;
    }

    xTaskCreatePinnedToCoreWithCaps(book_audio_play_task, 
        "book_p", 4 * 1024, NULL, 5, NULL, 1, MALLOC_CAP_SPIRAM);

    xTaskCreatePinnedToCoreWithCaps(book_download_task, 
        "book_d", 16 * 1024, NULL, 5, NULL, 1, MALLOC_CAP_SPIRAM);

joyinside_book_init_end:
    if (ret != JOYINSIDE_OK) {
        joyinside_book_finish();
    }
    return ret;
}