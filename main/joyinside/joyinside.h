#ifndef JOYSINDIE_CLOUD_H

char *joyinside_botid_get();
char *joyinside_devtoken_get();
char *joyinside_uid_get();

int joyinside_cloud_timer_reset();

int joyinside_cloud_init();
void joyinside_cloud_deinit();
int joyinside_cloud_is_connected();
int joyinside_cloud_connect();
int joyinside_cloud_disconnect();

void joyinside_cloud_chat_interrupt();
void joyinside_cloud_chat_audio_finish();
int joyinside_cloud_chat_update();
int joyinside_cloud_chat_reset();

int joyinside_cloud_text_to_speech(char *text);

int joyinside_cloud_text_input(char *text);

#endif
