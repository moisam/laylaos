#define MBEDTLS_DECLARE_PRIVATE_IDENTIFIERS
#include <mbedtls/aes.h>
#include <mbedtls/cipher.h>
#include <mbedtls/cmac.h>
#include <mbedtls/ccm.h>
#include <stdlib.h>
#include <string.h>

// prototypes for optimized memory functions from asmlib.a
// Library source can be downloaded from:
//     https://www.agner.org/optimize/#asmlib
void * A_memcpy(void * dest, const void * src, size_t count);
void * A_memset(void * dest, int c, size_t count);

void mod_kfree(const void *p);
void *mod_kmalloc(size_t sz);


/* ==========================================================================
 * Libc functions
 * ========================================================================== */

void *calloc(size_t nmemb, size_t size)
{
    void *ptr = mod_kmalloc(nmemb * size);

    if(ptr)
    {
        A_memset(ptr, 0, nmemb * size);
    }

    return ptr;
}

void free(void *ptr)
{
    if(ptr)
    {
        mod_kfree(ptr);
    }
}

void *fopen(const char *pathname, const char *mode)
{
    return NULL;
}

size_t fread(void *ptr, size_t size, size_t nmemb, void *stream)
{
    return 0;
}

int fclose(void *stream)
{
    return 0;
}

int ferror(void *stream)
{
    return 0;
}

void sort(void *base, size_t num, size_t size,
          int (*cmp)(const void *, const void *),
          void (*swap)(void *, void *, int))
{
    if(num < 2 || size == 0)
    {
        return;
    }

    size_t i = num / 2;
    size_t parent, child;
    unsigned char *base_ptr = (unsigned char *)base;
    unsigned char tmp_buf[256]; 

    while(1)
    {
        if(i > 0)
        {
            i--;
            A_memcpy(tmp_buf, base_ptr + i * size, size);
        }
        else
        {
            num--;

            if(num == 0)
            {
                break;
            }

            A_memcpy(tmp_buf, base_ptr + num * size, size);

            if(swap)
            {
                swap(base_ptr, base_ptr + num * size, (int)size);
            }
            else
            {
                A_memcpy(base_ptr + num * size, base_ptr, size);
                A_memcpy(base_ptr, tmp_buf, size);
                A_memcpy(tmp_buf, base_ptr + num * size, size);
            }
        }

        parent = i;
        child = i * 2 + 1;

        while(child < num)
        {
            if(child + 1 < num && cmp(base_ptr + child * size, base_ptr + (child + 1) * size) < 0)
            {
                child++;
            }

            if(cmp(tmp_buf, base_ptr + child * size) >= 0)
            {
                break;
            }

            if(swap)
            {
                swap(base_ptr + parent * size, base_ptr + child * size, (int)size);
            }
            else
            {
                A_memcpy(base_ptr + parent * size, base_ptr + child * size, size);
            }

            parent = child;
            child = parent * 2 + 1;
        }

        if(swap == NULL)
        {
            A_memcpy(base_ptr + parent * size, tmp_buf, size);
        }
    }
}


/* ==========================================================================
 * AES/CMAC
 * ========================================================================== */

void *layla_aes_backend_init(void)
{
    mbedtls_aes_context *aes = mod_kmalloc(4096 /* sizeof(mbedtls_aes_context) */);

    if(!aes)
    {
        return NULL;
    }

    mbedtls_aes_init(aes);

    return (void *)aes;
}

void layla_aes_backend_free(void *ctx)
{
    if(ctx)
    {
        mbedtls_aes_context *aes = (mbedtls_aes_context *)ctx;
        mbedtls_aes_free(aes);
        mod_kfree(aes);
    }
}

int layla_aes_backend_setkey(void *ctx, const unsigned char *key, unsigned int keylen)
{
    mbedtls_aes_context *aes = (mbedtls_aes_context *)ctx;
    return mbedtls_aes_setkey_enc(aes, key, keylen * 8) == 0 ? 0 : -1;
}

int layla_aes_backend_crypt_ctr(void *ctx, unsigned int len, unsigned char *iv, 
                                const unsigned char *src, unsigned char *dst)
{
    mbedtls_aes_context *aes = (mbedtls_aes_context *)ctx;
    size_t nc_off = 0;
    unsigned char stream_block[16] = {0};
    
    int ret = mbedtls_aes_crypt_ctr(aes, len, &nc_off, iv, stream_block, src, dst);
    return ret == 0 ? 0 : -1;
}

