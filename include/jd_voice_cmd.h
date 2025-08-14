

#ifndef JD_VOICE_CMD_H
#define JD_VOICE_CMD_H


// typedef struct {
//     char mid[37];          // 消息唯一标识符 (UUID_STRING_LEN+1)
//     char *buffer;          // Base64编码的音频数据
//     int buffer_size;
//     int buffer_len;
//     int index;            // 音频片段序号
// } audio_message_t;

#define CLIENT_VOICE_CHAT_UPDATE_FIRST_JSON_STRING(buf, mid, uid, did, homeid, pin, botid) \
    snprintf(buf, sizeof(buf), "{\"mid\":\"%s\",\"contentType\":\"EVENT\",\"uid\":\"%s\",\"content\":{\"eventType\":\"CLIENT_VOICE_CHAT_UPDATE\",\"eventData\":{\"features\":{\"mcp\":{\"serverInfo\":{\"label\":\"jd-iot\",\"properties\":{\"did\":\"%s\",\"homeId\":\"%s\",\"pin\":\"%s\",\"botId\":\"%s\"}}}}}}}", mid, uid?uid:"", did, homeid?homeid:"", pin?pin:"", botid)

#define AUDIO_SEND_JSON_STRING(buf, mid, uid, index, audio_base64) \
    snprintf(buf, buf?sizeof(buf):0, "{\"mid\":\"%s\",\"contentType\":\"AUDIO\",\"uid\":\"%s\",\"content\":{\"index\":%d,\"audioBase64\":\"%s\"}}", mid, uid?uid:"", index, audio_base64);

#define AUDIO_SEND_JSON_STRING_HEAD(buf, len, mid, uid, index) \
    snprintf(buf, len, "{\"mid\":\"%s\",\"contentType\":\"AUDIO\",\"uid\":\"%s\",\"content\":{\"index\":%d,\"audioBase64\":\"", mid, uid?uid:"", index);

#define AUDIO_SEND_JSON_STRING_END(buf, len) \
    snprintf(buf, len, "%s", "\"}}");

#define AUDIO_SEND_INTERRUPT(buf, len, mid, uid) \
    snprintf(buf, len, "{\"mid\": \"%s\",\"contentType\": \"EVENT\",\"uid\":\"%s\",\"content\":{\"eventType\":\"CLIENT_INTERRUPT\"}}", mid, uid);

#define AUDIO_EVENT_SEND_FILINSH(buf, len, mid, uid) \
    snprintf(buf, len, "{\"mid\": \"%s\",\"contentType\":\"EVENT\",\"uid\": \"%s\",\"content\":{\"eventType\":\"CLIENT_AUDIO_FINISH\"}}", mid, uid?uid:"");

#endif
