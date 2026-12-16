/*
 * SPDX-FileCopyrightText: 2025-2026 JD.com, Inc.
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * This file is part of the JoyInside ESP32-S3 firmware.
 * See the LICENSE and NOTICE files in the project root for details.
 */

#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <stdbool.h>
#include <unistd.h>

#include "joyinside_err.h"
#include "joyinside_log.h"
#include "joyinside_time.h"

#include "esp_cron.h"

#include "joyinside.h"

#include "audio.h"

#include "object_model.h"
#include "module_spec.h"
#include "wifi_manager.h"
#include "cloud.h"
#include "joyinside_global.h"
#include "board.h"

#define ARALRM_JOB_FILE_DIR "/v/a"
#define ALARM_JOB_MAX 24
#define ALARM_SCHEDULE_MAX 32

#define ALARM_FILE_PLAY_MAX_TIMES       300
#define ALARM_FILE_PLAY_CHUNK_SIZE      512

extern const uint8_t alarm_mp3_start[] asm("_binary_alarm_mp3_start");
extern const uint8_t alarm_mp3_end[]   asm("_binary_alarm_mp3_end");

typedef enum {
    ALARM_PLAY_MODE_SYSTEM_RINGTONE = 0,
    ALARM_PLAY_MODE_VOICE_REMINDER,
}alarm_play_mode_t;

typedef enum {
    ALARM_TIME_MODE_FIXED = 1,
    ALARM_TIME_MODE_INTERVAL = 2,
}alarm_time_mode_t;

typedef struct alarm_job {
    int index;
    cron_job *cron;
    char schedule[ALARM_SCHEDULE_MAX];
    bool enable;
    bool used;
    alarm_play_mode_t play_mode;
    alarm_time_mode_t time_mode;    
    int _alarm_text_len;
    char *_alarm_text;
}alarm_job_t;

typedef struct _alarm {
    alarm_job_t jobs[ALARM_JOB_MAX];
    bool play_flag;
}alarm_t;

static alarm_t *_g_alarm = NULL;

char *alarm_job_get_schedule(int job_index)
{
    return _g_alarm?(_g_alarm->jobs[job_index]).schedule:NULL;
}

bool alarm_job_get_enable(int job_index)
{
    return _g_alarm?(_g_alarm->jobs[job_index]).enable:false;
}

char *alarm_job_get_text(int job_index)
{
    return _g_alarm?(_g_alarm->jobs[job_index])._alarm_text:NULL;
}

bool alarm_job_get_used(int job_index)
{
    return _g_alarm?(_g_alarm->jobs[job_index]).used:false;
}

int alarm_job_get_mode(int job_index)
{
    return _g_alarm?(_g_alarm->jobs[job_index]).time_mode:0;
}

int alarm_job_get_play_mode(int job_index)
{
    return _g_alarm?(_g_alarm->jobs[job_index]).play_mode:0;
}

void alarm_play_stop()
{
    if (!_g_alarm) {
        return;
    }
    if (!_g_alarm->play_flag) {
        return;
    }

    _g_alarm->play_flag = false;
    app_audio_play_reset();
    return;
}
static void alarm_file_play()
{
    if (audio_enable_get() && speaker_enable_get()) {
        board_enable_output(true);
    }

    _g_alarm->play_flag = true;

    const int total = (int)(alarm_mp3_end - alarm_mp3_start);
    if (total <= 0) {
        joyinside_log_err("The embedded alarm file is empty.");
        _g_alarm->play_flag = false;
        return;
    }
    int play_times = 0;
    bool interrupted = false;
    bool feed_failed = false;
    int offset = 0;

    while (play_times < ALARM_FILE_PLAY_MAX_TIMES) {
        for (offset = 0; offset < total; ) {
            if (!_g_alarm->play_flag) {
                interrupted = true;
                break;
            }
            int chunk = total - offset;
            if (chunk > ALARM_FILE_PLAY_CHUNK_SIZE) {
                chunk = ALARM_FILE_PLAY_CHUNK_SIZE;
            }
            if (!app_audio_play((uint8_t *)(alarm_mp3_start + offset), chunk)) {
                joyinside_log_err("Feed the embedded alarm audio failed.");
                feed_failed = true;
                break;
            }
            offset += chunk;
        }
        if (interrupted || feed_failed) {
            break;
        }
        play_times++;
    }
    _g_alarm->play_flag = false;

    if (interrupted) {
        joyinside_log_info("Alarm file play interrupted after %d times.", play_times);
    } else if (feed_failed) {
        joyinside_log_err("Alarm file play aborted after %d times.", play_times);
        board_enable_output(false);
    } else {
        joyinside_log_info("Alarm file play finished %d times.", play_times);
        board_enable_output(false);
    }

    return;
}

