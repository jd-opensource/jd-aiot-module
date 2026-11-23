# JoyInside Cloud Connection Module User Guide
> English | [简体中文](../Joyinside.md)

This document is based on the source code under the `main/joyinside/` directory. It describes the role of each file, the interface signatures, the authentication flow, and a complete usage flow based on `joyinside.c`.

---

## 1. Directory overview

`main/joyinside/` is the core module for voice interaction between the device and the JoyInside AI cloud. It is responsible for establishing and maintaining the WebSocket (WSS) connection and for authentication, protocol message send/receive, audio uplink and downlink, and audiobook playback.

The directory contains 18 files (`get_params.c` has no corresponding header), which can be grouped by responsibility as follows:

| Category | Files | Responsibility |
|------|------|------|
| **Core module** | `joyinside.c` / `joyinside.h` | Main cloud connection flow: WSS connection setup, message dispatch tables, event broadcast, timers, TTS playback task |
| **Audio messages** | `audio_message.c` / `audio_message.h` | Audio message encapsulation (mid/uid/index/send_buffer); constructs and sends the various protocol JSON messages |
| **Audiobook** | `joyinside_book.c` / `joyinside_book.h` | Audiobook playback control: HTTP download, ring buffer, playback task, ping keepalive |
| **Authentication signature** | `hmac_signature.c` / `hmac_signature.h` | HMAC-MD5 signature computation (accessKeyId/Secret/Nonce/Timestamp/botId) |
| **Authentication signature** | `joyinside_hmac.c` / `joyinside_hmac.h` | HMAC-SHA256 / HMAC-MD5 / MD5 / bytes-to-hex utilities |
| **JWT computation** | `jwt.c` / `jwt.h` | Generates JWT (HS256, Base64Url encoding) |
| **WSS parameters** | `ws_params.c` / `ws_params.h` | Generates the authentication query string for the WSS connection URI |
| **Device registration** | `get_params.c` | Exchanges the AccessKey for an accessToken, then registers the device to obtain a botId |
| **Base64** | `base64.c` / `base64.h` | Base64 encode/decode utilities |
| **Configuration placeholders** | `params.h` | Historical default credentials removed; provision through NVS / UART / `setpid` |

---

## 2. Core module: joyinside.h / joyinside.c

### 2.1 File responsibilities

`joyinside.c` is the "brain" of the entire module and takes on the following responsibilities:

- **Connection management**: establish / tear down / query the WSS connection state
- **Authentication**: loads accesskey_id / accesskey_secret / botid / device_token and generates the connection URI with an HMAC signature; the JWT is sent as `deviceToken` in the dialogue initialization event
- **Message dispatch**: uses a "dispatch table" model, dispatching cloud JSON messages in two levels by `contentType` and `eventType`
- **Audio send/receive**: uplink audio (OPUS/PCM) sending; downlink TTS audio is written into the ring buffer for the playback task to consume
- **Audiobook control**: parses AUDIO_BOOK messages and triggers audiobook playback / stop
- **Event broadcast**: broadcasts connection status and business events to the application layer via `joyinside_set_event()`
- **Keepalive timer**: automatically disconnects on idle timeout to save resources

### 2.2 Core data structures

```c
struct joyinside {
    int status;                          // current connection status (reserved)
    audio_message_t *msg;                // audio message wrapper (carries protocol fields such as mid/uid)
    esp_websocket_client_handle_t client;// WebSocket client handle
    char *text_data;                     // text frame receive buffer (PSRAM)
    int text_data_len;                   // current valid byte count of the text buffer
    char botid[64];                      // robot/agent ID
    char accesskey_id[64];               // access key ID
    char accesskey_secert[64];           // access key secret (spelled "secert" in the source)
    char device_token[64];               // device token (JWT signing key)
    joyinside_timer_t *timer;            // connection keepalive/disconnect timeout timer
    uint64_t bin_recv_count;             // number of binary audio bytes received
    uint64_t bin_send_count;             // number of binary audio bytes sent
    ringbuf_handle_t rb;                 // downlink TTS audio ring buffer
    tts_status_t tts_status;             // current TTS status
    bool running;                        // module running flag
};
```

