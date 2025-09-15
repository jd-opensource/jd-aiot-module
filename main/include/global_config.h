
#ifndef GLOBAL_CONFIG_H
#define GLOBAL_CONFIG_H

#define DEFAULT_BOTID "0ccbf5a68770450e98798e429b8d1f74\0"
#define DEFAULT_USEID "sp32c3-test\0"
#define WEBSERVER_ACCESS_KEY "9bd7f169bb504ceab47abcbd\0"
#define WEBSERVER_ACCSSS_SECRET "b180714bfac149c699ca8a3bc1d7324a\0"
#define WEBSERVER_VERSION "V2"

#define SAMPLE_RATE 16000
#define FRAME_MS 25

#define CHANNELS 1
#define BITS_PER_CHANNEL 16
#define BYTES_PER_FRAME (CHANNELS * (BITS_PER_CHANNEL / 8))
#define FRAME_AUDIO_SIZE ((SAMPLE_RATE * BYTES_PER_FRAME * FRAME_MS) / 1000)

void global_config_init();

char *get_did();

void set_did(char *did);

char *get_uid();

char *get_botid();

void set_botid(char *botid);

char *set_uid(char *uid);

#endif