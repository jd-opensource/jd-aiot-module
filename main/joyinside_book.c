#include <stdio.h>
#include <stdlib.h>


#include "joyinside_log.h"
#include "joyinside_err.h"
#include "joyinside_time.h"

#include "audio.h"

struct book_info {
    char *id;
    char *chapter_id;
    u_int64_t start_time;   //ms
};

static struct book_info *_g_book = NULL;

int audio_book_play(char *id, char *name, 
                    char *chapter, char *chapter_id, char *chapter_name, 
                    int progress, int total_length,
                    char *audio_url, char *image_url)
{
    if (!_g_book) {
        _g_book = malloc(sizeof(struct book_info));
        if (!_g_book) {
            return JOYINSIDE_ERR_NO_MEM;
        }
    }
    if (_g_book->chapter_id) {
        free(_g_book->chapter_id);
    }
    if (_g_book->id) {
        free(_g_book->id);
    }

    _g_book->id = strdup(id);
    _g_book->chapter_id = strdup(chapter_id);

    _g_book->start_time = joyinside_get_tick_ms();

    if (app_audio_play_mp3(audio_url)) {
        return JOYINSIDE_ERR_OK;
    } 
    return JOYINSIDE_ERR_FAIL;
}

int audio_book_stop(char *id, char *chapter_id)
{
    app_audio_stop_mp3();
    if (_g_book->chapter_id) {
        free(_g_book->chapter_id);
        _g_book->chapter_id = NULL;
    }
    if (_g_book->id) {
        free(_g_book->id);
        _g_book->id = NULL;
    }
    return 0;
}