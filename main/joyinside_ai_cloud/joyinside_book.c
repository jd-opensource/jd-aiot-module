#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <strings.h>


#include "joyinside_log.h"
#include "joyinside_err.h"
#include "joyinside_time.h"
#include "joyinside_timer.h"
#include "audio.h"
#include "audio_message.h"

struct book_info {
    char *id;
    char *chapter_id;
    char *url;
    joyinside_timer_t *timer;
    uint64_t start_time;   //ms
    audio_message_t *msg;
};

#define BOOK_PING_TIMEOUT (2*1000)

static struct book_info *_g_book = NULL;

extern int joyinside_book_ping();
extern void set_chat_timer(bool);
extern int audio_book_stop();

static void book_play_timer_func(joyinside_timer_t *timer, void *ptr)
{
    joyinside_book_ping();
    set_chat_timer(true);
    

    audio_play_state_t state =  app_audio_mp3_state();
    if (state != AUDIO_PLAY_STATE_PLAYING) {
        audio_book_stop();
    } else {
        joyinside_timer_reset(timer, BOOK_PING_TIMEOUT);
    }
}

int audio_book_set_params(audio_message_t *msg, char *id, char *chapter_id, char *audio_url)
{
    if (!_g_book) {
        _g_book = malloc(sizeof(struct book_info));
        if (!_g_book) {
            return JOYINSIDE_ERR_NO_MEM;
        }
        memset(_g_book, 0x00, sizeof(struct book_info));
    }
    if (_g_book->chapter_id) {
        free(_g_book->chapter_id);
    }
    if (_g_book->id) {
        free(_g_book->id);
    }
    if (_g_book->url) {
        free(_g_book->url);
    }

    _g_book->id = strdup(id);
    _g_book->chapter_id = strdup(chapter_id);
    _g_book->url = strdup(audio_url);
    _g_book->msg = msg;
    //
    return JOYINSIDE_ERR_OK;
}

int audio_book_play()
{
    if (!_g_book || !_g_book->url) {
        return -1;
    }
    if (_g_book->timer) {
        joyinside_timer_stop(_g_book->timer);
    } else {
        _g_book->timer = joyinside_timer_create("b_p", 0, book_play_timer_func, NULL);
    }
    _g_book->start_time = joyinside_get_tick_ms();

    #if 0
    if (!app_audio_play_mp3(_g_book->url)) {
        return JOYINSIDE_ERR_FAIL;
    } 
    #endif
    
    joyinside_timer_start(_g_book->timer, BOOK_PING_TIMEOUT);
    if (audio_message_book_play(_g_book->msg, _g_book->id, _g_book->chapter_id) != 0) {
        joyinside_log_err("audio_message_book_play send error.");
    }

    return JOYINSIDE_ERR_OK;
}

int audio_book_stop()
{
    char *chapter_id = _g_book->chapter_id;
    _g_book->chapter_id = NULL;
    char *id = _g_book->id;
    _g_book->id = NULL;
    
    if (_g_book->timer) {
        joyinside_timer_stop(_g_book->timer);
    }

    int progress = (joyinside_get_tick_ms() - _g_book->start_time) / 1000 ;
    audio_play_state_t state =  app_audio_mp3_state();

    bool finish = true;
    if (state == AUDIO_PLAY_STATE_PLAYING  || state == AUDIO_PLAY_STATE_PAUSED) {
        finish = false;
    }
    joyinside_log_debug(">>> start to stop the audio mp3");
    app_audio_stop_mp3();
    joyinside_log_debug(">>> end to stop");

    if (audio_message_book_stop(_g_book->msg, id, chapter_id, progress, finish) != 0) {
        joyinside_log_err("audio_message_book_play send error.");
    }

    if (chapter_id) {
        free(chapter_id);
    }

    if (id) {
        free(id);
    }

    joyinside_log_debug(">>>>>>>>>> joyinside book stop");

    return 0;
}