The global singleton `_g_joyinside` holds the single context, and all interfaces revolve around it.

### 2.3 Public API description

The following signatures match `main/joyinside/joyinside.h`:

| Function | Description |
|------|------|
| `char *joyinside_botid_get()` | Gets the current robot ID (botid); returns `NULL` if not initialized |
| `char *joyinside_devtoken_get()` | Gets the current device token (device_token); returns `NULL` if not initialized |
| `char *joyinside_uid_get()` | **Declared in the header only; currently has no implementation**; do not call |
| `int joyinside_cloud_init()` | Initializes the module (singleton, no arguments) |
| `void joyinside_cloud_deinit()` | Releases module resources |
| `int joyinside_cloud_connect()` | Establishes the WSS connection; returns `JOYINSIDE_ERR_*` |
| `int joyinside_cloud_disconnect()` | Disconnects the WSS connection |
| `int joyinside_cloud_is_connected()` | Queries whether the connection is established (returns 1/0) |
| `int joyinside_cloud_timer_reset()` | Resets the keepalive timer (30 minutes) |
| `int joyinside_cloud_chat_update()` | Sends the dialogue initialization event (`CLIENT_VOICE_CHAT_UPDATE`) |
| `int joyinside_cloud_chat_reset()` | Resets the audio message state |
| `void joyinside_cloud_chat_interrupt()` | Sends the dialogue interrupt event |
| `void joyinside_cloud_chat_audio_finish()` | Sends the audio finish event |
| `int joyinside_cloud_text_input(char *text)` | Sends text input; returns 0 / -1 |
| `int joyinside_cloud_text_to_speech(char *text)` | Interrupts the current reply first, then requests TTS; returns 0 / -1 |

### 2.4 Message dispatch table mechanism

The core of `joyinside.c` is the "dispatch table" model, with four tables in total:

**Level 1: contentType → handler** (`content_process_table`)

| contentType | Handler | Description |
|-------------|----------|------|
| `EVENT` | `d_event_func` | Event messages, dispatched a second time by eventType |
| `TTS` | `d_tts_func` | TTS audio (Base64-decoded, then written into the ring buffer) |
| `ASR` | `d_asr_func` | Speech recognition results |
| `AGENT` | `d_agent_func` | Agent messages (currently an empty implementation) |
| `ACTIVITY` | `d_activity_func` | Activity messages (currently an empty implementation) |
| `PONG` | `d_pong_func` | PONG messages (currently an empty implementation) |
| `AUDIO_BOOK` | `d_book_func` | Audiobook messages, dispatched a second time by eventType |

**Level 2: eventType → handler** (`event_process_table`, for EVENT)

| eventType | Handler | Description |
|-----------|----------|------|
| `CFG_BOT_EVENT` | `e_cfg_func` | Robot configuration (empty implementation) |
| `SERVER_VOICE_CHAT_UPDATED` | `e_chat_update_func` | Dialogue status update (empty implementation) |
| `CALL_AGENT_START_EVENT` | `e_agent_start_func` | Agent starts replying (empty implementation) |
| `EMPTY_CONTENT` | `e_empty_content_func` | Empty content (empty implementation) |
| `TTS_SENTENCE_START` | `e_tts_sentence_start_func` | A single TTS sentence starts; the text is sent downstream to the MCU |
| `TTS_COMPLETE` | `e_tts_complete_func` | TTS playback complete |
| `COMPLETE` | `e_complete_func` | Entire dialogue round complete (empty implementation) |
| `CALL_AGENT_INTERRUPTED` | `e_interrupted_func` | Agent interrupted; broadcasts an interrupt event |
| `VOICE_CHAT_EXIT_EVENT` | `e_chat_exit_func` | Voice dialogue exit |
| `CALL_INTENT_END_EVENT` | `e_call_end_func` | Intent ended (empty implementation) |
| `CALL_SKILL_EVENT` | `e_call_skill` | Skill invocation event |

**Level 3: skill eventType → handler** (`skill_event_process_table`)