void *layla_ccm_backend_init(void)
{
    mbedtls_ccm_context *ccm = mod_kmalloc(4096 /* sizeof(mbedtls_ccm_context) */);

    if(!ccm)
    {
        return NULL;
    }

    mbedtls_ccm_init(ccm);
    return (void *)ccm;
}

void layla_ccm_backend_free(void *ctx)
{
    if(ctx)
    {
        mbedtls_ccm_context *ccm = (mbedtls_ccm_context *)ctx;
        mbedtls_ccm_free(ccm);
        mod_kfree(ccm);
    }
}

int layla_ccm_backend_setkey(void *ctx, const unsigned char *key, unsigned int keylen)
{
    if(!ctx || !key)
    {
        return -1;
    }

    mbedtls_ccm_context *ccm = (mbedtls_ccm_context *)ctx;
    int ret = mbedtls_ccm_setkey(ccm, MBEDTLS_CIPHER_ID_AES, key, keylen * 8);

    return (ret == 0) ? 0 : -1;
}

int layla_ccm_backend_encrypt(void *ctx,
                              const unsigned char *iv, size_t iv_len,
                              const unsigned char *aad, size_t aad_len,
                              const unsigned char *input, size_t len,
                              unsigned char *output,
                              unsigned char *tag, size_t tag_len)
{
    if(!ctx)
    {
        return -1;
    }

    mbedtls_ccm_context *ccm = (mbedtls_ccm_context *)ctx;
    int ret = mbedtls_ccm_encrypt_and_tag(ccm, len, iv, iv_len,
                                          aad, aad_len,
                                          input, output, tag, tag_len);

    return (ret == 0) ? 0 : -1;
}

int layla_ccm_backend_decrypt(void *ctx,
                              const unsigned char *iv, size_t iv_len,
                              const unsigned char *aad, size_t aad_len,
                              const unsigned char *input, size_t len,
                              unsigned char *output,
                              const unsigned char *tag, size_t tag_len)
{
    if(!ctx)
    {
        return -1;
    }

    mbedtls_ccm_context *ccm = (mbedtls_ccm_context *)ctx;
    int ret = mbedtls_ccm_auth_decrypt(ccm, len, iv, iv_len,
                                       aad, aad_len,
                                       input, output, tag, tag_len);

    return (ret == 0) ? 0 : -1;
}


int layla_cmac_oneshot(const unsigned char *key, size_t keylen,
                       const unsigned char *data, size_t len,
                       unsigned char *out)
{
    const mbedtls_cipher_info_t *info = mbedtls_cipher_info_from_type(MBEDTLS_CIPHER_AES_128_ECB);

    if(!info)
    {
        return -1;
    }

    return (mbedtls_cipher_cmac(info, key, keylen * 8, data, len, out) == 0) ? 0 : -1;
}


/* ==========================================================================
 * Platform layer
 * ========================================================================== */

void mbedtls_platform_zeroize(void *buf, size_t len)
{
    if(buf && len > 0)
    {
        A_memset(buf, 0, len);
    }
}

int mbedtls_ct_memcmp(const void *a, const void *b, size_t n)
{
    return memcmp(a, b, n);
}

void mbedtls_zeroize_and_free(void *buf, size_t len)
{
    if(buf)
    {
        if(len > 0)
        {
            A_memset(buf, 0, len);
        }

        mod_kfree(buf);
    }
}

int  mbedtls_aesni_has_support(unsigned int ext)
{
    return 0;
}

int  mbedtls_aesni_crypt_ecb(void *ctx, int mode, const unsigned char input[16], unsigned char output[16])
{
    return -1;
}

void mbedtls_aesni_inverse_key(unsigned char *invkey, const unsigned char *fwdkey, int nr)
{
    return;
}

void mbedtls_aesni_setkey_enc(unsigned char *rk, const unsigned char *key, size_t bits)
{
    return;
}


/* ==========================================================================
 * Camellia & ARIA cipher stubs (never invoked by mac80211)
 * ========================================================================== */

void mbedtls_aria_init(void *ctx)
{
    return;
}

void mbedtls_aria_free(void *ctx)
{
    return;
}

