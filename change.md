> [English](CHANGELOG.md) | 简体中文

# 更新日志（历史，v1.5.10 及更早）

本文件保留 v1.5.10 及更早版本的中文更新记录。v1.6 之后的版本记录请见
[`CHANGELOG.md`](CHANGELOG.md)。

1.5.10
1. fix the spec double type process
2. add haotaitai voice
3. remove the CALL_INTENT_END_EVENT
4. fix some bugs

1.5.8
1. add the ns in meiling vendor
2. change the xianshan vendor chat timeout to 2m
3. add the 9600 baud rate support
4. fix the wifi error

1.5.6
1. fix the json free mem error.

1.5.3
1. fix the audio speed when the device in poor network
2. fix the factory test some bugs
3. fix some othe bugs

1.5.2
1. fix the dialogue start and stop not notify the mcu error
2. fix wifi factory scan failed; wifi manager has not been init
3. fix the asr uart send command bugs


1.5.1
1. fix the uart cmd dialog status get error.

1.5.0
1. modify the wss connect and add the text2speech interface for uart
2. fix some bugs

1.4.9
1. modify the build configure
2. fix the spec protocol when the propites report and changed notify
3. fix some other bugs

1.4.8
1. fix the wss client not process the finished event. It's was block when not process the finished event.
2. modify the build script to support the configs/*.sdkconfig
3. add the button and lcd in demo srcs.
4. fix the audio play speed.
5. fix some other bugs

1.4.7
1. remove the CALL_INTENT_END_EVENT exit process
2. add the vendor choice in the menuconfig and fix the tts enable bug
3. add the voice exit notice by the uart
4. fix some bugs

1.4.6
1. modify the audio cache to play

1.4.5
1. change the ble config timeout to 30m
2. fix some bugs

1.4.4
1. modify the joyinside prompt and the disconnect logic
2. add the MELNG volume map
3. fix some bugs

1.4.3
1. modify the afe task priority

1.4.2
1. restrictions on the protocol for xmodem ota process
2. fix some bugs

1.4.1
1. change the spi freq to 80M, becase the 120M when has 20C change will be reboot
2. use the default config to the skdconfig
3. fix some bugs

1.4.0
1. remove the submodule xcp_client.
2. add the xcp_client sources
3. use the spec default version to 1
4. add the output default gain to zero

1.3.0
1. add the av_process to play the audio
2. change the audio player to av_processor, and remove the user player
3. add mcu ota completion event message; and notify all property
4. fix some bugs

1.2.4
1. add the audio tts and mute enable uart command
2. add the reset notify command
3. add the volume map
4. fix the xmodem ota bugs
5. fix other some bugs


1.2.3
1. fix the did#md5(did) bugs to jwt and register to botid
2. fix the action event bugs
3. add the ota and xmodem process

1.2.2
1. modify the afe params

1.2.1
1. change the xcp_client commit to fix ota download block bug
2. use psram mem in system
3. use the esp_websocket_client to replace the joyinside_websocket
4. use the PSRAM process in player
5. use spi flash to process the afe data 

1.1.2
1. drop the unbind message
2. fix some bugs

1.1.0
1. use the new i2s driver
2. use two pipeline (sr and voip) to process the audio 
3. fix the bind connect audio notice, and update the xcp_client

1.0.20
1. support the nihaodongdong and xiaotongxiaotong wakeword

1.0.18
1. modify the http download timeout
2. change the audio max vol db
3. modify the afe params

1.0.15
1. disable the ns and modify the play vol

1.0.14
1. modify some afe params

1.0.13
1. modify some aec params and agc params

1.0.12
1. modify some vad and voice gain for tongshijie

1.0.11
1. add the tongshijie config
2. update the esp-sr
3. add the ASR notify voices
4. fix some bugs

1.0.10
1. modify the test mode
2. add the audio speed play
3. fix some bugs

1.0.9
1. add the audio mute uart command
2. add the TTS text uart command
3. fix some task bugs

1.0.8
1. modify the joyinisde wss process
2. fix the wss connect bugs

1.0.7
1. add the xmodem for the ota
2. add the factory test commands in uart
3. fix some bugs 


1.0.4

first version
1. add the esp-sr libs
2. add the wifi libs
3. add the ble libs
4. add the xcp_client libs
5. add the joyinside cloud websocket client sources
6. add the util\ota\audio-player sources
 