| Skill | Handler | Description |
|------|----------|------|
| `EXIT_CHAT` | `e_call_skill_exit_chat` | Exit the dialogue |
| `CHECK_BATTERY` | `e_call_skill_check_battery` | Query battery (empty implementation) |
| `VOLUME_UP` | `e_call_skill_volume_up` | Volume up (empty implementation) |
| `VOLUME_DOWN` | `e_call_skill_volume_down` | Volume down (empty implementation) |
| `VOLUME_SET` | `e_call_skill_volume_set` | Set volume (empty implementation) |
| `VOLUME_MAX` | `e_call_skill_volume_max` | Volume maximum (empty implementation) |
| `VOLUME_MIN` | `e_call_skill_volume_min` | Volume minimum (empty implementation) |

**Level 4: audiobook eventType → handler** (`book_process_table`)

| eventType | Handler | Description |
|-----------|----------|------|
| `AUDIO_BOOK_PLAY` | `b_play_func` | Start audiobook playback |
| `AUDIO_BOOK_STOP` | `b_stop_func` | Stop audiobook playback |
| `AUDIO_BOOK_PANG` | `b_pang_func` | ping response (logged only) |

> Emotion expression is handled by `e_call_skill_emotion`, which supports 23 emotion words (happy/inquisitive/coquetry/shy/exciting/expect/peace/anxious/sorrowful/wronged/disappoint/shock/sad/confused/hesitate/angry/fear/hate/blamed/sick/disdainful/disagree/nod); after a successful match the emotion is sent to the MCU over UART via `protocol_write_emotion_text()`.

---

## 3. Audio message module: audio_message.h / audio_message.c

### 3.1 File responsibilities

Responsible for wrapping audio data into standard protocol messages and sending them to the cloud. The core structure `audio_message_t` carries the protocol fields:

```c
typedef struct {
    char mid[UUID_STRING_LEN+1];   // unique message identifier (36-character UUID)
    char *uid;                     // user ID
    char *send_buffer;             // send buffer
    int send_buffer_len;           // send buffer length
    int index;                     // audio fragment index
} audio_message_t;
```

### 3.2 Main interfaces

| Function | Description |
|------|------|
| `audio_message_t *audio_message_create(const char *uid)` | Creates an audio message (PSRAM-allocated, generates mid) |
| `int audio_message_send(void *ctx, audio_message_t *msg, const uint8_t *audio_data, size_t data_len)` | Sends audio data (Base64-encoded, then wrapped in JSON) |
| `int audio_init_event_send(void *ctx, audio_message_t *msg)` | Sends the dialogue initialization event (containing the JWT `deviceToken`) |
| `int audio_finish_event_send(void *ctx, audio_message_t *msg)` | Sends the audio finish event |
| `int audio_interrupt_send(void *ctx, audio_message_t *msg)` | Sends the interrupt event |
| `int audio_ping_send(void *ctx, audio_message_t *msg)` | Sends a PING keepalive |
| `int audio_text_input_send(void *ctx, audio_message_t *msg, char *text)` | Sends text input |
| `int audio_text_to_speech(void *ctx, audio_message_t *msg, char *text)` | Sends a TTS request (note that the function name is not `audio_text_to_speech_send`) |
| `int audio_message_book_play(audio_message_t *msg, char *bookid, char *chapterid)` | Sends an audiobook play message |
| `int audio_message_book_stop(audio_message_t *msg, char *bookid, char *chapterid, int progress, bool finish)` | Sends an audiobook stop message |
| `int audio_message_book_ping(audio_message_t *msg)` | Sends an audiobook ping message |
| `void audio_message_reset(audio_message_t *msg)` | Resets the message state (clears mid) |
| `void audio_message_free(audio_message_t *msg)` | Frees the message resources |

---

## 4. Audiobook module: joyinside_book.h / joyinside_book.c

### 4.1 File responsibilities

Implements the complete audiobook playback chain: receive book information from the cloud → HTTP-download the audio → write it into the ring buffer → consume it in the playback task → ping keepalive.

### 4.2 Main interfaces

