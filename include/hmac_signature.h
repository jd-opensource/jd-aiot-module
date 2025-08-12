#ifndef _HMAC_SIGNATURE
#define _HMAC_SIGNATURE

int hmac_signature(char *accessKeyID, char *accessKeySecret, char *accessNonce, char *accessTimestamp, char *botId, char hexdigest[33]);

#endif