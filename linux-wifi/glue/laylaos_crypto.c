#include <linux/crypto.h>
#include <linux/scatterlist.h>
#include <crypto/skcipher.h>
#include <crypto/aead.h>
#include <crypto/aes-cbc-macs.h>
#include "laylaos_glue.h"


struct layla_crypto_handle
{
    struct crypto_aead base;
    void *mbedtls_context_token;
    u8 key[32];
    unsigned int keylen;
    unsigned int authsize;
};


/* ==========================================================================
 * AEAD ENGINE
 * ========================================================================== */

extern void *layla_aes_backend_init(void);
extern void  layla_aes_backend_free(void *ctx);
extern int   layla_aes_backend_setkey(void *ctx, const u8 *key, unsigned int keylen);
extern int   layla_aes_backend_crypt_ctr(void *ctx, unsigned int len, u8 *iv, const u8 *src, u8 *dst);

extern void *layla_ccm_backend_init(void);
extern void  layla_ccm_backend_free(void *ctx);
extern int   layla_ccm_backend_setkey(void *ctx, const u8 *key, unsigned int keylen);
extern int   layla_ccm_backend_encrypt(void *ctx,
                                       const u8 *iv, size_t iv_len,
                                       const u8 *aad, size_t aad_len,
                                       const u8 *input, size_t len,
                                       u8 *output,
                                       u8 *tag, size_t tag_len);
extern int   layla_ccm_backend_decrypt(void *ctx,
                                       const u8 *iv, size_t iv_len,
                                       const u8 *aad, size_t aad_len,
                                       const u8 *input, size_t len,
                                       u8 *output,
                                       const u8 *tag, size_t tag_len);

extern int layla_cmac_oneshot(const unsigned char *key, size_t keylen,
                       const unsigned char *data, size_t len,
                       unsigned char *out);

/*
 * Helper function.
 * Copies linear bytes out of a chained scatterlist.
 */
static void sg_copy_to_flat(struct scatterlist *sg, u8 *dst, size_t total_len)
{
    size_t copied = 0;

    while(sg && copied < total_len)
    {
        u8 *virt = (u8 *)sg_virt(sg);
        size_t chunk = sg->length;

        if(copied + chunk > total_len)
        {
            chunk = total_len - copied;
        }

        if(virt && chunk > 0)
        {
            A_memcpy(dst + copied, virt, chunk);
        }

        copied += chunk;
        sg = sg_next(sg);
    }
}

/*
 * Helper function.
 * Copies linear bytes back into a chained scatterlist.
 */
static void sg_copy_from_flat(struct scatterlist *sg, const u8 *src, size_t total_len)
{
    size_t copied = 0;

    while(sg && copied < total_len)
    {
        u8 *virt = (u8 *)sg_virt(sg);
        size_t chunk = sg->length;

        if(copied + chunk > total_len)
        {
            chunk = total_len - copied;
        }

        if(virt && chunk > 0)
        {
            A_memcpy(virt, src + copied, chunk);
        }

        copied += chunk;
        sg = sg_next(sg);
    }
}

struct crypto_aead *crypto_alloc_aead(const char *alg_name, u32 type, u32 mask)
{
    struct layla_crypto_handle *h = mod_kmalloc(sizeof(struct layla_crypto_handle));

    if(!h)
    {
        return NULL;
    }

    A_memset(h, 0, sizeof(struct layla_crypto_handle));
    h->base.authsize = 8;
    h->authsize = 8;    /* Default WPA2-CCMP MIC tag size is 8 bytes */
    h->mbedtls_context_token = layla_ccm_backend_init();

    if(!h->mbedtls_context_token)
    {
        mod_kfree(h);
        return NULL;
    }

    return &h->base;
}

int crypto_aead_setkey(struct crypto_aead *tfm, const u8 *key, unsigned int keylen)
{
    struct layla_crypto_handle *h = (struct layla_crypto_handle *)tfm;

    if(!h || keylen > 32)
    {
        return -EINVAL;
    }

    A_memcpy(h->key, key, keylen);
    h->keylen = keylen;

    return layla_ccm_backend_setkey(h->mbedtls_context_token, key, keylen);
}

int crypto_aead_setauthsize(struct crypto_aead *tfm, unsigned int authsize)
{
    struct layla_crypto_handle *h = (struct layla_crypto_handle *)tfm;

    if(h)
    {
        h->base.authsize = authsize;
        h->authsize = authsize;
    }

    return 0;
}

int crypto_aead_encrypt(struct aead_request *req)
{
    struct layla_crypto_handle *h = (struct layla_crypto_handle *)req->base.tfm;

    if(!h)
    {
        return -EINVAL;
    }

    // On encrypt, req->cryptlen is the plaintext payload length (excludes tag)
    size_t aad_len   = req->assoclen;
    size_t plain_len = req->cryptlen;
    size_t tag_len   = h->authsize ? h->authsize : 8;
    size_t total_in  = aad_len + plain_len;
    size_t total_out = aad_len + plain_len + tag_len;

    u8 *flat_buf = mod_kmalloc(total_out < 4096 ? 4096 : total_out);

    if(!flat_buf)
    {
        return -ENOMEM;
    }

    sg_copy_to_flat(req->src, flat_buf, total_in);

    u8 *aad   = flat_buf;
    u8 *plain = flat_buf + aad_len;
    u8 *tag   = flat_buf + aad_len + plain_len;

    // Linux ccm(aes) puts the 13-byte nonce at req->iv + 1
    int ret = layla_ccm_backend_encrypt(h->mbedtls_context_token,
                                        req->iv + 1, 13,
                                        aad, aad_len,
                                        plain, plain_len,
                                        plain,
                                        tag, tag_len);

    if(ret == 0)
    {
        sg_copy_from_flat(req->dst, flat_buf, total_out);
    }

    mod_kfree(flat_buf);
    return ret;
}

