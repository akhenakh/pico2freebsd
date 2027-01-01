/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Milestone M7c: SSH RSA public-key authentication for the FreeBSD/RP2350
 * kernel sshd.  The authorized key is seeded into the ramfs at
 * /etc/authorized_keys, parsed as OpenSSH text, and verified with mbedTLS
 * RSASSA-PKCS1-v1_5 over the SSH userauth request.
 */
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/errno.h>
#include <sys/malloc.h>

#include <mbedtls/base64.h>
#include <mbedtls/md.h>
#include <mbedtls/rsa.h>
#include <mbedtls/sha1.h>
#include <mbedtls/sha256.h>
#include <mbedtls/sha512.h>

#include "m7c_authorized_key.h"

extern int rp_m4_mkdir(const char *path);
extern int rp_m4_write_file(const char *path, const char *data, size_t len);
extern int rp_m4_read_file(const char *path, char *out, size_t cap);
extern const void *rp_flash_key_ptr(unsigned slot, size_t *lenp);
extern int rp_flash_key_save(unsigned slot, const void *data, size_t len);

static bool
ssh_get_string(const uint8_t **pp, const uint8_t *end,
    const uint8_t **out, size_t *outlen)
{
	const uint8_t *p = *pp;
	uint32_t n;

	if (end - p < 4)
		return (false);
	n = ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
	    ((uint32_t)p[2] << 8) | p[3];
	p += 4;
	if ((size_t)(end - p) < n)
		return (false);
	*out = p;
	*outlen = n;
	*pp = p + n;
	return (true);
}

static bool
ssh_get_mpint(const uint8_t **pp, const uint8_t *end,
    const uint8_t **out, size_t *outlen)
{
	const uint8_t *p;
	size_t len;

	if (!ssh_get_string(pp, end, &p, &len))
		return (false);
	if (len > 0 && p[0] == 0) {
		p++;
		len--;
	}
	if (len == 0)
		return (false);
	*out = p;
	*outlen = len;
	return (true);
}

static uint8_t m7c_auth_blob[768];
static char m7c_auth_line[1024];
static unsigned char m7c_auth_b64[768];

int
rp_m7c_auth_seed(void)
{
	size_t len = 0;
	const char *line;

	(void)rp_m4_mkdir("/etc");
	line = rp_flash_key_ptr(0, &len);
	if (line != NULL && len > 0 && len < sizeof(m7c_auth_line)) {
		memcpy(m7c_auth_line, line, len);
		m7c_auth_line[len] = '\0';
		printf("rp2350: loaded authorized_keys from flash\n");
		return (rp_m4_write_file("/etc/authorized_keys",
		    m7c_auth_line, len));
	}
	line = m7c_authorized_key_line;
	len = strlen(line);
	(void)rp_flash_key_save(0, line, len);
	return (rp_m4_write_file("/etc/authorized_keys", line, len));
}

static int
m7c_load_authorized_blob(uint8_t *blob, size_t cap, size_t *blob_len)
{
	char *line = m7c_auth_line;
	const char *b64, *end;
	size_t b64len;
	int n, ret;
	unsigned char *tmp = m7c_auth_b64;
	size_t olen = 0;

	n = rp_m4_read_file("/etc/authorized_keys", line, sizeof(m7c_auth_line));
	if (n <= 0)
		return (-1);
	line[n] = '\0';
	b64 = strchr(line, ' ');
	if (b64 == NULL)
		return (-1);
	while (*b64 == ' ' || *b64 == '\t')
		b64++;
	end = b64;
	while (*end != '\0' && *end != ' ' && *end != '\t' &&
	    *end != '\r' && *end != '\n')
		end++;
	b64len = (size_t)(end - b64);
	if (b64len == 0 || b64len >= sizeof(m7c_auth_b64))
		return (-1);
	ret = mbedtls_base64_decode(tmp, sizeof(m7c_auth_b64), &olen,
	    (const unsigned char *)b64, b64len);
	if (ret != 0 || olen > cap)
		return (-1);
	memcpy(blob, tmp, olen);
	*blob_len = olen;
	return (0);
}

int
rp_m7c_authorized_key_matches(const uint8_t *keyblob, size_t keyblob_len)
{
	size_t auth_len;

	if (m7c_load_authorized_blob(m7c_auth_blob, sizeof(m7c_auth_blob),
	    &auth_len) != 0)
		return (0);
	return (auth_len == keyblob_len &&
	    memcmp(m7c_auth_blob, keyblob, auth_len) == 0);
}