| Function | Description |
|------|------|
| `int joyinside_book_init()` | Initializes the audiobook module |
| `int joyinside_book_finish()` | Releases audiobook resources |
| `int audio_book_play(audio_message_t *msg, char *id, char *chapter_id, char *audio_url, int total_length, int progress)` | Parses the book information and starts playback |
| `int audio_book_stop()` | Stops playback (computes progress and sends a stop message) |
| `void joyinside_book_play_start()` / `void joyinside_book_play_stop()` | Starts/stops the playback task |
| `void joyinside_book_download_start()` / `void joyinside_book_download_stop()` | Starts/stops the download task |
| `bool joyinside_book_is_download()` | Whether a download is in progress |
| `bool joyinside_book_is_playing()` | Whether playback is in progress |
| `bool joyinside_book_is_process()` | Whether an audiobook is being processed |
| `int joyinside_book_ping()` | Sends the audiobook ping keepalive |
| `int audio_wakeup_book_continue()` / `int audio_wakeup_book_stop()` | Resumes / stops playback after wake-up |

> Audiobook downloads use HTTP Range resumption; audio data is written into the ring buffer and consumed by the playback task; during playback a ping keepalive is sent periodically via `BOOK_PING_TIMEOUT` (`2*1000` milliseconds).

---

## 5. Authentication and connection parameters

### 5.1 hmac_signature.h / hmac_signature.c: HMAC-MD5 signature

Function signature (the parameter order is the call order):

```c
int joyinside_cloud_signature(char *accessKeyID,
        char *accessKeySecret,
        char *accessNonce,
        char *accessTimestamp,
        char *botId,
        char hexdigest[33]);
```

Computation rules:

1. Takes 5 parameters: `accessVersion` (fixed `"V2"`), `accessTimestamp`, `accessNonce`, `accessKeyId`, `botId`.
2. Converts all keys to lower case and sorts them lexicographically, giving the fixed order:
   `accesskeyid` → `accessnonce` → `accesstimestamp` → `accessversion` → `botid`.
3. Concatenates them as `key=value&...`:
   `accesskeyid=<ID>&accessnonce=<nonce>&accesstimestamp=<ms>&accessversion=V2&botid=<botid>` (all keys lower-case).
4. Computes HMAC-MD5 with `accessKeySecret` as the key.
5. Outputs 32 lower-case hexadecimal characters into `hexdigest[33]`.

> When `botId` is `NULL`, only 4 parameters participate (used in the scenario where `get_params.c` exchanges for an accessToken).

### 5.2 joyinside_hmac.h / joyinside_hmac.c: low-level digest utilities

```c
joyinside_err_t hmac_sha256_sign(const unsigned char *key, size_t key_len,
        const unsigned char *data, size_t data_len, uint8_t *output);
joyinside_err_t hmac_md5_sign(const unsigned char *key, size_t key_len,
        const unsigned char *data, size_t data_len, uint8_t *output);
char *bytes_to_hex(const uint8_t *bytes, int length);
int md5_sum(char *data, int len, char hash[33]);
```

### 5.3 jwt.h / jwt.c: device token JWT

```c
int xiot_jwt_calculation(const char *did, const char *device_token, char *jwt_data);
```

- The Header is fixed: `{"typ":"JWT","alg":"HS256"}`.
- Payload: `{"did":"...","timestamp": <second-level timestamp>}` (there is one space after the colon).
- The Header and the Payload are each Base64Url-encoded (`-`/`_`, with `=` padding omitted).
- HMAC-SHA256 is computed over `header.payload` with `device_token` as the key.
- The signature result is Base64Url-encoded as well and concatenated into `header.payload.signature`, which is written into the caller-provided `jwt_data` (the caller buffer must be at least 256 bytes).

### 5.4 ws_params.h / ws_params.c: WSS query parameters

```c
char *ws_generate_auth_params(const char *accessKeyID,
                              const char *accessKeySecret,
                              const char *botid,
                              const char *version,
                              char access_sign[33]);
```