int crypto_aead_decrypt(struct aead_request *req)
{
    struct layla_crypto_handle *h = (struct layla_crypto_handle *)req->base.tfm;

    if(!h)
    {
        return -EINVAL;
    }

    // On decrypt, req->cryptlen INCLUDES the trailing tag_len bytes
    size_t aad_len    = req->assoclen;
    size_t tag_len    = h->authsize ? h->authsize : 8;

    if(req->cryptlen < tag_len)
    {
        return -EINVAL;
    }

    size_t cipher_len = req->cryptlen - tag_len;
    size_t total_in   = aad_len + req->cryptlen;

    u8 *flat_buf = mod_kmalloc(total_in < 4096 ? 4096 : total_in);

    if(!flat_buf)
    {
        return -ENOMEM;
    }

    sg_copy_to_flat(req->src, flat_buf, total_in);

    u8 *aad    = flat_buf;
    u8 *cipher = flat_buf + aad_len;
    u8 *tag    = flat_buf + aad_len + cipher_len;

    int ret = layla_ccm_backend_decrypt(h->mbedtls_context_token,
                                        req->iv + 1, 13,
                                        aad, aad_len,
                                        cipher, cipher_len,
                                        cipher,
                                        tag, tag_len);

    if(ret == 0)
    {
        sg_copy_from_flat(req->dst, flat_buf, aad_len + cipher_len);
    }

    mod_kfree(flat_buf);
    return ret;
}

void crypto_destroy_tfm(void *mem, struct crypto_tfm *tfm)
{
    if(mem)
    {
        struct layla_crypto_handle *h = (struct layla_crypto_handle *)mem;

        if(h->mbedtls_context_token)
        {
            layla_ccm_backend_free(h->mbedtls_context_token);
        }

        mod_kfree(h);
    }
}

struct crypto_skcipher *crypto_alloc_skcipher(const char *alg_name, u32 type, u32 mask)
{
    extern void *layla_aes_backend_init(void);
    void *mbedtls_ctx = layla_aes_backend_init();
    return (struct crypto_skcipher *)mbedtls_ctx;
}

int crypto_skcipher_setkey(struct crypto_skcipher *tfm, const u8 *key, unsigned int keylen)
{
    return layla_aes_backend_setkey((void *)tfm, key, keylen);
}

int crypto_skcipher_decrypt(struct skcipher_request *req)
{
    void *ctx = (void *)crypto_skcipher_reqtfm(req);

    if(!ctx || !req || req->cryptlen == 0)
    {
        return -EINVAL;
    }

    u8 *flat_buf = mod_kmalloc(req->cryptlen < 4096 ? 4096 : req->cryptlen);

    if(!flat_buf)
    {
        return -ENOMEM;
    }

    sg_copy_to_flat(req->src, flat_buf, req->cryptlen);

    int ret = layla_aes_backend_crypt_ctr(ctx, req->cryptlen, req->iv, flat_buf, flat_buf);

    if(ret == 0)
    {
        sg_copy_from_flat(req->dst, flat_buf, req->cryptlen);
    }

    mod_kfree(flat_buf);
    return ret;
}

int crypto_skcipher_encrypt(struct skcipher_request *req)
{
    return crypto_skcipher_decrypt(req);
}

int __crypto_memneq(const void *a, const void *b, size_t size)
{
    return memcmp(a, b, size);
}

void __crypto_xor(u8 *dst, const u8 *src1, const u8 *src2, unsigned int size)
{
    while(size--)
    {
        *dst++ = *src1++ ^ *src2++;
    }
}


/* ==========================================================================
 * ARC4 ENGINE (Resolves WEP/TKIP for mac80211)
 * ========================================================================== */

struct layla_arc4_ctx
{
    unsigned char state[256];
    unsigned char x;
    unsigned char y;
};

void arc4_setkey(void *ctx, const unsigned char *key, unsigned int keylen)
{
    if(!ctx || !key || keylen == 0)
    {
        return;
    }

    struct layla_arc4_ctx *actx = (struct layla_arc4_ctx *)ctx;
    unsigned char num = 0;

    // initialize the S-box state grid
    for(int i = 0; i < 256; i++)
    {
        actx->state[i] = i;
    }

    actx->x = 0;
    actx->y = 0;

    // permute the state array using the requested key key strings
    for(int i = 0; i < 256; i++)
    {
        num = (num + actx->state[i] + key[i % keylen]) & 0xFF;

        // byte-swap
        unsigned char temp = actx->state[i];
        actx->state[i] = actx->state[num];
        actx->state[num] = temp;
    }
}

void arc4_crypt(void *ctx, unsigned char *dst, const unsigned char *src, unsigned int len)
{
    if(!ctx || !dst || !src || len == 0)
    {
        return;
    }

    struct layla_arc4_ctx *actx = (struct layla_arc4_ctx *)ctx;
    unsigned char x = actx->x;
    unsigned char y = actx->y;
    unsigned char *s = actx->state;
    
    for(unsigned int i = 0; i < len; i++)
    {
        x = (x + 1) & 0xFF;
        y = (y + s[x]) & 0xFF;

        // swap S-box state indices
        unsigned char temp = s[x];
        s[x] = s[y];
        s[y] = temp;

        // generate pseudo-random keystream byte and XOR with source packet stream
        unsigned char k = s[(s[x] + s[y]) & 0xFF];
        dst[i] = src[i] ^ k;
    }

    // save state bounds back to the context frame
    actx->x = x;
    actx->y = y;
}

