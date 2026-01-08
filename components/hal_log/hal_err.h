
#ifndef __HAL_ERR_H__
#define __HAL_ERR_H__

typedef enum {
 	HAL_ERR_FAIL =       -1,      /*!< Generic esp_err_t code indicating failure */
	HAL_OK = 0,
	HAL_ERR_OK = HAL_OK,

	HAL_ERR_NO_MEM = 				0x101,   /*!< Out of memory */
 	HAL_ERR_INVALID_ARG  =       	0x102,   /*!< Invalid argument */
 	HAL_ERR_INVALID_STATE =      	0x103,   /*!< Invalid state */
 	HAL_ERR_INVALID_SIZE =       	0x104,   /*!< Invalid size */
 	HAL_ERR_NOT_FOUND =          	0x105,   /*!< Requested resource not found */
 	HAL_ERR_NOT_SUPPORTED =      	0x106,  /*!< Operation or feature not supported */
 	HAL_ERR_TIMEOUT  =           	0x107,   /*!< Operation timed out */
 	HAL_ERR_INVALID_RESPONSE = 	0x108,   /*!< Received response was invalid */
 	HAL_ERR_INVALID_CRC  =       	0x109,   /*!< CRC or checksum was invalid */
 	HAL_ERR_INVALID_VERSION =    	0x10A,  /*!< Version was invalid */
 	HAL_ERR_INVALID_MAC =        	0x10B,  /*!< MAC address was invalid */
 	HAL_ERR_NOT_FINISHED =       	0x10C,   /*!< Operation has not fully completed */
 	HAL_ERR_NOT_ALLOWED  =       	0x10D,   /*!< Operation is not allowed */
	HAL_ERR_BUSY	=				0x10E,
	HAL_ERR_NOT_INIT = 			0x10F,
	HAL_ERR_BUFFER_TOO_SMALL = 	0x110,
	HAL_ERR_STORAGE  = 			0x111,

	
 	HAL_ERR_WIFI_BASE  =         0x3000,  /*!< Starting number of WiFi error codes */
 	HAL_ERR_MESH_BASE  =         0x4000,  /*!< Starting number of MESH error codes */
 	HAL_ERR_FLASH_BASE  =        0x6000,  /*!< Starting number of flash error codes */
 	HAL_ERR_HW_CRYPTO_BASE  =    0xc000,  /*!< Starting number of HW cryptography module error codes */
 	HAL_ERR_MEMPROT_BASE  =      0xd000,  /*!< Starting number of Memory Protection API error codes */
}hal_err_t;

#endif
