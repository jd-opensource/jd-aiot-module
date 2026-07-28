#ifndef __TC_HKDF_SHA256_H__
#define __TC_HKDF_SHA256_H__

int custom_hkdf_sha256(const unsigned char *salt, unsigned int salt_len, 
				   const unsigned char *ikm, unsigned int ikm_len,
                   const unsigned char *info, unsigned int info_len,
                   unsigned char *okm, unsigned int okm_len);						  

#endif	/*__TC_HKDF_SHA256_H__*/