static joyinside_err_t write_spec_job(alarm_job_t *job)
{
    if (!job) {
        return JOYINSIDE_ERR_INVALID_ARG;
    }   
    char path[64] = {0x00};
    snprintf(path, sizeof(path), "%s/alarm_%d.job", ARALRM_JOB_FILE_DIR, job->index);
    FILE *fp = fopen(path, "wb+");
    if (!fp) {
        joyinside_log_err("open file(%s) error(%d): %s", path, errno, strerror(errno));
        return JOYINSIDE_ERR_FAIL;
    }

    int ret = 0;
    ret = fwrite(job->schedule, sizeof(job->schedule), 1, fp);
    if (ret <= 0) {
        joyinside_log_err("write file(%s) schedule(%s) error(%d): %s", 
                path, job->schedule, errno, strerror(errno));
        ret = JOYINSIDE_ERR_FAIL;
        goto write_spec_job_end;
    }

    ret = fwrite((void *)&(job->enable), sizeof(job->enable), 1, fp);
    if (ret <= 0) {
        joyinside_log_err("write file(%s) enable(%s) error(%d): %s", 
                path, job->enable?"true":"false", errno, strerror(errno));
        ret = JOYINSIDE_ERR_FAIL;
        goto write_spec_job_end;
    }

    ret = fwrite((void *)&(job->used), sizeof(job->used), 1, fp);
    if (ret <= 0) {
        joyinside_log_err("write file(%s) used(%s) error(%d): %s", 
                path, job->used?"true":"false", errno, strerror(errno));
        ret = JOYINSIDE_ERR_FAIL;
        goto write_spec_job_end;
    }

    ret = fwrite((void *)&(job->play_mode), sizeof(job->play_mode), 1, fp);
    if (ret <= 0) {
        joyinside_log_err("write file(%s) play mode(%d) error(%d): %s", 
                path, job->play_mode, errno, strerror(errno));
        ret = JOYINSIDE_ERR_FAIL;
        goto write_spec_job_end;
    }

    ret = fwrite((void *)&(job->time_mode), sizeof(job->time_mode), 1, fp);
    if (ret <= 0) {
        joyinside_log_err("write file(%s) time_mode(%d) error(%d): %s", 
                path, job->time_mode, errno, strerror(errno));
        ret = JOYINSIDE_ERR_FAIL;
        goto write_spec_job_end;
    }

    ret = fwrite((void *)&(job->_alarm_text_len), sizeof(job->_alarm_text_len), 1, fp);
    if (ret <= 0) {
        joyinside_log_err("write file(%s) alarm text len(%d) error(%d): %s", 
                path, job->_alarm_text_len, errno, strerror(errno));
        ret = JOYINSIDE_ERR_FAIL;
        goto write_spec_job_end;
    }

    ret = fwrite(job->_alarm_text, job->_alarm_text_len, 1, fp);
    if (ret <= 0) {
        joyinside_log_err("write file(%s) alarm text(%d) error(%d): %s. (%s)", 
                path, job->_alarm_text_len, errno, strerror(errno), job->_alarm_text);
        ret = JOYINSIDE_ERR_FAIL;
        goto write_spec_job_end;
    }

    ret = 0;
write_spec_job_end:
    if (fp) {
        fclose(fp);
    }
    return ret;
}