- `version` only supports `"V2"` (`strcasecmp` comparison; other values return `NULL`).
- The return value is a `malloc`-allocated query string that the caller is responsible for `free`ing; `access_sign` outputs a 32-character hexadecimal signature.
- Generates `nonce` (16-character random string), `timestamp` (milliseconds string), `requestId` (UUID), `sessionId` (`<requestId>-<timestamp>`).

The complete order of parameters appended to the WSS address is:

```text
?interruptCleanAsrBuf=true
 &feature=AUDIO_BOOK_V2
 &botId=<botid>
 &sessionId=<requestId>-<timestamp>
 &requestId=<requestId>
 &accessKeyId=<accessKeyID>
 &accessTimestamp=<ms>
 &accessNonce=<nonce>
 &accessVersion=V2
 &accessSign=<HMAC-MD5 signature>
```

The complete URL is assembled by `generate_cloud_uri()` in `joyinside.c`:

```text
wss://joyinside.jd.com/soulmate/voiceCall/v4 + the query string above
```

> `interruptCleanAsrBuf=true` and `feature=AUDIO_BOOK_V2` are fixed parameters and are not part of the function arguments.

### 5.5 get_params.c: device registration (exchanging for accessToken / botId)

There is no header file; `request_botid()` is called from `main/main.c` via an `extern` declaration:

```c
int request_botid(char *acccesskey_id, char *accesskey_secert,
                  char *did, char *vendorid);
```

Internal flow (static callbacks `get_token_cb` / `request_botid_cb`):

1. Generates a millisecond timestamp and a random nonce, and calls `joyinside_cloud_signature(..., botId=NULL, sign)`.
2. `POST https://joyinside.jd.com/auth/getToken` with `Content-Type: application/json`; request body fields:
   `accessVersion` / `accessTimestamp` / `accessNonce` / `accessKeyId` / `accessSign` / `vendorId`.
3. Takes `accessToken` from the response and assembles `Authorization: Bearer <accessToken>`.
4. `POST https://joyinside.jd.com/device/register`; request body fields:
   `appId`, `deviceId` (`<did>#<md5(did)>`), `type` (`"PHYSICAL_ROBOT"`), `vendorId`, `name` (`"JD_AIoT"`), `resourceAuthedList` (`["WANG_YI_CLOUD"]`).
5. When the response `state == "SUCCESS"`, writes `data` into the KV key `JOYINSIDE_KV_JOYINSIDE_BOTID`.

---

## 6. Utilities and constants

### 6.1 base64.h / base64.c

```c
size_t joyinside_base64_encode_len(size_t input_length);
int joyinside_base64_encode(unsigned char *dst, size_t dlen,
                            const unsigned char *src, size_t slen);
size_t joyinside_base64_decode_len(size_t input_length);
int joyinside_base64_decode(unsigned char *dst, size_t dlen,
                            const unsigned char *src, size_t slen);
```

Encoding returns 0 on success; decoding returns the actual decoded length on success; failure returns -1.

### 6.2 params.h (default credentials removed)

This file used to embed the example product's `ACCESSKEY_ID`, `ACCESSKEY_SECRET`,
`APPID` and `VENDORID`. All of them were removed for the open-source release.
Credentials can only be provisioned through:

1. Factory line: UART command `0x0201`.
2. Debugging: the `setpid <pid> <appid> <accesskey_id> <accesskey_secret> <vendorid>`
   console command.
3. Runtime: NVS KV entries declared in `main/dev_info/dev_info.h`.

> Never hardcode real credentials in source code. `CLOUD_VERSION` is defined
> inside `joyinside.c`.

---

## 7. Complete usage flow

The following describes how an external application integrates the JoyInside cloud service, based on the `joyinside.c` interfaces.

### 7.1 Initialization

```c
// 1. Initialize the cloud connection module (singleton; internally creates the timer, ring buffer, TTS playback task and WebSocket client)
int ret = joyinside_cloud_init();
if (ret != JOYINSIDE_ERR_OK) {
    // handle initialization failure
}
```

`joyinside_cloud_init()` internally does the following:

- Allocates the `_g_joyinside` context and zeroes it
- Creates the keepalive timer `Ai_cloud` (callback `joyinside_cloud_timer_callback`, reset value `WSS_DISCONECT_TIMEOUT` = 30 minutes)
- Creates a 1 MB TTS ring buffer `rb` (`TTS_RB_SIZE = 1024*1024`)
- Creates the TTS playback task `tts_play_task` (pinned to Core 1, 4 KB PSRAM stack)
- Initializes the WebSocket client (TLS certificate bundle, auto-reconnect disabled, 5-second connect timeout, 10-second ping interval, 3-minute pingpong timeout)
- Allocates a 16 KB text receive buffer (`WS_FRAME_MAX = 16*1024`, PSRAM)
- Creates the audio message wrapper `audio_message_create(did_get())`
- Registers the WebSocket event callback `joyinside_event_handler`

### 7.2 Establishing a connection

```c
// 2. Establish the WSS connection (internally loads the authentication parameters + HMAC signature + starts the client)
ret = joyinside_cloud_connect();
if (ret != JOYINSIDE_ERR_OK) {
    // handle connection failure
}
```

`joyinside_cloud_connect()` internal flow:

1. Validates the initialization state and the system time (rejects when `joyinside_get_timestamp_sec() < 1747929600`, i.e. before 2025-05-23)
2. Checks whether a connection already exists (to avoid duplicate connections)
3. Loads `accesskey_id` / `accesskey_secret` / `botid` / `device_token` from KV storage
4. Calls `generate_cloud_uri()` → `ws_generate_auth_params()` to generate the signed WSS URI
5. Calls `esp_websocket_client_set_uri()` and then starts the WebSocket client

After a successful connection, `JOYINSIDE_EVENT_AI_CLOUD_CONNECTED` (event ID 16) is broadcast through the event callback.

> After loading, `device_token` is validated as non-empty, but the WSS URI only uses the AccessKey HMAC parameters; `device_token` is used only for the JWT.

### 7.3 Starting a dialogue

```c
// 3. Start a new dialogue round (notify the cloud that a new round of voice interaction begins)
joyinside_cloud_chat_update();
```

This function sends a message with `contentType = "EVENT"` and `eventType = "CLIENT_VOICE_CHAT_UPDATE"` through `audio_init_event_send()`, carrying the JWT `deviceToken`.

### 7.4 Uplink audio

After audio capture completes, send the audio data via `audio_message_send()` (Base64-encoded, then wrapped in JSON and sent). When capture ends, call:

```c
// 4. Audio capture finished; notify the cloud
joyinside_cloud_chat_audio_finish();
```

### 7.5 Receiving downstream messages

Cloud messages are received by `joyinside_event_handler` → `joyinside_ws_data_process`:

- Text frames accumulate in `text_data` (16 KB) and are parsed one at a time at JSON boundaries with `cJSON_ParseWithOpts`, then handed to `cloud_recv_process()` for dispatch
- Binary frames are written directly into the TTS ring buffer and consumed for playback by `tts_play_task`

Handling results per contentType:

- **TTS audio**: Base64-decoded, written into the ring buffer, consumed and played by `tts_play_task`
- **ASR results**: After the prompt words are filtered out, sent to the MCU (`protocol_write_asr_text()`); on `IS_FINAL` an ASR event is broadcast
- **TTS text**: The `TTS_SENTENCE_START` event sends the text to the MCU over UART
- **Skill events**: `CALL_SKILL_EVENT` triggers emotion expression / volume control, etc.
- **Audiobook**: `AUDIO_BOOK_PLAY` triggers playback and `AUDIO_BOOK_STOP` triggers a stop

### 7.6 Interrupt / text interaction

```c
// 5. Interrupt the current agent reply
joyinside_cloud_chat_interrupt();

// 6. Text input
joyinside_cloud_text_input("What is the weather like today");

// 7. Text to speech (TTS)
joyinside_cloud_text_to_speech("Hello, I am Dongdong");
```

`joyinside_cloud_text_to_speech()` internally calls `joyinside_cloud_chat_interrupt()` first, then sends the TTS request.

### 7.7 Disconnect and release