int  mbedtls_aria_setkey_enc(void *ctx, const unsigned char *key, unsigned int bits)
{
    return -1;
}

int  mbedtls_aria_setkey_dec(void *ctx, const unsigned char *key, unsigned int bits)
{
    return -1;
}

int  mbedtls_aria_crypt_ecb(void *ctx, const unsigned char input[16], unsigned char output[16])
{
    return -1;
}

int  mbedtls_aria_crypt_cbc(void *ctx, int mode, size_t length, unsigned char iv[16], const unsigned char *input, unsigned char *output)
{
    return -1;
}

int  mbedtls_aria_crypt_cfb128(void *ctx, int mode, size_t length, size_t *iv_off, unsigned char iv[16], const unsigned char *input, unsigned char *output)
{
    return -1;
}

int  mbedtls_aria_crypt_ctr(void *ctx, size_t length, size_t *nc_off, unsigned char nonce_counter[16], unsigned char stream_block[16], const unsigned char *input, unsigned char *output)
{
    return -1;
}

void mbedtls_camellia_init(void *ctx)
{
    return;
}

void mbedtls_camellia_free(void *ctx)
{
    return;
}

int  mbedtls_camellia_setkey_enc(void *ctx, const unsigned char *key, unsigned int bits)
{
    return -1;
}

int  mbedtls_camellia_setkey_dec(void *ctx, const unsigned char *key, unsigned int bits)
{
    return -1;
}

int  mbedtls_camellia_crypt_ecb(void *ctx, const unsigned char input[16], unsigned char output[16])
{
    return -1;
}

int  mbedtls_camellia_crypt_cbc(void *ctx, int mode, size_t length, unsigned char iv[16], const unsigned char *input, unsigned char *output)
{
    return -1;
}

int  mbedtls_camellia_crypt_cfb128(void *ctx, int mode, size_t length, size_t *iv_off, unsigned char iv[16], const unsigned char *input, unsigned char *output)
{
    return -1;
}

int  mbedtls_camellia_crypt_ctr(void *ctx, size_t length, size_t *nc_off, unsigned char nonce_counter[16], unsigned char stream_block[16], const unsigned char *input, unsigned char *output)
{
    return -1;
}


/* ==========================================================================
 * CHACHA20 and POLY1305 stubs
 * ========================================================================== */

void mbedtls_chacha20_init(void *ctx)
{
    return;
}

void mbedtls_chacha20_free(void *ctx)
{
    return;
}

int  mbedtls_chacha20_setkey(void *ctx, const unsigned char key[32])
{
    return -1;
}

int  mbedtls_chacha20_starts(void *ctx, const unsigned char nonce[12], unsigned int counter)
{
    return -1;
}

int  mbedtls_chacha20_update(void *ctx, size_t size, const unsigned char *input, unsigned char *output)
{
    return -1;
}

void mbedtls_chachapoly_init(void *ctx)
{
    return;
}

void mbedtls_chachapoly_free(void *ctx)
{
    return;
}

int  mbedtls_chachapoly_setkey(void *ctx, const unsigned char key[32])
{
    return -1;
}

int  mbedtls_chachapoly_starts(void *ctx, const unsigned char nonce[12], int mode)
{
    return -1;
}

int  mbedtls_chachapoly_update_aad(void *ctx, const unsigned char *aad, size_t aad_len)
{
    return -1;
}

int  mbedtls_chachapoly_update(void *ctx, size_t len, const unsigned char *input, unsigned char *output)
{
    return -1;
}

int  mbedtls_chachapoly_finish(void *ctx, unsigned char tag[16])
{
    return -1;
}

int  mbedtls_chachapoly_encrypt_and_tag(void *ctx, size_t length, const unsigned char nonce[12], const unsigned char *aad, size_t aad_len, const unsigned char *input, unsigned char *output, unsigned char tag[16])
{
    return -1;
}

int  mbedtls_chachapoly_auth_decrypt(void *ctx, size_t length, const unsigned char nonce[12], const unsigned char *aad, size_t aad_len, const unsigned char *tag, const unsigned char *input, unsigned char *output)
{
    return -1;
}


/* ==========================================================================
 * Has stubs (GCM, MD5, RIPEMD, SHA-1, SHA-3)
 * ========================================================================== */