static joyinside_err_t read_spec_job(int i, alarm_job_t *job)
{
    if (!job || i > ALARM_JOB_MAX || i < 0) {
        return JOYINSIDE_ERR_INVALID_ARG;
    }
    job->index = i;

    char path[64] = {0x00};
    snprintf(path, sizeof(path), "%s/alarm_%d.job", ARALRM_JOB_FILE_DIR, i);
    FILE *fp = fopen(path, "rb+");
    if (!fp) {
        joyinside_log_err("open file(%s) error(%d): %s", path, errno, strerror(errno));
        return JOYINSIDE_ERR_STORAGE;
    }
    
    int ret = 0;
    ret = fread(job->schedule, sizeof(job->schedule), 1, fp);
    if (ret <= 0) {
        joyinside_log_err("read file(%s) error(%d): %s", 
                path, errno, strerror(errno));
        ret = JOYINSIDE_ERR_FAIL;
        goto read_spec_job_end;
    }

    ret = fread((void *)&(job->enable), sizeof(job->enable), 1, fp);
    if (ret <= 0) {
        joyinside_log_err("read file(%s) enable(%s) error(%d): %s", 
                path, job->enable?"true":"false", errno, strerror(errno));
        ret = JOYINSIDE_ERR_FAIL;
        goto read_spec_job_end;
    }

    ret = fread((void *)&(job->used), sizeof(job->used), 1, fp);
    if (ret <= 0) {
        joyinside_log_err("read file(%s) used(%s) error(%d): %s", 
                path, job->used?"true":"false", errno, strerror(errno));
        ret = JOYINSIDE_ERR_FAIL;
        goto read_spec_job_end;
    }

    ret = fread((void *)&(job->play_mode), sizeof(job->play_mode), 1, fp);
    if (ret <= 0) {
        joyinside_log_err("read file(%s) play mode(%d) error(%d): %s", 
                path, job->play_mode, errno, strerror(errno));
        ret = JOYINSIDE_ERR_FAIL;
        goto read_spec_job_end;
    }

    ret = fread((void *)&(job->time_mode), sizeof(job->time_mode), 1, fp);
    if (ret <= 0) {
        joyinside_log_err("read file(%s) time_mode(%d) error(%d): %s", 
                path, job->time_mode, errno, strerror(errno));
        ret = JOYINSIDE_ERR_FAIL;
        goto read_spec_job_end;
    }

    ret = fread((void *)&(job->_alarm_text_len), sizeof(job->_alarm_text_len), 1, fp);
    if (ret <= 0) {
        joyinside_log_err("read file(%s) alarm text len(%d) error(%d): %s", 
                path, job->_alarm_text_len, errno, strerror(errno));
        ret = JOYINSIDE_ERR_FAIL;
        goto read_spec_job_end;
    }
    if (job->_alarm_text_len > 0) {
        job->_alarm_text = heap_caps_malloc(job->_alarm_text_len+1, MALLOC_CAP_SPIRAM);
        if (!job->_alarm_text) {
            joyinside_log_err("OOM at alloc alarm text(%d).", job->_alarm_text_len);
            ret = JOYINSIDE_ERR_NO_MEM;
            goto read_spec_job_end;
        }
        memset(job->_alarm_text, 0x00, job->_alarm_text_len+1);
        ret = fread(job->_alarm_text, job->_alarm_text_len, 1, fp);
        if (ret <= 0) {
            joyinside_log_err("read file(%s) alarm text(%d) error(%d): %s. (%s)", 
                    path, job->_alarm_text_len, errno, strerror(errno), job->_alarm_text);
            ret = JOYINSIDE_ERR_FAIL;
            goto read_spec_job_end;
        }
    }

    joyinside_log_debug("job index: %d, alarm_text: %s", job->index, job->_alarm_text?job->_alarm_text:"NULL");

    ret = JOYINSIDE_ERR_OK;
read_spec_job_end:
    if (fp) {
        fclose(fp);
    }
    if (ret != JOYINSIDE_ERR_OK) {
        if (job->_alarm_text) {
            heap_caps_free(job->_alarm_text);
            //job->_alarm_text = NULL;
        }
        memset(job, 0x00, sizeof(alarm_job_t));
        job->enable = false;
    }
    return ret;
}