int
rp_m7c_verify_pubkey(const uint8_t *keyblob, size_t keyblob_len,
    const uint8_t *sigblob, size_t sigblob_len,
    const uint8_t *session_id, size_t session_id_len,
    const uint8_t *signed_data, size_t signed_data_len)
{
	const uint8_t *p, *end, *alg, *pkey, *inner_alg, *sig;
	size_t alg_len, pkey_len, inner_alg_len, sig_len;
	size_t elen, nlen;
	const uint8_t *e, *n;
	mbedtls_rsa_context rsa;
	mbedtls_md_type_t md_alg = MBEDTLS_MD_NONE;
	uint8_t hash[64];
	size_t hashlen;
	uint8_t sidlen_be[4];
	int ret = 0;

	if (!rp_m7c_authorized_key_matches(keyblob, keyblob_len))
		return (0);

	/* Parse authorized client public key blob: string "ssh-rsa", mpint E, N. */
	p = keyblob;
	end = keyblob + keyblob_len;
	if (!ssh_get_string(&p, end, &alg, &alg_len) ||
	    alg_len != 7 || memcmp(alg, "ssh-rsa", 7) != 0)
		return (0);
	if (!ssh_get_mpint(&p, end, &e, &elen) ||
	    !ssh_get_mpint(&p, end, &n, &nlen))
		return (0);

	/* Parse signature blob: string alg, string raw signature. */
	p = sigblob;
	end = sigblob + sigblob_len;
	if (!ssh_get_string(&p, end, &inner_alg, &inner_alg_len) ||
	    !ssh_get_string(&p, end, &sig, &sig_len))
		return (0);
	if (inner_alg_len == 12 &&
	    memcmp(inner_alg, "rsa-sha2-256", 12) == 0) {
		md_alg = MBEDTLS_MD_SHA256;
		hashlen = 32;
	} else if (inner_alg_len == 12 &&
	    memcmp(inner_alg, "rsa-sha2-512", 12) == 0) {
		md_alg = MBEDTLS_MD_SHA512;
		hashlen = 64;
	} else if (inner_alg_len == 7 &&
	    memcmp(inner_alg, "ssh-rsa", 7) == 0) {
		md_alg = MBEDTLS_MD_SHA1;
		hashlen = 20;
	} else {
		return (0);
	}
	if (sig_len < nlen / 8)
		return (0);

	/* Hash string session_id || signed request prefix. */
	sidlen_be[0] = (uint8_t)(session_id_len >> 24);
	sidlen_be[1] = (uint8_t)(session_id_len >> 16);
	sidlen_be[2] = (uint8_t)(session_id_len >> 8);
	sidlen_be[3] = (uint8_t)session_id_len;
	if (md_alg == MBEDTLS_MD_SHA256) {
		mbedtls_sha256_context ctx;
		mbedtls_sha256_init(&ctx);
		mbedtls_sha256_starts(&ctx, 0);
		mbedtls_sha256_update(&ctx, sidlen_be, 4);
		mbedtls_sha256_update(&ctx, session_id, session_id_len);
		mbedtls_sha256_update(&ctx, signed_data, signed_data_len);
		mbedtls_sha256_finish(&ctx, hash);
		mbedtls_sha256_free(&ctx);
	} else if (md_alg == MBEDTLS_MD_SHA512) {
		mbedtls_sha512_context ctx;
		mbedtls_sha512_init(&ctx);
		mbedtls_sha512_starts(&ctx, 0);
		mbedtls_sha512_update(&ctx, sidlen_be, 4);
		mbedtls_sha512_update(&ctx, session_id, session_id_len);
		mbedtls_sha512_update(&ctx, signed_data, signed_data_len);
		mbedtls_sha512_finish(&ctx, hash);
		mbedtls_sha512_free(&ctx);
	} else {
		mbedtls_sha1_context ctx;
		mbedtls_sha1_init(&ctx);
		mbedtls_sha1_starts(&ctx);
		mbedtls_sha1_update(&ctx, sidlen_be, 4);
		mbedtls_sha1_update(&ctx, session_id, session_id_len);
		mbedtls_sha1_update(&ctx, signed_data, signed_data_len);
		mbedtls_sha1_finish(&ctx, hash);
		mbedtls_sha1_free(&ctx);
	}

	mbedtls_rsa_init(&rsa);
	ret = mbedtls_rsa_import_raw(&rsa, n, nlen, NULL, 0, NULL, 0,
	    NULL, 0, e, elen);
	if (ret == 0)
		ret = mbedtls_rsa_complete(&rsa);
	if (ret == 0)
		ret = mbedtls_rsa_rsassa_pkcs1_v15_verify(&rsa, md_alg,
		    (unsigned int)hashlen, hash, sig);
	mbedtls_rsa_free(&rsa);
	return (ret == 0);
}
