#include <stdint.h>
#include <string.h>


/**********************************************************
 * Helper SHA1 functions
 **********************************************************/

struct sha1_ctx
{
    uint32_t state[5];
    uint64_t count;
    uint8_t  buffer[64];
};

#define ROL32(value, bits) (((value) << (bits)) | ((value) >> (32 - (bits))))

static void sha1_transform(uint32_t *state, const uint8_t *block)
{
    uint32_t w[80], a, b, c, d, e, t;
    int i;

    for(i = 0; i < 16; i++)
    {
        w[i] = ((uint32_t)block[i * 4] << 24) |
               ((uint32_t)block[i * 4 + 1] << 16) |
               ((uint32_t)block[i * 4 + 2] << 8) |
               (uint32_t)block[i * 4 + 3];
    }

    for(i = 16; i < 80; i++)
    {
        w[i] = ROL32(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
    }

    a = state[0];
    b = state[1];
    c = state[2];
    d = state[3];
    e = state[4];

    for(i = 0; i < 80; i++)
    {
        if(i < 20)
        {
            t = ((b & c) | ((~b) & d)) + 0x5A827999;
        }
        else if(i < 40)
        {
            t = (b ^ c ^ d) + 0x6ED9EBA1;
        }
        else if(i < 60)
        {
            t = ((b & c) | (b & d) | (c & d)) + 0x8F1BBCDC;
        }
        else
        {
            t = (b ^ c ^ d) + 0xCA62C1D6;
        }

        t += ROL32(a, 5) + e + w[i];
        e = d;
        d = c;
        c = ROL32(b, 30);
        b = a;
        a = t;
    }

    state[0] += a;
    state[1] += b;
    state[2] += c;
    state[3] += d;
    state[4] += e;
}

static void sha1_init(struct sha1_ctx *ctx)
{
    ctx->state[0] = 0x67452301;
    ctx->state[1] = 0xEFCDAB89;
    ctx->state[2] = 0x98BADCFE;
    ctx->state[3] = 0x10325476;
    ctx->state[4] = 0xC3D2E1F0;
    ctx->count = 0;
}

static void sha1_update(struct sha1_ctx *ctx, const uint8_t *data, size_t len)
{
    size_t idx = (size_t)(ctx->count & 63);
    ctx->count += len;

    size_t i = 0;

    if(idx && idx + len >= 64)
    {
        memcpy(ctx->buffer + idx, data, 64 - idx);
        sha1_transform(ctx->state, ctx->buffer);
        i = 64 - idx;
        idx = 0;
    }

    while(i + 64 <= len)
    {
        sha1_transform(ctx->state, data + i);
        i += 64;
    }

    if(i < len)
    {
        memcpy(ctx->buffer + idx, data + i, len - i);
    }
}

static void sha1_final(struct sha1_ctx *ctx, uint8_t *out)
{
    uint64_t total_bits = ctx->count * 8;
    uint8_t pad = 0x80;
    int i;

    sha1_update(ctx, &pad, 1);
    pad = 0x00;

    while((ctx->count & 63) != 56)
    {
        sha1_update(ctx, &pad, 1);
    }

    uint8_t len_bytes[8];

    for(i = 0; i < 8; i++)
    {
        len_bytes[i] = (uint8_t)(total_bits >> ((7 - i) * 8));
    }

    sha1_update(ctx, len_bytes, 8);

    for(i = 0; i < 5; i++)
    {
        out[i * 4]     = (uint8_t)(ctx->state[i] >> 24);
        out[i * 4 + 1] = (uint8_t)(ctx->state[i] >> 16);
        out[i * 4 + 2] = (uint8_t)(ctx->state[i] >> 8);
        out[i * 4 + 3] = (uint8_t)(ctx->state[i]);
    }
}

static void hmac_sha1(const uint8_t *key, size_t key_len,
                      const uint8_t *data, size_t data_len,
                      uint8_t *out)
{
    uint8_t k_pad[64], tk[20];
    int i;
    struct sha1_ctx ctx;

    if(key_len > 64)
    {
        sha1_init(&ctx);
        sha1_update(&ctx, key, key_len);
        sha1_final(&ctx, tk);
        key = tk;
        key_len = 20;
    }

    memset(k_pad, 0, 64);
    memcpy(k_pad, key, key_len);

    for(i = 0; i < 64; i++)
    {
        k_pad[i] ^= 0x36;
    }

    sha1_init(&ctx);
    sha1_update(&ctx, k_pad, 64);
    sha1_update(&ctx, data, data_len);
    sha1_final(&ctx, out);

    memset(k_pad, 0, 64);
    memcpy(k_pad, key, key_len);

    for(i = 0; i < 64; i++)
    {
        k_pad[i] ^= 0x5C;
    }

    sha1_init(&ctx);
    sha1_update(&ctx, k_pad, 64);
    sha1_update(&ctx, out, 20);
    sha1_final(&ctx, out);
}


/**********************************************************
 * Derive 32-byte PMK from Passphrase + SSID
 **********************************************************/

int derive_pmk(const char *passphrase, const char *ssid, uint8_t *out_pmk)
{
    size_t pass_len = strlen(passphrase);
    size_t ssid_len = strlen(ssid);
    uint8_t salt[36];

    if(ssid_len > 32)
    {
        ssid_len = 32;
    }

    memcpy(salt, ssid, ssid_len);

    for(uint32_t block = 1; block <= 2; block++)
    {
        salt[ssid_len]     = (uint8_t)(block >> 24);
        salt[ssid_len + 1] = (uint8_t)(block >> 16);
        salt[ssid_len + 2] = (uint8_t)(block >> 8);
        salt[ssid_len + 3] = (uint8_t)(block);

        uint8_t u[20], acc[20];

        hmac_sha1((const uint8_t *)passphrase, pass_len, salt, ssid_len + 4, u);
        memcpy(acc, u, 20);

        for(int iter = 1; iter < 4096; iter++)
        {
            hmac_sha1((const uint8_t *)passphrase, pass_len, u, 20, u);

            for(int j = 0; j < 20; j++)
            {
                acc[j] ^= u[j];
            }
        }

        size_t copy_len = (block == 1) ? 20 : 12;

        memcpy(out_pmk + (block - 1) * 20, acc, copy_len);
    }

    return 1;
}


/**********************************************************
 * Derive 48-byte PTK
 **********************************************************/

void derive_ptk(const uint8_t *pmk,
                const uint8_t *sta_mac, const uint8_t *bssid,
                const uint8_t *snonce, const uint8_t *anonce,
                uint8_t *out_ptk)
{
    uint8_t input[128];
    const char *label = "Pairwise key expansion";
    size_t pos = 0;

    memcpy(input + pos, label, strlen(label) + 1);
    pos += strlen(label) + 1;

    if(memcmp(sta_mac, bssid, 6) < 0)
    {
        memcpy(input + pos, sta_mac, 6);
        memcpy(input + pos + 6, bssid, 6);
    }
    else
    {
        memcpy(input + pos, bssid, 6);
        memcpy(input + pos + 6, sta_mac, 6);
    }

    pos += 12;

    if(memcmp(snonce, anonce, 32) < 0)
    {
        memcpy(input + pos, snonce, 32);
        memcpy(input + pos + 32, anonce, 32);
    }
    else
    {
        memcpy(input + pos, anonce, 32);
        memcpy(input + pos + 32, snonce, 32);
    }

    pos += 64;

    uint8_t digest[20];

    for(uint8_t i = 0; i < 3; i++)
    {
        input[pos] = i;
        hmac_sha1(pmk, 32, input, pos + 1, digest);

        size_t copy_len = (i == 2) ? 8 : 20;

        memcpy(out_ptk + (i * 20), digest, copy_len);
    }
}


/**********************************************************
 * Compute 16-byte EAPOL-Key MIC using KCK
 **********************************************************/

void compute_eapol_mic(const uint8_t *kck, uint8_t *eapol_pkt, size_t eapol_len,
                       uint8_t *out_mic)
{
    uint8_t full_hmac[20];
    hmac_sha1(kck, 16, eapol_pkt, eapol_len, full_hmac);
    memcpy(out_mic, full_hmac, 16);
}


/* ==========================================================================
 * AES-128 & NIST RFC 3394 key unwrap (For WPA2 GTK Extraction)
 * ========================================================================== */

static const uint8_t aes_sbox[256] =
{
    0x63,0x7c,0x77,0x7b,0xf2,0x6b,0x6f,0xc5,0x30,0x01,0x67,0x2b,0xfe,0xd7,0xab,0x76,
    0xca,0x82,0xc9,0x7d,0xfa,0x59,0x47,0xf0,0xad,0xd4,0xa2,0xaf,0x9c,0xa4,0x72,0xc0,
    0xb7,0xfd,0x93,0x26,0x36,0x3f,0xf7,0xcc,0x34,0xa5,0xe5,0xf1,0x71,0xd8,0x31,0x15,
    0x04,0xc7,0x23,0xc3,0x18,0x96,0x05,0x9a,0x07,0x12,0x80,0xe2,0xeb,0x27,0xb2,0x75,
    0x09,0x83,0x2c,0x1a,0x1b,0x6e,0x5a,0xa0,0x52,0x3b,0xd6,0xb3,0x29,0xe3,0x2f,0x84,
    0x53,0xd1,0x00,0xed,0x20,0xfc,0xb1,0x5b,0x6a,0xcb,0xbe,0x39,0x4a,0x4c,0x58,0xcf,
    0xd0,0xef,0xaa,0xfb,0x43,0x4d,0x33,0x85,0x45,0xf9,0x02,0x7f,0x50,0x3c,0x9f,0xa8,
    0x51,0xa3,0x40,0x8f,0x92,0x9d,0x38,0xf5,0xbc,0xb6,0xda,0x21,0x10,0xff,0xf3,0xd2,
    0xcd,0x0c,0x13,0xec,0x5f,0x97,0x44,0x17,0xc4,0xa7,0x7e,0x3d,0x64,0x5d,0x19,0x73,
    0x60,0x81,0x4f,0xdc,0x22,0x2a,0x90,0x88,0x46,0xee,0xb8,0x14,0xde,0x5e,0x0b,0xdb,
    0xe0,0x32,0x3a,0x0a,0x49,0x06,0x24,0x5c,0xc2,0xd3,0xac,0x62,0x91,0x95,0xe4,0x79,
    0xe7,0xc8,0x37,0x6d,0x8d,0xd5,0x4e,0xa9,0x6c,0x56,0xf4,0xea,0x65,0x7a,0xae,0x08,
    0xba,0x78,0x25,0x2e,0x1c,0xa6,0xb4,0xc6,0xe8,0xdd,0x74,0x1f,0x4b,0xbd,0x8b,0x8a,
    0x70,0x3e,0xb5,0x66,0x48,0x03,0xf6,0x0e,0x61,0x35,0x57,0xb9,0x86,0xc1,0x1d,0x9e,
    0xe1,0xf8,0x98,0x11,0x69,0xd9,0x8e,0x94,0x9b,0x1e,0x87,0xe9,0xce,0x55,0x28,0xdf,
    0x8c,0xa1,0x89,0x0d,0xbf,0xe6,0x42,0x68,0x41,0x99,0x2d,0x0f,0xb0,0x54,0xbb,0x16
};

static const uint8_t aes_rsbox[256] =
{
    0x52,0x09,0x6a,0xd5,0x30,0x36,0xa5,0x38,0xbf,0x40,0xa3,0x9e,0x81,0xf3,0xd7,0xfb,
    0x7c,0xe3,0x39,0x82,0x9b,0x2f,0xff,0x87,0x34,0x8e,0x43,0x44,0xc4,0xde,0xe9,0xcb,
    0x54,0x7b,0x94,0x32,0xa6,0xc2,0x23,0x3d,0xee,0x4c,0x95,0x0b,0x42,0xfa,0xc3,0x4e,
    0x08,0x2e,0xa1,0x66,0x28,0xd9,0x24,0xb2,0x76,0x5b,0xa2,0x49,0x6d,0x8b,0xd1,0x25,
    0x72,0xf8,0xf6,0x64,0x86,0x68,0x98,0x16,0xd4,0xa4,0x5c,0xcc,0x5d,0x65,0xb6,0x92,
    0x6c,0x70,0x48,0x50,0xfd,0xed,0xb9,0xda,0x5e,0x15,0x46,0x57,0xa7,0x8d,0x9d,0x84,
    0x90,0xd8,0xab,0x00,0x8c,0xbc,0xd3,0x0a,0xf7,0xe4,0x58,0x05,0xb8,0xb3,0x45,0x06,
    0xd0,0x2c,0x1e,0x8f,0xca,0x3f,0x0f,0x02,0xc1,0xaf,0xbd,0x03,0x01,0x13,0x8a,0x6b,
    0x3a,0x91,0x11,0x41,0x4f,0x67,0xdc,0xea,0x97,0xf2,0xcf,0xce,0xf0,0xb4,0xe6,0x73,
    0x96,0xac,0x74,0x22,0xe7,0xad,0x35,0x85,0xe2,0xf9,0x37,0xe8,0x1c,0x75,0xdf,0x6e,
    0x47,0xf1,0x1a,0x71,0x1d,0x29,0xc5,0x89,0x6f,0xb7,0x62,0x0e,0xaa,0x18,0xbe,0x1b,
    0xfc,0x56,0x3e,0x4b,0xc6,0xd2,0x79,0x20,0x9a,0xdb,0xc0,0xfe,0x78,0xcd,0x5a,0xf4,
    0x1f,0xdd,0xa8,0x33,0x88,0x07,0xc7,0x31,0xb1,0x12,0x10,0x59,0x27,0x80,0xec,0x5f,
    0x60,0x51,0x7f,0xa9,0x19,0xb5,0x4a,0x0d,0x2d,0xe5,0x7a,0x9f,0x93,0xc9,0x9c,0xef,
    0xa0,0xe0,0x3b,0x4d,0xae,0x2a,0xf5,0xb0,0xc8,0xeb,0xbb,0x3c,0x83,0x53,0x99,0x61,
    0x17,0x2b,0x04,0x7e,0xba,0x77,0xd6,0x26,0xe1,0x69,0x14,0x63,0x55,0x21,0x0c,0x7d
};

static const uint8_t aes_rcon[11] =
{
    0x00, 0x01, 0x02, 0x04, 0x08, 0x10, 0x20, 0x40, 0x80, 0x1b, 0x36
};

static uint8_t gf_mul(uint8_t a, uint8_t b)
{
    uint8_t p = 0;

    for(int i = 0; i < 8; i++)
    {
        if(b & 1)
        {
            p ^= a;
        }

        uint8_t hi = a & 0x80;

        a <<= 1;

        if(hi)
        {
            a ^= 0x1b;
        }

        b >>= 1;
    }

    return p;
}

static void aes128_key_expansion(const uint8_t key[16], uint8_t rk[176])
{
    memcpy(rk, key, 16);

    int bytes = 16, rcon_i = 1;
    uint8_t t[4];

    while(bytes < 176)
    {
        memcpy(t, rk + bytes - 4, 4);

        if(bytes % 16 == 0)
        {
            uint8_t k = t[0];
            t[0] = aes_sbox[t[1]] ^ aes_rcon[rcon_i++];
            t[1] = aes_sbox[t[2]];
            t[2] = aes_sbox[t[3]];
            t[3] = aes_sbox[k];
        }

        for(int i = 0; i < 4; i++)
        {
            rk[bytes] = rk[bytes - 16] ^ t[i];
            bytes++;
        }
    }
}

static void aes128_decrypt_block(const uint8_t rk[176], const uint8_t in[16], uint8_t out[16])
{
    uint8_t s[16];

    for(int i = 0; i < 16; i++)
    {
        s[i] = in[i] ^ rk[160 + i];
    }

    for(int round = 9; round >= 0; round--)
    {
        /* InvShiftRows */
        uint8_t tmp[16];
        tmp[0]  = s[0];  tmp[4]  = s[4];  tmp[8]  = s[8];  tmp[12] = s[12];
        tmp[1]  = s[13]; tmp[5]  = s[1];  tmp[9]  = s[5];  tmp[13] = s[9];
        tmp[2]  = s[10]; tmp[6]  = s[14]; tmp[10] = s[2];  tmp[14] = s[6];
        tmp[3]  = s[7];  tmp[7]  = s[11]; tmp[11] = s[15]; tmp[15] = s[3];

        /* InvSubBytes + AddRoundKey */
        for(int i = 0; i < 16; i++)
        {
            s[i] = aes_rsbox[tmp[i]] ^ rk[round * 16 + i];
        }

        if(round > 0)
        {
            /* InvMixColumns */
            for(int c = 0; c < 4; c++)
            {
                uint8_t a0 = s[c*4], a1 = s[c*4+1], a2 = s[c*4+2], a3 = s[c*4+3];
                s[c*4]   = gf_mul(a0,14) ^ gf_mul(a1,11) ^ gf_mul(a2,13) ^ gf_mul(a3,9);
                s[c*4+1] = gf_mul(a0,9)  ^ gf_mul(a1,14) ^ gf_mul(a2,11) ^ gf_mul(a3,13);
                s[c*4+2] = gf_mul(a0,13) ^ gf_mul(a1,9)  ^ gf_mul(a2,14) ^ gf_mul(a3,11);
                s[c*4+3] = gf_mul(a0,11) ^ gf_mul(a1,13) ^ gf_mul(a2,9)  ^ gf_mul(a3,14);
            }
        }
    }

    memcpy(out, s, 16);
}

/*
 * NIST RFC 3394 AES-128 Key Unwrap: unwraps 'n' 64-bit blocks (cipher_len = (n+1)*8)
 */
int aes_key_unwrap(const uint8_t kek[16], const uint8_t *cipher, size_t cipher_len, uint8_t *plain)
{
    if(cipher_len < 24 || (cipher_len % 8) != 0)
    {
        return -1;
    }

    size_t n = (cipher_len / 8) - 1;
    uint8_t a[8], b[16], rk[176];

    aes128_key_expansion(kek, rk);

    memcpy(a, cipher, 8);
    memcpy(plain, cipher + 8, n * 8);

    for(int j = 5; j >= 0; j--)
    {
        for(size_t i = n; i >= 1; i--)
        {
            uint64_t t = (uint64_t)(n * j + i);
            memcpy(b, a, 8);

            for(int k = 0; k < 8; k++)
            {
                b[7 - k] ^= (uint8_t)(t >> (k * 8));
            }

            memcpy(b + 8, plain + (i - 1) * 8, 8);
            aes128_decrypt_block(rk, b, b);
            memcpy(a, b, 8);
            memcpy(plain + (i - 1) * 8, b + 8, 8);
        }
    }

    /* Verify standard RFC 3394 64-bit integrity check value (0xA6A6A6A6A6A6A6A6) */
    for(int i = 0; i < 8; i++)
    {
        if(a[i] != 0xA6)
        {
            return -1;
        }
    }

    return (int)(n * 8);
}

/*
 * Extract GTK KDE (00-0F-AC-01) from unwrapped EAPOL Message 3/4 Key Data
 */
int extract_gtk_from_keydata(const uint8_t *data, size_t len,
                             uint8_t out_gtk[32], int *out_key_idx)
{
    size_t pos = 0;

    while(pos + 2 <= len)
    {
        uint8_t tag = data[pos];
        uint8_t elen = data[pos + 1];

        if(pos + 2 + elen > len)
        {
            break;
        }

        /* Vendor Specific KDE (0xDD) + IEEE OUI 00:0F:AC + Type 01 (GTK) */
        if(tag == 0xDD && elen >= 6 &&
            data[pos + 2] == 0x00 && data[pos + 3] == 0x0F &&
            data[pos + 4] == 0xAC && data[pos + 5] == 0x01)
        {
            int key_id = data[pos + 6] & 0x03;
            size_t gtk_len = elen - 6;

            if(gtk_len > 32)
            {
                gtk_len = 32;
            }

            memcpy(out_gtk, data + pos + 8, gtk_len);
            *out_key_idx = key_id;

            return (int)gtk_len;
        }

        pos += 2 + elen;
    }

    return -1;
}

