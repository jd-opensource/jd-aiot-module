#ifndef __XCP_DEMO_H__
#define __XCP_DEMO_H__

#define DEV_PRODUCT_ID      			4895308

#define DEV_TYPE    					"urn:jd-spec:device:air-conditioner:00000005:jd:mhbkwy0521013515cw:1"

//device public key
#define DEVICELTPK  					"fcJyEayYX489d15jCjPwi3394iiP3YivjCyrJQ5e9MA="

//device private key
#define DEVICELTSK  					"gGxnk89EcpPVS3/ebclVlnUhisCySL9vznkjxll05VU="

//server public key
#define SERVERLTPK  					"/8meBcfecxNl7pMIO0Zxbhx70A4DSGio7C2H7VzZLB8="

#if(XCP_CONNECT_MODE == XCP_KEY_PAIR_MODE)
#define TEST_SERVER_URL             	"test-keypair-xiot-device-accesspoint.jd.com:2000"
#elif(XCP_CONNECT_MODE == XCP_TLS_PSK_MODE)
#define TEST_SERVER_URL             	"124.71.33.163:32520/endpoint"
#elif(XCP_CONNECT_MODE == XCP_TLS_CRT_MODE)
#define TEST_SERVER_URL_HOST            "test-cert-xiot-device-accesspoint.jd.com:2000"
#define TEST_SERVER_URL					TEST_SERVER_URL_HOST "/" DEV_DID "/" DEV_TYPE
#endif

#define SERVER_URL              		"cert-xiot-device-accesspoint.jd.com:2000"



#endif