```c
// 8. Disconnect
joyinside_cloud_disconnect();

// 9. Release all resources
joyinside_cloud_deinit();
```

`joyinside_cloud_deinit()` actually releases: the WebSocket client, the text buffer, the timer, the TTS decode buffer and the `_g_joyinside` context.

> The current implementation does not call `audio_message_free(_g_joyinside->msg)`, so `audio_message_t` and its dynamic fields other than `mid` are not released here; if a complete release is required, it should be added in `deinit` (this is a source improvement item; this document does not modify the source).

---

## 8. Event broadcast mechanism

The module broadcasts events to the application layer via `joyinside_set_event()`. The event enum is defined in [`main/state.h`](../../main/state.h). The enum starts at 1, and the actual IDs of the JoyInside-related events are as follows:

| Event | Enum value | Trigger |
|------|--------|----------|
| `JOYINSIDE_EVENT_AI_CLOUD_CONNECTED` | 16 | WSS connection succeeded (`WEBSOCKET_EVENT_CONNECTED`) |
| `JOYINSIDE_EVENT_AI_CLOUD_DISCONNECT` | 17 | WSS disconnected / closed / finished |
| `JOYINSIDE_EVENT_AI_CLOUD_CONNECT_ERR` | 18 | WebSocket error event |
| `JOYINSIDE_EVENT_AI_CLOUD_CHAT_INTERRUPT` | 19 | Received `CALL_AGENT_INTERRUPTED` |
| `JOYINSIDE_EVENT_AI_CLOUD_CHAT_ASR` | 20 | ASR `IS_FINAL` while in a dialogue |
| `JOYINSIDE_EVENT_AI_CLOUD_CHAT_EXIT` | 21 | Defined, but currently has no `joyinside_set_event()` call site |
| `JOYINSIDE_EVENT_AI_CLOUD_BOOK_PLAY` | 22 | Received `AUDIO_BOOK_PLAY` |
| `JOYINSIDE_EVENT_AI_CLOUD_BOOK_STOP` | 23 | Received `AUDIO_BOOK_STOP` |

The application layer can register callbacks for these events to implement UI / state machine coordination; in `main/main.c`, `JOYINSIDE_EVENT_AI_CLOUD_BOOK_PLAY/STOP` are mapped to `joyinside_cloud_book_play/stop`.

> The values above come from the current enum order in `state.h`; if new events are later inserted before `JOYINSIDE_EVENT_AI_CLOUD_CONNECTED`, all values shift. Always use the enum names in code and never hard-code the numeric values.

---

## 9. Notes

1. **Singleton design**: `joyinside_cloud_init()` can be called only once; repeated calls return `JOYINSIDE_ERR_FAIL`.
2. **Authentication parameters**: `accesskey_id` / `accesskey_secret` / `botid` / `device_token` must be written into KV storage in advance and are loaded automatically on connection; if any of them is empty, the connection returns `JOYINSIDE_ERR_INVALID_ARG`.
3. **Memory management**: The TTS decode buffer, the text receive buffer and the audio message are all allocated from PSRAM; `deinit` releases the text buffer, the WebSocket client, the timer, the TTS decode buffer and the context (`audio_message_t` is currently not released, see §7.7).
4. **Connection URI is sensitive**: The URI contains the authentication signature; the code only prints its length and a "generated" notice, never the plaintext; do not print the full URI yourself while debugging.
5. **WSS parameter order**: `interruptCleanAsrBuf` and `feature` are fixed at the front, and the order of the remaining parameters is fixed by `ws_generate_auth_params()`; the cloud parses by parameter name, so the order does not matter, but no parameter may be omitted.

---

## 10. Related documents

- [UART Protocol Specification](uart-protocol.md) — the AT frame protocol and command code table between the module and the MCU
- [Main application layer API](main.md) — how `main/joyinside` is called from the application layer
- [Components module API](components.md) — cloud components such as `xcp_client`
- [Quick Start](quick-start.md) — provisioning, flashing and UART debugging

---

*Document version: v1.7.19 · Last updated: 2026-11-23*
