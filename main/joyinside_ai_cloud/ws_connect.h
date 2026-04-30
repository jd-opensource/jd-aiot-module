#ifndef JOYSINDIE_CLOUD_H

enum {
    JOYINSIDE_AI_CLOUD_STATUS_INIT,
    JOYINSIDE_AI_CLOUD_STATUS_INFO_CHECK,
    JOYINSIDE_AI_CLOUD_STATE_START_CONNECT,
    JOYINSIDE_AI_CLOUD_STATE_CONNECT_SUCCESS,
    JOYINSIDE_AI_CLOUD_STATE_DISCONNECT,
    JOYINSIDE_AI_CLOUD_STATE_WANT_CLOSE,
    JOYINSIDE_AI_CLOUD_STATE_DISCONNECT_NOTICY_0,
    JOYINSIDE_AI_CLOUD_STATE_DISCONNECT_NOTICY_1,
};

typedef void (*joyinside_cloud_status_cb)(int state, void *usr_ptr);

int joyinside_cloud_init(joyinside_cloud_status_cb statuscb, void *user_ptr);
void joyinside_cloud_deinit();
int joyinside_cloud_is_conneced();
int joyinside_cloud_connect();
int joyinside_cloud_disconnect(int wait, int notify);
char *get_botid();
char *get_dev_token();
char *get_uid();

void joyinside_interrupt_talk();
#endif