static void default_alarm_remind(void)
{
    system_time_t time;
    system_time_get(&time);
    char buf[64] = {0};
    snprintf(buf, sizeof(buf), "现在是北京时间:%d年%d月%d日， %d时%d分, 请注意日程安排", time.year, time.month, time.day, time.hour, time.second);
    joyinside_cloud_text_to_speech(buf);
    return ;
}

extern void audio_chat_exit(int);

static void cron_job_trigger_callback(cron_job *job)
{
    alarm_job_t *alarm_job = (alarm_job_t *)(job->data);
    joyinside_log_debug("job %d triggered at %lld\n", alarm_job->index,
                        (long long)(esp_timer_get_time() / 1000));
    
    int ret = 0;

    if (alarm_job->play_mode == ALARM_PLAY_MODE_SYSTEM_RINGTONE) {
        audio_chat_exit(-1);
        alarm_file_play();
    } else {
        if (!wifi_manager_is_connected() || !joyinside_iot_cloud_is_connected()) {
            alarm_file_play();
            return;
        }
        if (joyinside_cloud_is_connected()) {
            audio_chat_exit(-1);
            if (alarm_job->_alarm_text_len > 0) {
                joyinside_cloud_text_to_speech(alarm_job->_alarm_text);
            } else {
                default_alarm_remind();
            }            
        } else {
            ret = joyinside_cloud_connect();
            if (ret != JOYINSIDE_ERR_OK) {
                joyinside_log_err("Joyinside cloud connect error(%d), drop this times.", ret);
                return;
            }
        #define WAIT_MAX_MS (10*1000)   //10s
        #define WAIT_ONCE_MS (500)
            int wait_ms = 0;
            while(wait_ms < WAIT_MAX_MS) {
                if (joyinside_cloud_is_connected()) {
                    if (alarm_job->_alarm_text_len > 0) {
                        joyinside_cloud_text_to_speech(alarm_job->_alarm_text);
                    } else {
                        default_alarm_remind();
                    }   
                    break;
                }
                vTaskDelay(pdMS_TO_TICKS(WAIT_ONCE_MS));
                wait_ms += WAIT_ONCE_MS;
            }
        }
    }
    if (!alarm_job->used) {
        alarm_job->used = true;
        write_spec_job(alarm_job);
        //Spec notify
        int piid = alarm_job->index + SRV_ALARM_PROP_ALARM_1_ID;
        service_alarm_change(1, &piid);
    }
}

static joyinside_err_t ___alarm_job_cron_option(int index)
{
    if (index >= ALARM_JOB_MAX || index < 0) {
        joyinside_log_err("cron option index invalid: %d", index);
        return JOYINSIDE_ERR_INVALID_ARG;
    }
    int ret = JOYINSIDE_OK;
    alarm_job_t *job = &(_g_alarm->jobs[index]);
    
    if (!job->cron && job->enable) {
        //1. 没有创建过，但需要使能
        job->cron = cron_job_create(job->schedule, 
                    cron_job_trigger_callback, (void *)job);
        if (!job->cron) {
            joyinside_log_err("cron_job_create error.");
            ret = JOYINSIDE_ERR_FAIL;
        }
    } else if (job->cron && !job->enable) {
        //2. 创建过，但需要停止使能
        cron_job_destroy(job->cron);
        job->cron = NULL; // 避免"禁用后再次使能"时对已释放指针二次 destroy
    } else if (job->cron && job->enable) {
        //3. 创建过，但需要使能
        cron_job_destroy(job->cron);
        job->cron = cron_job_create(job->schedule, 
                cron_job_trigger_callback, (void *)job);
        if (!job->cron) {
            joyinside_log_err("cron_job_create in no schedule error.");
            ret = JOYINSIDE_ERR_FAIL;
        }
    }  /* else if (!job->cron && !job->enable) {
        //4 没有创建过，也不便能的情况
        此情况不需要处理
    }
    */
    return ret;
}

