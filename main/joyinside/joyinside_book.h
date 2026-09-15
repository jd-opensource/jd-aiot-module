#ifndef JOYINSIDE_BOOK_H
#define JOYINSIDE_BOOK_H

#include "audio_message.h"

#define BOOK_PING_TIMEOUT (2*1000)

int joyinside_book_ping();
void set_chat_timer(bool);
int audio_book_stop(int);
int joyinside_cloud_is_connected();
int joyinside_cloud_connect();
void joyinside_book_play_start();
void joyinside_book_play_stop();
void joyinside_book_download_start();
void joyinside_book_download_stop();
bool joyinside_book_is_download();
bool joyinside_book_is_playing();
int audio_book_play(audio_message_t *msg, char *id, char *chapter_id, char *audio_url, int total_length, int progress);

int joyinside_book_finish();
int joyinside_book_init();

bool joyinside_book_is_process();

int audio_wakeup_book_continue();
int audio_wakeup_book_stop();

#endif