void mbedtls_gcm_init(void *ctx)
{
    return;
}

void mbedtls_gcm_free(void *ctx)
{
    return;
}

int  mbedtls_gcm_setkey(void *ctx, int cipher, const unsigned char *key, unsigned int bits)
{
    return -1;
}

int  mbedtls_gcm_starts(void *ctx, int mode, const unsigned char *iv, size_t iv_len)
{
    return -1;
}

int  mbedtls_gcm_update_ad(void *ctx, const unsigned char *add, size_t add_len)
{
    return -1;
}

int  mbedtls_gcm_update(void *ctx, size_t length, const unsigned char *input, unsigned char *output)
{
    return -1;
}

int  mbedtls_gcm_finish(void *ctx, unsigned char *tag, size_t tag_len)
{
    return -1;
}

int  mbedtls_gcm_crypt_and_tag(void *ctx, int mode, size_t length, const unsigned char *iv, size_t iv_len, const unsigned char *add, size_t add_len, const unsigned char *input, unsigned char *output, size_t tag_len, unsigned char *tag)
{
    return -1;
}

int  mbedtls_gcm_auth_decrypt(void *ctx, size_t length, const unsigned char *iv, size_t iv_len, const unsigned char *add, size_t add_len, const unsigned char *tag, size_t tag_len, const unsigned char *input, unsigned char *output)
{
    return -1;
}

void mbedtls_md5_init(void *ctx)
{
    return;
}

void mbedtls_md5_free(void *ctx)
{
    return;
}

void mbedtls_md5_clone(void *dst, const void *src)
{
    return;
}

int  mbedtls_md5_starts(void *ctx)
{
    return -1;
}

int  mbedtls_md5_update(void *ctx, const unsigned char *input, size_t ilen)
{
    return -1;
}

int  mbedtls_md5_finish(void *ctx, unsigned char output[16])
{
    return -1;
}

int  mbedtls_md5(const unsigned char *input, size_t ilen, unsigned char output[16])
{
    return -1;
}

void mbedtls_ripemd160_init(void *ctx)
{
    return;
}

void mbedtls_ripemd160_free(void *ctx)
{
    return;
}

void mbedtls_ripemd160_clone(void *dst, const void *src)
{
    return;
}

int  mbedtls_ripemd160_starts(void *ctx)
{
    return -1;
}

int  mbedtls_ripemd160_update(void *ctx, const unsigned char *input, size_t ilen)
{
    return -1;
}

int  mbedtls_ripemd160_finish(void *ctx, unsigned char output[20])
{
    return -1;
}

int  mbedtls_ripemd160(const unsigned char *input, size_t ilen, unsigned char output[20])
{
    return -1;
}

void mbedtls_sha1_init(void *ctx)
{
    return;
}

void mbedtls_sha1_free(void *ctx)
{
    return;
}

void mbedtls_sha1_clone(void *dst, const void *src)
{
    return;
}

int  mbedtls_sha1_starts(void *ctx)
{
    return -1;
}

int  mbedtls_sha1_update(void *ctx, const unsigned char *input, size_t ilen)
{
    return -1;
}

int  mbedtls_sha1_finish(void *ctx, unsigned char output[20])
{
    return -1;
}

int  mbedtls_sha1(const unsigned char *input, size_t ilen, unsigned char output[20])
{
    return -1;
}

void mbedtls_sha3_init(void *ctx)
{
    return;
}

void mbedtls_sha3_free(void *ctx)
{
    return;
}

void mbedtls_sha3_clone(void *dst, const void *src)
{
    return;
}

int  mbedtls_sha3_starts(void *ctx, int variant)
{
    return -1;
}

int  mbedtls_sha3_update(void *ctx, const unsigned char *input, size_t ilen)
{
    return -1;
}

int  mbedtls_sha3_finish(void *ctx, unsigned char *output, size_t olen)
{
    return -1;
}

int  mbedtls_sha3(int variant, const unsigned char *input, size_t ilen, unsigned char *output, size_t olen)
{
    return -1;
}


/* ==========================================================================
 * MISC
 * ========================================================================== */

int psa_status_to_mbedtls(int status)
{
    return status;
}

int psa_generic_status_to_mbedtls(int status, int cipher_err, int key_err)
{
    return status;
}

int psa_to_md_errors(int status)
{
    return status;
}