joyinside_err_t cron_alarm_job_modify(int index, 
                                        char *schedule,
                                        bool enable,
                                        bool used,
                                        uint8_t play_mode,
                                        uint8_t time_mode,
                                        int _alarm_text_len,
                                        char *_alarm_text)
{
    if (index >= ALARM_JOB_MAX || index < 0) {
        joyinside_log_err("cron job modify index invalid.");
        return JOYINSIDE_ERR_INVALID_ARG;
    }
    if (enable && !schedule) {
        joyinside_log_err("cron job not find the schedule.");
        return JOYINSIDE_ERR_INVALID_ARG;
    }
    joyinside_log_debug("alarm job index = %d", index);
    alarm_job_t *job = &(_g_alarm->jobs[index]);
    memset(job->schedule, 0x00, sizeof(job->schedule));
    if (schedule) {
        strncpy(job->schedule, schedule, sizeof(job->schedule));
    }

    job->index = index;
    job->enable = enable;
    job->used = used;
    job->play_mode = play_mode;
    job->time_mode = time_mode;
    if (job->_alarm_text) {
        heap_caps_free(job->_alarm_text);
        job->_alarm_text = NULL;
    }
    if (_alarm_text_len > 0 && _alarm_text) {
        job->_alarm_text = (char *)heap_caps_malloc(_alarm_text_len + 1, MALLOC_CAP_SPIRAM);
        if (!job->_alarm_text) {
            joyinside_log_err("OOM at alloc alarm text buffer(%d)", _alarm_text_len);
            return JOYINSIDE_ERR_NO_MEM;
        }
        memset(job->_alarm_text, 0x00, _alarm_text_len + 1);
        strncpy(job->_alarm_text, _alarm_text, _alarm_text_len);
        job->_alarm_text_len = _alarm_text_len;
    }

    int ret = ___alarm_job_cron_option(index);
    if (ret != JOYINSIDE_OK) {
        joyinside_log_err("___alarm_job_cron_option failed");
        return ret;
    }

    ret = write_spec_job(job);
    if (ret != JOYINSIDE_OK) {
        joyinside_log_err("Save the alarm to file error.");
    }

    return ret;
}

joyinside_err_t cron_alarm_init()
{
    int i = 0;
    struct stat st = {0x00};     
    if (stat(ARALRM_JOB_FILE_DIR, &st) == 0) {
        if (!S_ISDIR(st.st_mode)) {
            unlink(ARALRM_JOB_FILE_DIR);
        }
    }

    if (stat(ARALRM_JOB_FILE_DIR, &st) != 0) {
        mkdir(ARALRM_JOB_FILE_DIR, 0755);
    }

    _g_alarm = (alarm_t *)heap_caps_malloc(sizeof(alarm_t), MALLOC_CAP_SPIRAM);
    if (!_g_alarm) {
        joyinside_log_err("OOM at allobc alarm job global infomation.");
        return JOYINSIDE_ERR_NO_MEM;
    }
    memset(_g_alarm, 0x00, sizeof(alarm_t));
    _g_alarm->play_flag = false;

    for (i = 0; i < ALARM_JOB_MAX; i ++) {
        _g_alarm->jobs[i].index = i;
        read_spec_job(i, &(_g_alarm->jobs[i]));
        ___alarm_job_cron_option(i);
    }

    cron_start();

    return JOYINSIDE_OK;
}

joyinside_err_t cron_alarm_deinit()
{
    int i = 0;
    cron_stop();
    cron_job_clear_all();

    for (i = 0; i < ALARM_JOB_MAX; i ++) {
        #if 0
        if ((_g_alarm->jobs[i]).cron) {
            cron_job_destroy((_g_alarm->jobs[i]).cron);
            (_g_alarm->jobs[i]).cron = NULL;
        }
        #endif
        if ((_g_alarm->jobs[i])._alarm_text) {
            if ((_g_alarm->jobs[i])._alarm_text) {
                heap_caps_free((_g_alarm->jobs[i])._alarm_text);
                (_g_alarm->jobs[i])._alarm_text = NULL;
            }
        }
    }

    return JOYINSIDE_OK;
}

joyinside_err_t cron_alarm_file_remove_all()
{
    int i;
    for (i = 0; i < ALARM_JOB_MAX; i ++) {
        char path[64] = {0x00};
        snprintf(path, sizeof(path), "%s/alarm_%d.job", ARALRM_JOB_FILE_DIR, i);
        unlink(path);
    }
    return JOYINSIDE_OK;
}