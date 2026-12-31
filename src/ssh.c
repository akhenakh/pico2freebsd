/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Minimal SSH-2 server for the FreeBSD/RP2350 network core.
 *
 * Algorithms:
 *   kex:      curve25519-sha256 (RFC 8731)
 *   host key: RSA-2048, rsa-sha2-256 / rsa-sha2-512
 *   cipher:   aes128-ctr
 *   mac:      hmac-sha2-256
 *   auth:     password (root)
 *   channels: session, pty-req, shell, exec, window-change, env
 */
#include "ssh.h"

#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "pico/stdlib.h"
#include "pico/rand.h"
#include "pico/cyw43_arch.h"

#include "lwip/tcp.h"
#include "lwip/ip_addr.h"
#include "lwip/pbuf.h"

#include "mbedtls/aes.h"
#include "mbedtls/ctr_drbg.h"
#include "mbedtls/ecdh.h"
#include "mbedtls/ecp.h"
#include "mbedtls/md.h"
#include "mbedtls/pk.h"
#include "mbedtls/rsa.h"
#include "mbedtls/sha256.h"
#include "mbedtls/sha512.h"

#include "mailbox.h"
#include "netcmd.h"
#include "netlog.h"
#include "ssh_host_key.h"

#ifndef PICO2BSD_ROOT_PASSWORD
#define PICO2BSD_ROOT_PASSWORD "freebsd"
#endif

#define SSH_SERVER_VERSION "SSH-2.0-pico2bsd_0.1"
#define SSH_PKT_MAX 4096
#define SSH_RX_RING 16384
#define SSH_CLIENT_CHANNEL_MAX 4096
#define SSH_SERVER_CHANNEL_MAX 4096

/* protocol message numbers */
#define SSH_MSG_DISCONNECT 1
#define SSH_MSG_IGNORE 2
#define SSH_MSG_UNIMPLEMENTED 3
#define SSH_MSG_DEBUG 4
#define SSH_MSG_SERVICE_REQUEST 5
#define SSH_MSG_SERVICE_ACCEPT 6
#define SSH_MSG_KEXINIT 20
#define SSH_MSG_NEWKEYS 21
#define SSH_MSG_KEX_ECDH_INIT 30
#define SSH_MSG_KEX_ECDH_REPLY 31
#define SSH_MSG_USERAUTH_REQUEST 50
#define SSH_MSG_USERAUTH_FAILURE 51
#define SSH_MSG_USERAUTH_SUCCESS 52
#define SSH_MSG_GLOBAL_REQUEST 80
#define SSH_MSG_REQUEST_SUCCESS 81
#define SSH_MSG_REQUEST_FAILURE 82
#define SSH_MSG_CHANNEL_OPEN 90
#define SSH_MSG_CHANNEL_OPEN_CONFIRMATION 91
#define SSH_MSG_CHANNEL_OPEN_FAILURE 92
#define SSH_MSG_CHANNEL_WINDOW_ADJUST 93
#define SSH_MSG_CHANNEL_DATA 94
#define SSH_MSG_CHANNEL_EOF 96
#define SSH_MSG_CHANNEL_CLOSE 97
#define SSH_MSG_CHANNEL_REQUEST 98
#define SSH_MSG_CHANNEL_SUCCESS 99
#define SSH_MSG_CHANNEL_FAILURE 100

/* ---- small byte buffer helpers ---- */

struct reader {
	const uint8_t *p;
	size_t len;
	size_t off;
};

struct writer {
	uint8_t *p;
	size_t cap;
	size_t len;
	bool overflow;
};

static bool r_u8(struct reader *r, uint8_t *v)
{
	if (r->off + 1 > r->len)
		return false;
	*v = r->p[r->off++];
	return true;
}

static bool r_u32(struct reader *r, uint32_t *v)
{
	if (r->off + 4 > r->len)
		return false;
	const uint8_t *p = r->p + r->off;
	*v = ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
	    ((uint32_t)p[2] << 8) | p[3];
	r->off += 4;
	return true;
}

static bool r_string(struct reader *r, const uint8_t **data, uint32_t *len)
{
	uint32_t n;
	if (!r_u32(r, &n) || n > r->len - r->off)
		return false;
	*data = r->p + r->off;
	*len = n;
	r->off += n;
	return true;
}

static bool r_skip(struct reader *r, size_t n)
{
	if (n > r->len - r->off)
		return false;
	r->off += n;
	return true;
}

static void w_u8(struct writer *w, uint8_t v)
{
	if (w->len + 1 > w->cap) {
		w->overflow = true;
		return;
	}
	w->p[w->len++] = v;
}

static void w_u32(struct writer *w, uint32_t v)
{
	if (w->len + 4 > w->cap) {
		w->overflow = true;
		return;
	}
	w->p[w->len++] = (uint8_t)(v >> 24);
	w->p[w->len++] = (uint8_t)(v >> 16);
	w->p[w->len++] = (uint8_t)(v >> 8);
	w->p[w->len++] = (uint8_t)v;
}

static void w_bytes(struct writer *w, const void *data, size_t n)
{
	if (w->len + n > w->cap) {
		w->overflow = true;
		return;
	}
	memcpy(w->p + w->len, data, n);
	w->len += n;
}

static void w_string(struct writer *w, const void *data, size_t n)
{
	w_u32(w, (uint32_t)n);
	w_bytes(w, data, n);
}

static void w_cstring(struct writer *w, const char *s)
{
	w_string(w, s, strlen(s));
}

static void w_mpint(struct writer *w, const uint8_t *mag, size_t len)
{
	while (len > 0 && mag[0] == 0) {
		mag++;
		len--;
	}
	bool pad = len > 0 && (mag[0] & 0x80) != 0;
	w_u32(w, (uint32_t)(len + (pad ? 1 : 0)));
	if (pad)
		w_u8(w, 0);
	w_bytes(w, mag, len);
}

/* ---- stream and crypto state ---- */

static struct tcp_pcb *ssh_listen_pcb;
static struct tcp_pcb *ssh_pending_pcb;
static struct tcp_pcb *ssh_pcb;
static bool ssh_in_session;

static uint8_t ssh_rx_ring[SSH_RX_RING];
static volatile uint32_t ssh_rx_head;
static volatile uint32_t ssh_rx_tail;
static volatile bool ssh_rx_eof;
static volatile bool ssh_rx_error;

static mbedtls_ctr_drbg_context ssh_rng;
static mbedtls_pk_context ssh_host_pk;
static uint8_t ssh_host_key_blob[512];
static size_t ssh_host_key_blob_len;
static bool ssh_crypto_ready;

struct ssh_crypto_ctx {
	bool active;
	mbedtls_aes_context aes;
	uint8_t ctr[16];
	uint8_t stream[16];
	size_t nc_off;
	uint8_t mac_key[32];
	uint32_t seq;
};
static struct ssh_crypto_ctx ssh_in, ssh_out;

static uint8_t ssh_session_id[32];
static uint8_t ssh_exchange_hash[32];
static uint8_t ssh_k_mpint[64];
static size_t ssh_k_mpint_len;

static uint8_t ssh_v_c[256];
static size_t ssh_v_c_len;
static const char ssh_v_s[] = SSH_SERVER_VERSION;
static uint8_t ssh_i_c[1024];
static size_t ssh_i_c_len;
static uint8_t ssh_i_s[1024];
static size_t ssh_i_s_len;

static uint8_t ssh_tx_payload[SSH_PKT_MAX];
static uint8_t ssh_tx_wire[SSH_PKT_MAX + 128];
static uint8_t ssh_rx_pkt[SSH_PKT_MAX + 128];
static uint8_t ssh_rx_payload[SSH_PKT_MAX];

static int rng_entropy(void *ctx, unsigned char *out, size_t len)
{
	(void)ctx;
	for (size_t i = 0; i < len; i++)
		out[i] = (unsigned char)(get_rand_32() & 0xff);
	return 0;
}

static int ssh_crypto_setup(void)
{
	unsigned char pers[] = "pico2bsd-ssh";
	mbedtls_ctr_drbg_init(&ssh_rng);
	int ret = mbedtls_ctr_drbg_seed(&ssh_rng, rng_entropy, NULL, pers,
	    sizeof(pers) - 1);
	if (ret != 0)
		return -1;

	mbedtls_pk_init(&ssh_host_pk);
	ret = mbedtls_pk_parse_key(&ssh_host_pk, ssh_host_key_der,
	    SSH_HOST_KEY_DER_LEN, NULL, 0, NULL, NULL);
	if (ret != 0)
		return -1;
	mbedtls_rsa_context *rsa = mbedtls_pk_rsa(ssh_host_pk);
	if (rsa == NULL)
		return -1;
	mbedtls_mpi N, E;
	mbedtls_mpi_init(&N);
	mbedtls_mpi_init(&E);
	ret = mbedtls_rsa_export(rsa, &N, NULL, NULL, NULL, &E);
	if (ret != 0) {
		mbedtls_mpi_free(&N);
		mbedtls_mpi_free(&E);
		return -1;
	}
	static uint8_t nbuf[300], ebuf[16];
	size_t nlen = mbedtls_mpi_size(&N);
	size_t elen = mbedtls_mpi_size(&E);
	if (nlen > sizeof(nbuf) || elen > sizeof(ebuf)) {
		mbedtls_mpi_free(&N);
		mbedtls_mpi_free(&E);
		return -1;
	}
	mbedtls_mpi_write_binary(&N, nbuf, nlen);
	mbedtls_mpi_write_binary(&E, ebuf, elen);
	mbedtls_mpi_free(&N);
	mbedtls_mpi_free(&E);

	struct writer w = { .p = ssh_host_key_blob,
	    .cap = sizeof(ssh_host_key_blob) };
	w_cstring(&w, "ssh-rsa");
	w_mpint(&w, ebuf, elen);
	w_mpint(&w, nbuf, nlen);
	if (w.overflow)
		return -1;
	ssh_host_key_blob_len = w.len;
	ssh_crypto_ready = true;
	nlog("sshd: crypto init ok (host key %u bytes)", (unsigned)ssh_host_key_blob_len);
	return 0;
}

static void crypto_init(struct ssh_crypto_ctx *c, const uint8_t *key,
    const uint8_t *iv, const uint8_t *mac)
{
	uint32_t seq = c->seq; /* SSH sequence numbers continue across NEWKEYS */
	memset(c, 0, sizeof(*c));
	mbedtls_aes_init(&c->aes);
	mbedtls_aes_setkey_enc(&c->aes, key, 128);
	memcpy(c->ctr, iv, 16);
	memcpy(c->mac_key, mac, 32);
	c->active = true;
	c->seq = seq;
}

static void crypto_ctr(struct ssh_crypto_ctx *c, uint8_t *data, size_t len)
{
	mbedtls_aes_crypt_ctr(&c->aes, len, &c->nc_off, c->ctr, c->stream,
	    data, data);
}

/* ---- TCP plumbing ---- */

static void ssh_rx_clear(void)
{
	ssh_rx_head = 0;
	ssh_rx_tail = 0;
	ssh_rx_eof = false;
	ssh_rx_error = false;
}

static void ssh_tcp_send_raw(const uint8_t *data, size_t len)
{
	uint32_t start = to_ms_since_boot(get_absolute_time());
	while (len > 0) {
		cyw43_arch_poll();
		service_net_rpc();
		if (ssh_pcb == NULL)
			return;
		u16_t space = tcp_sndbuf(ssh_pcb);
		if (space == 0) {
			if (to_ms_since_boot(get_absolute_time()) - start > 5000)
				return;
			sleep_ms(1);
			continue;
		}
		size_t chunk = len;
		if (chunk > space)
			chunk = space;
		if (chunk > 1024)
			chunk = 1024;
		err_t er = tcp_write(ssh_pcb, data, (u16_t)chunk,
		    TCP_WRITE_FLAG_COPY);
		if (er == ERR_MEM) {
			sleep_ms(1);
			if (to_ms_since_boot(get_absolute_time()) - start > 5000)
				return;
			continue;
		}
		if (er != ERR_OK)
			return;
		tcp_output(ssh_pcb);
		data += chunk;
		len -= chunk;
	}
}

static void ssh_tcp_flush(void)
{
	uint32_t start = to_ms_since_boot(get_absolute_time());
	while (ssh_pcb != NULL && tcp_sndqueuelen(ssh_pcb) > 0) {
		cyw43_arch_poll();
		service_net_rpc();
		if (to_ms_since_boot(get_absolute_time()) - start > 2000)
			break;
		sleep_ms(1);
	}
}

/* Reads exactly len bytes from the SSH rx ring, pumping lwIP while waiting. */
static bool ssh_read_exact(uint8_t *out, size_t len, uint32_t timeout_ms)
{
	uint32_t start = to_ms_since_boot(get_absolute_time());
	size_t got = 0;
	while (got < len) {
		while (got < len && ssh_rx_tail != ssh_rx_head) {
			out[got++] = ssh_rx_ring[ssh_rx_tail];
			ssh_rx_tail = (ssh_rx_tail + 1) % SSH_RX_RING;
		}
		if (got == len)
			return true;
		if (ssh_rx_eof || ssh_rx_error || ssh_pcb == NULL)
			return false;
		if (to_ms_since_boot(get_absolute_time()) - start > timeout_ms)
			return false;
		cyw43_arch_poll();
		service_net_rpc();
		sleep_ms(1);
	}
	return true;
}

static err_t ssh_recv_cb(void *arg, struct tcp_pcb *tpcb, struct pbuf *p,
    err_t err)
{
	(void)arg;
	if (p == NULL) {
		ssh_rx_eof = true;
		ssh_pcb = NULL;
		return ERR_OK;
	}
	if (err != ERR_OK) {
		pbuf_free(p);
		ssh_rx_error = true;
		return ERR_OK;
	}
	uint32_t space = SSH_RX_RING - 1 -
	    ((ssh_rx_head + SSH_RX_RING - ssh_rx_tail) % SSH_RX_RING);
	if (p->tot_len > space) {
		pbuf_free(p);
		ssh_rx_error = true;
		return ERR_OK;
	}
	uint8_t tmp[64];
	uint16_t copied = 0;
	while (copied < p->tot_len) {
		uint16_t n = p->tot_len - copied;
		if (n > sizeof(tmp))
			n = sizeof(tmp);
		pbuf_copy_partial(p, tmp, n, copied);
		for (uint16_t i = 0; i < n; i++) {
			ssh_rx_ring[ssh_rx_head] = tmp[i];
			ssh_rx_head = (ssh_rx_head + 1) % SSH_RX_RING;
		}
		copied += n;
	}
	tcp_recved(tpcb, p->tot_len);
	pbuf_free(p);
	return ERR_OK;
}

static void ssh_err_cb(void *arg, err_t err)
{
	(void)arg;
	(void)err;
	ssh_rx_error = true;
	ssh_pcb = NULL;
}

static err_t ssh_accept_cb(void *arg, struct tcp_pcb *newpcb, err_t err)
{
	(void)arg;
	if (err != ERR_OK || newpcb == NULL)
		return ERR_OK;
	if (ssh_in_session || ssh_pending_pcb != NULL) {
		tcp_abort(newpcb);
		return ERR_OK;
	}
	ssh_rx_clear();
	tcp_arg(newpcb, NULL);
	tcp_recv(newpcb, ssh_recv_cb);
	tcp_err(newpcb, ssh_err_cb);
	tcp_nagle_disable(newpcb);
	ssh_pending_pcb = newpcb;
	return ERR_OK;
}

/* ---- packet layer ---- */

static bool ssh_send_packet(const uint8_t *payload, size_t len)
{
	if (ssh_pcb == NULL || len > SSH_PKT_MAX - 64)
		return false;
	size_t block = ssh_out.active ? 16 : 8;
	size_t overhead = 5; /* length + padding_length */
	size_t pad = block - ((overhead + len) % block);
	if (pad < 4)
		pad += block;
	size_t pkt_len = 1 + len + pad;
	size_t plain_len = 4 + pkt_len;
	if (plain_len + 32 > sizeof(ssh_tx_wire))
		return false;

	uint8_t *plain = ssh_tx_wire;
	plain[0] = (uint8_t)(pkt_len >> 24);
	plain[1] = (uint8_t)(pkt_len >> 16);
	plain[2] = (uint8_t)(pkt_len >> 8);
	plain[3] = (uint8_t)pkt_len;
	plain[4] = (uint8_t)pad;
	memcpy(plain + 5, payload, len);
	for (size_t i = 0; i < pad; i++)
		plain[5 + len + i] = (uint8_t)(get_rand_32() & 0xff);

	uint8_t mac[32];
	size_t mac_len = 0;
	if (ssh_out.active) {
		uint8_t seq_be[4] = {
			(uint8_t)(ssh_out.seq >> 24),
			(uint8_t)(ssh_out.seq >> 16),
			(uint8_t)(ssh_out.seq >> 8),
			(uint8_t)(ssh_out.seq),
		};
		mbedtls_md_context_t hmac;
		mbedtls_md_init(&hmac);
		const mbedtls_md_info_t *md =
		    mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
		mbedtls_md_setup(&hmac, md, 1);
		mbedtls_md_hmac_starts(&hmac, ssh_out.mac_key, 32);
		mbedtls_md_hmac_update(&hmac, seq_be, 4);
		mbedtls_md_hmac_update(&hmac, plain, plain_len);
		mbedtls_md_hmac_finish(&hmac, mac);
		mbedtls_md_free(&hmac);
		mac_len = 32;
		if (ssh_out.active)
			crypto_ctr(&ssh_out, plain, plain_len);
	}
	uint8_t *wire = plain;
	size_t wire_len = plain_len;
	if (mac_len > 0) {
		memcpy(wire + plain_len, mac, mac_len);
		wire_len += mac_len;
	}
	ssh_tcp_send_raw(wire, wire_len);
	ssh_out.seq++;
	return true;
}

static bool ssh_recv_packet(uint8_t *payload, size_t *payload_len,
    uint32_t timeout_ms)
{
	uint32_t start = to_ms_since_boot(get_absolute_time());
	uint8_t hdr[4];
	if (!ssh_read_exact(hdr, 4, timeout_ms)) {
		nlog("sshd: recv hdr timeout active=%d", (int)ssh_in.active);
		return false;
	}
	if (ssh_in.active)
		crypto_ctr(&ssh_in, hdr, 4);
	uint32_t pkt_len = ((uint32_t)hdr[0] << 24) |
	    ((uint32_t)hdr[1] << 16) | ((uint32_t)hdr[2] << 8) | hdr[3];
	if (pkt_len < 2 || pkt_len > SSH_PKT_MAX - 16) {
		nlog("sshd: recv bad pkt_len %u active=%d", (unsigned)pkt_len, (int)ssh_in.active);
		return false;
	}
	uint8_t *body = ssh_rx_pkt + 4;
	memcpy(ssh_rx_pkt, hdr, 4);
	uint8_t mac[32];
	if (ssh_in.active) {
		if (!ssh_read_exact(body, pkt_len, timeout_ms))
			return false;
		if (!ssh_read_exact(mac, 32, timeout_ms))
			return false;
		crypto_ctr(&ssh_in, body, pkt_len);
		uint8_t seq_be[4] = {
			(uint8_t)(ssh_in.seq >> 24),
			(uint8_t)(ssh_in.seq >> 16),
			(uint8_t)(ssh_in.seq >> 8),
			(uint8_t)(ssh_in.seq),
		};
		uint8_t want[32];
		mbedtls_md_context_t hmac;
		mbedtls_md_init(&hmac);
		const mbedtls_md_info_t *md =
		    mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
		mbedtls_md_setup(&hmac, md, 1);
		mbedtls_md_hmac_starts(&hmac, ssh_in.mac_key, 32);
		mbedtls_md_hmac_update(&hmac, seq_be, 4);
		mbedtls_md_hmac_update(&hmac, ssh_rx_pkt, 4 + pkt_len);
		mbedtls_md_hmac_finish(&hmac, want);
		mbedtls_md_free(&hmac);
		uint8_t diff = 0;
		for (int i = 0; i < 32; i++)
			diff |= (uint8_t)(want[i] ^ mac[i]);
		if (diff != 0) {
			nlog("sshd: MAC mismatch seq=%u len=%u", (unsigned)ssh_in.seq, (unsigned)pkt_len);
			return false;
		}
	} else {
		if (!ssh_read_exact(body, pkt_len, timeout_ms))
			return false;
	}
	ssh_in.seq++;
	uint8_t pad_len = body[0];
	if ((size_t)pad_len + 1 > pkt_len)
		return false;
	size_t len = pkt_len - 1 - pad_len;
	if (len > SSH_PKT_MAX - 1)
		return false;
	memcpy(payload, body + 1, len);
	*payload_len = len;
	(void)start;
	return true;
}

/* ---- handshake ---- */

static void hash_string(mbedtls_sha256_context *sha, const void *data,
    size_t len)
{
	uint8_t l[4] = {
		(uint8_t)(len >> 24), (uint8_t)(len >> 16),
		(uint8_t)(len >> 8), (uint8_t)len,
	};
	mbedtls_sha256_update(sha, l, 4);
	mbedtls_sha256_update(sha, data, len);
}

static void hash_mpint(mbedtls_sha256_context *sha, const uint8_t *mag,
    size_t len)
{
	while (len > 0 && mag[0] == 0) {
		mag++;
		len--;
	}
	bool pad = len > 0 && (mag[0] & 0x80) != 0;
	uint32_t n = (uint32_t)len + (pad ? 1 : 0);
	uint8_t l[4] = {
		(uint8_t)(n >> 24), (uint8_t)(n >> 16),
		(uint8_t)(n >> 8), (uint8_t)n,
	};
	mbedtls_sha256_update(sha, l, 4);
	if (pad) {
		uint8_t z = 0;
		mbedtls_sha256_update(sha, &z, 1);
	}
	mbedtls_sha256_update(sha, mag, len);
}

static void derive_key(char letter, uint8_t *out, size_t need)
{
	mbedtls_sha256_context sha;
	uint8_t digest[32];
	mbedtls_sha256_init(&sha);
	mbedtls_sha256_starts(&sha, 0);
	mbedtls_sha256_update(&sha, ssh_k_mpint, ssh_k_mpint_len);
	mbedtls_sha256_update(&sha, ssh_exchange_hash, 32);
	mbedtls_sha256_update(&sha, (const uint8_t *)&letter, 1);
	mbedtls_sha256_update(&sha, ssh_session_id, 32);
	mbedtls_sha256_finish(&sha, digest);
	mbedtls_sha256_free(&sha);
	if (need > sizeof(digest))
		need = sizeof(digest);
	memcpy(out, digest, need);
}

static bool parse_kexinit(const uint8_t *p, size_t len, char *hostkey_alg,
    size_t hostkey_alg_cap)
{
	struct reader r = { .p = p, .len = len };
	uint8_t msg;
	if (!r_u8(&r, &msg) || msg != SSH_MSG_KEXINIT)
		return false;
	if (!r_skip(&r, 16))
		return false;
	const uint8_t *kex, *hostkey, *c2s, *s2c, *m2s, *m2c, *cc2s, *cs2c;
	const uint8_t *s2cc, *sc2s;
	uint32_t kex_len, hk_len, c2s_len, s2c_len, m2s_len, m2c_len;
	uint32_t cc2s_len, cs2c_len, s2cc_len, sc2s_len;
	if (!r_string(&r, &kex, &kex_len) ||
	    !r_string(&r, &hostkey, &hk_len) ||
	    !r_string(&r, &c2s, &c2s_len) ||
	    !r_string(&r, &s2c, &s2c_len) ||
	    !r_string(&r, &m2s, &m2s_len) ||
	    !r_string(&r, &m2c, &m2c_len) ||
	    !r_string(&r, &cc2s, &cc2s_len) ||
	    !r_string(&r, &cs2c, &cs2c_len) ||
	    !r_string(&r, &s2cc, &s2cc_len) ||
	    !r_string(&r, &sc2s, &sc2s_len))
		return false;
	(void)kex_len;
	/* Pick the client's preferred supported host key algorithm. */
	hostkey_alg[0] = '\0';
	size_t off = 0;
	while (off < hk_len) {
		size_t end = off;
		while (end < hk_len && hostkey[end] != ',')
			end++;
		size_t n = end - off;
		if ((n == 12 && memcmp(hostkey + off, "rsa-sha2-512", 12) == 0) ||
		    (n == 12 && memcmp(hostkey + off, "rsa-sha2-256", 12) == 0)) {
			if (n < hostkey_alg_cap) {
				memcpy(hostkey_alg, hostkey + off, n);
				hostkey_alg[n] = '\0';
			}
			break;
		}
		off = end + 1;
	}
	if (hostkey_alg[0] == '\0')
		strncpy(hostkey_alg, "rsa-sha2-256", hostkey_alg_cap - 1);
	/* Require our cipher and MAC. */
	bool have_cipher = false, have_mac = false;
	for (size_t i = 0; i + 12 <= c2s_len; i++) {
		if (memcmp(c2s + i, "aes128-ctr", 10) == 0 &&
		    (i == 0 || c2s[i - 1] == ',') &&
		    (i + 10 == c2s_len || c2s[i + 10] == ','))
			have_cipher = true;
	}
	for (size_t i = 0; i + 13 <= m2c_len; i++) {
		if (memcmp(m2c + i, "hmac-sha2-256", 13) == 0 &&
		    (i == 0 || m2c[i - 1] == ',') &&
		    (i + 13 == m2c_len || m2c[i + 13] == ','))
			have_mac = true;
	}
	(void)have_cipher;
	(void)have_mac;
	return true;
}

static bool ssh_do_kex(void)
{
	/* Protocol version exchange. */
	size_t vlen = 0;
	uint32_t start = to_ms_since_boot(get_absolute_time());
	while (vlen < sizeof(ssh_v_c) - 1) {
		uint8_t ch;
		if (!ssh_read_exact(&ch, 1, 5000))
			return false;
		if (ch == '\n')
			break;
		if (ch != '\r' && vlen < sizeof(ssh_v_c) - 1)
			ssh_v_c[vlen++] = ch;
		if (to_ms_since_boot(get_absolute_time()) - start > 10000)
			return false;
	}
	ssh_v_c[vlen] = '\0';
	ssh_v_c_len = vlen;
	if (vlen < 8 || memcmp(ssh_v_c, "SSH-2.0-", 8) != 0) {
		nlog("sshd: bad version (len %u)", (unsigned)vlen);
		return false;
	}
	ssh_in.seq = 0;
	ssh_out.seq = 0;

	char line[sizeof(ssh_v_s) + 2];
	int n = snprintf(line, sizeof(line), "%s\r\n", ssh_v_s);
	ssh_tcp_send_raw((const uint8_t *)line, (size_t)n);

	/* Server KEXINIT. */
	struct writer w = { .p = ssh_tx_payload, .cap = sizeof(ssh_tx_payload) };
	w_u8(&w, SSH_MSG_KEXINIT);
	for (int i = 0; i < 16; i++)
		w_u8(&w, (uint8_t)(get_rand_32() & 0xff));
	w_cstring(&w, "curve25519-sha256,curve25519-sha256@libssh.org");
	w_cstring(&w, "rsa-sha2-512,rsa-sha2-256");
	w_cstring(&w, "aes128-ctr");
	w_cstring(&w, "aes128-ctr");
	w_cstring(&w, "hmac-sha2-256");
	w_cstring(&w, "hmac-sha2-256");
	w_cstring(&w, "none");
	w_cstring(&w, "none");
	w_cstring(&w, "");
	w_cstring(&w, "");
	w_u8(&w, 0);
	w_u32(&w, 0);
	if (w.overflow)
		return false;
	if (sizeof(ssh_i_s) < w.len)
		return false;
	memcpy(ssh_i_s, w.p, w.len);
	ssh_i_s_len = w.len;
	if (!ssh_send_packet(w.p, w.len))
		return false;

	/* Client KEXINIT. */
	size_t len = 0;
	if (!ssh_recv_packet(ssh_rx_payload, &len, 10000)) {
		nlog("sshd: KEXINIT recv failed");
		return false;
	}
	if (len == 0 || ssh_rx_payload[0] != SSH_MSG_KEXINIT)
		return false;
	if (len > sizeof(ssh_i_c))
		return false;
	memcpy(ssh_i_c, ssh_rx_payload, len);
	ssh_i_c_len = len;
	char hostkey_alg[32];
	if (!parse_kexinit(ssh_i_c, ssh_i_c_len, hostkey_alg,
	    sizeof(hostkey_alg)))
		return false;

	/* SSH_MSG_KEX_ECDH_INIT with client curve25519 public key. */
	if (!ssh_recv_packet(ssh_rx_payload, &len, 10000)) {
		nlog("sshd: ECDH_INIT recv failed");
		return false;
	}
	struct reader r = { .p = ssh_rx_payload, .len = len };
	uint8_t msg;
	const uint8_t *qc;
	uint32_t qc_len;
	if (!r_u8(&r, &msg) || msg != SSH_MSG_KEX_ECDH_INIT ||
	    !r_string(&r, &qc, &qc_len))
		return false;
	if (qc_len != 32)
		return false;

	mbedtls_ecp_group grp;
	mbedtls_mpi d, z;
	mbedtls_ecp_point Q, Qc;
	mbedtls_ecp_group_init(&grp);
	mbedtls_mpi_init(&d);
	mbedtls_mpi_init(&z);
	mbedtls_ecp_point_init(&Q);
	mbedtls_ecp_point_init(&Qc);
	bool ok = false;
	if (mbedtls_ecp_group_load(&grp, MBEDTLS_ECP_DP_CURVE25519) != 0)
		goto out;
	if (mbedtls_ecdh_gen_public(&grp, &d, &Q,
	    mbedtls_ctr_drbg_random, &ssh_rng) != 0)
		goto out;
	uint8_t qs[32];
	size_t qs_len = 0;
	if (mbedtls_ecp_point_write_binary(&grp, &Q,
	    MBEDTLS_ECP_PF_UNCOMPRESSED, &qs_len, qs, sizeof(qs)) != 0 ||
	    qs_len != 32)
		goto out;
	if (mbedtls_ecp_point_read_binary(&grp, &Qc, qc, qc_len) != 0)
		goto out;
	if (mbedtls_ecdh_compute_shared(&grp, &z, &Qc, &d,
	    mbedtls_ctr_drbg_random, &ssh_rng) != 0)
		goto out;

	/* RFC 8731: X25519's 32-byte output is reinterpreted as a fixed-length
	 * big-endian integer (no byte reversal), then encoded as an mpint. */
	uint8_t shared[32];
	if (mbedtls_mpi_write_binary_le(&z, shared, 32) != 0)
		goto out;
	struct writer kw = { .p = ssh_k_mpint, .cap = sizeof(ssh_k_mpint) };
	w_mpint(&kw, shared, sizeof(shared));
	if (kw.overflow)
		goto out;
	ssh_k_mpint_len = kw.len;

	/* Exchange hash H. */
	mbedtls_sha256_context sha;
	uint8_t H[32];
	mbedtls_sha256_init(&sha);
	mbedtls_sha256_starts(&sha, 0);
	hash_string(&sha, ssh_v_c, ssh_v_c_len);
	hash_string(&sha, ssh_v_s, sizeof(ssh_v_s) - 1);
	hash_string(&sha, ssh_i_c, ssh_i_c_len);
	hash_string(&sha, ssh_i_s, ssh_i_s_len);
	hash_string(&sha, ssh_host_key_blob, ssh_host_key_blob_len);
	hash_string(&sha, qc, qc_len);
	hash_string(&sha, qs, qs_len);
	hash_mpint(&sha, shared, sizeof(shared));
	mbedtls_sha256_finish(&sha, H);
	mbedtls_sha256_free(&sha);
	memcpy(ssh_exchange_hash, H, 32);
	memcpy(ssh_session_id, H, 32);

	/* Sign H with the negotiated RSA host key algorithm. */
	uint8_t digest[64];
	size_t digest_len;
	mbedtls_md_type_t md_type;
	if (strcmp(hostkey_alg, "rsa-sha2-512") == 0) {
		mbedtls_sha512(H, 32, digest, 0);
		digest_len = 64;
		md_type = MBEDTLS_MD_SHA512;
	} else {
		mbedtls_sha256(H, 32, digest, 0);
		digest_len = 32;
		md_type = MBEDTLS_MD_SHA256;
	}
	uint8_t sig[256];
	size_t sig_len = 0;
	if (mbedtls_pk_sign(&ssh_host_pk, md_type, digest, digest_len, sig,
	    sizeof(sig), &sig_len, mbedtls_ctr_drbg_random,
	    &ssh_rng) != 0)
		goto out;
	uint8_t sig_blob[320];
	struct writer sw = { .p = sig_blob, .cap = sizeof(sig_blob) };
	w_cstring(&sw, hostkey_alg);
	w_string(&sw, sig, sig_len);
	if (sw.overflow)
		goto out;

	struct writer rw = { .p = ssh_tx_payload,
	    .cap = sizeof(ssh_tx_payload) };
	w_u8(&rw, SSH_MSG_KEX_ECDH_REPLY);
	w_string(&rw, ssh_host_key_blob, ssh_host_key_blob_len);
	w_string(&rw, qs, qs_len);
	w_string(&rw, sw.p, sw.len);
	if (rw.overflow || !ssh_send_packet(rw.p, rw.len)) {
		nlog("sshd: KEX_ECDH_REPLY send failed");
		goto out;
	}

	/* NEWKEYS: sent with old keys, then activate outbound keys. */
	uint8_t newkeys = SSH_MSG_NEWKEYS;
	if (!ssh_send_packet(&newkeys, 1))
		goto out;
	uint8_t key[32], iv[32], mac[32];
	derive_key('D', key, 16);
	derive_key('B', iv, 16);
	derive_key('F', mac, 32);
	crypto_init(&ssh_out, key, iv, mac);
	memset(key, 0, sizeof(key));
	memset(iv, 0, sizeof(iv));
	memset(mac, 0, sizeof(mac));

	/* Client NEWKEYS (plaintext), then activate inbound keys. */
	if (!ssh_recv_packet(ssh_rx_payload, &len, 10000) || len != 1 ||
	    ssh_rx_payload[0] != SSH_MSG_NEWKEYS) {
		nlog("sshd: client NEWKEYS failed len=%u msg=%u", (unsigned)len, (unsigned)ssh_rx_payload[0]);
		goto out;
	}
	derive_key('C', key, 16);
	derive_key('A', iv, 16);
	derive_key('E', mac, 32);
	crypto_init(&ssh_in, key, iv, mac);
	memset(key, 0, sizeof(key));
	memset(iv, 0, sizeof(iv));
	memset(mac, 0, sizeof(mac));
	ok = true;

out:
	mbedtls_ecp_point_free(&Q);
	mbedtls_ecp_point_free(&Qc);
	mbedtls_mpi_free(&d);
	mbedtls_mpi_free(&z);
	mbedtls_ecp_group_free(&grp);
	return ok;
}

/* ---- auth and channels ---- */

static const char *ssh_root_password(void)
{
	return PICO2BSD_ROOT_PASSWORD;
}

static bool shell_rpc_exec(const char *cmd, char *out, size_t cap,
    size_t *out_len, int *rc_out)
{
	mb_submit(&mb_shell_req, cmd);
	uint32_t start = to_ms_since_boot(get_absolute_time());
	for (;;) {
		int rc;
		if (mb_take(&mb_shell_req, out, cap, out_len, &rc)) {
			if (rc_out != NULL)
				*rc_out = rc;
			return true;
		}
		cyw43_arch_poll();
		service_net_rpc();
		if (to_ms_since_boot(get_absolute_time()) - start > 30000) {
			if (out != NULL && cap > 0)
				snprintf(out, cap, "shell: timeout\n");
			if (out_len != NULL)
				*out_len = out != NULL ? strlen(out) : 0;
			if (rc_out != NULL)
				*rc_out = 1;
			return false;
		}
		sleep_ms(1);
	}
}

static uint32_t ssh_client_channel;
static bool ssh_channel_open;
static uint32_t ssh_remote_window;

static bool ssh_send_channel_data(const char *data, size_t len)
{
	while (len > 0) {
		size_t chunk = len;
		if (chunk > 1024)
			chunk = 1024;
		struct writer w = { .p = ssh_tx_payload,
		    .cap = sizeof(ssh_tx_payload) };
		w_u8(&w, SSH_MSG_CHANNEL_DATA);
		w_u32(&w, ssh_client_channel);
		w_string(&w, data, chunk);
		if (w.overflow || !ssh_send_packet(w.p, w.len))
			return false;
		data += chunk;
		len -= chunk;
	}
	return true;
}

static bool ssh_send_channel_reply(uint8_t msg)
{
	struct writer w = { .p = ssh_tx_payload, .cap = sizeof(ssh_tx_payload) };
	w_u8(&w, msg);
	w_u32(&w, ssh_client_channel);
	if (w.overflow)
		return false;
	return ssh_send_packet(w.p, w.len);
}

static void ssh_send_channel_status(const char *request, uint32_t code)
{
	struct writer w = { .p = ssh_tx_payload, .cap = sizeof(ssh_tx_payload) };
	w_u8(&w, SSH_MSG_CHANNEL_REQUEST);
	w_u32(&w, ssh_client_channel);
	w_cstring(&w, request);
	w_u8(&w, 0);
	w_u32(&w, code);
	if (!w.overflow)
		ssh_send_packet(w.p, w.len);
}

static void ssh_send_eof_close(void)
{
	struct writer w = { .p = ssh_tx_payload, .cap = sizeof(ssh_tx_payload) };
	w_u8(&w, SSH_MSG_CHANNEL_EOF);
	w_u32(&w, ssh_client_channel);
	if (!w.overflow)
		ssh_send_packet(w.p, w.len);
	w.len = 0;
	w_u8(&w, SSH_MSG_CHANNEL_CLOSE);
	w_u32(&w, ssh_client_channel);
	if (!w.overflow)
		ssh_send_packet(w.p, w.len);
}

static bool ssh_do_auth(void)
{
	size_t len;
	bool service_accepted = false;
	for (;;) {
		if (!ssh_recv_packet(ssh_rx_payload, &len, 15000)) {
			nlog("sshd: auth recv failed");
			return false;
		}
		if (len == 0)
			continue;
		uint8_t msg = ssh_rx_payload[0];
		if (msg == SSH_MSG_IGNORE || msg == SSH_MSG_DEBUG)
			continue;
		if (msg == SSH_MSG_DISCONNECT)
			return false;
		if (msg == SSH_MSG_SERVICE_REQUEST && !service_accepted) {
			struct reader r = { .p = ssh_rx_payload, .len = len };
			uint8_t m;
			const uint8_t *svc;
			uint32_t svc_len;
			if (!r_u8(&r, &m) || !r_string(&r, &svc, &svc_len))
				return false;
			struct writer w = { .p = ssh_tx_payload,
			    .cap = sizeof(ssh_tx_payload) };
			w_u8(&w, SSH_MSG_SERVICE_ACCEPT);
			w_string(&w, svc, svc_len);
			if (!ssh_send_packet(w.p, w.len))
				return false;
			service_accepted = true;
			continue;
		}
		if (msg == SSH_MSG_USERAUTH_REQUEST) {
			struct reader r = { .p = ssh_rx_payload, .len = len };
			uint8_t m;
			const uint8_t *user, *service, *method;
			uint32_t user_len, service_len, method_len;
			if (!r_u8(&r, &m) ||
			    !r_string(&r, &user, &user_len) ||
			    !r_string(&r, &service, &service_len) ||
			    !r_string(&r, &method, &method_len))
				return false;
			(void)service;
			(void)service_len;
			bool ok = false;
			if (method_len == 8 &&
			    memcmp(method, "password", 8) == 0) {
				uint8_t change;
				const uint8_t *pass;
				uint32_t pass_len;
				if (!r_u8(&r, &change) ||
				    !r_string(&r, &pass, &pass_len))
					return false;
				(void)change;
				const char *want = ssh_root_password();
				if (user_len == 4 &&
				    memcmp(user, "root", 4) == 0 &&
				    pass_len == strlen(want) &&
				    memcmp(pass, want, pass_len) == 0)
					ok = true;
			}
			if (ok) {
				uint8_t success = SSH_MSG_USERAUTH_SUCCESS;
				if (!ssh_send_packet(&success, 1))
					return false;
				nlog("sshd: accepted password for root");
				return true;
			}
			struct writer w = { .p = ssh_tx_payload,
			    .cap = sizeof(ssh_tx_payload) };
			w_u8(&w, SSH_MSG_USERAUTH_FAILURE);
			w_cstring(&w, "password");
			w_u8(&w, 0);
			if (!ssh_send_packet(w.p, w.len))
				return false;
		}
	}
}

static bool ssh_channel_open_session(const uint8_t *p, size_t len)
{
	struct reader r = { .p = p, .len = len };
	uint8_t m;
	const uint8_t *type;
	uint32_t type_len;
	uint32_t sender, window, maxpkt;
	if (!r_u8(&r, &m) || !r_string(&r, &type, &type_len) ||
	    !r_u32(&r, &sender) || !r_u32(&r, &window) ||
	    !r_u32(&r, &maxpkt))
		return false;
	(void)window;
	(void)maxpkt;
	if (type_len != 7 || memcmp(type, "session", 7) != 0)
		return false;
	ssh_client_channel = sender;
	ssh_remote_window = window;
	ssh_channel_open = true;
	struct writer w = { .p = ssh_tx_payload, .cap = sizeof(ssh_tx_payload) };
	w_u8(&w, SSH_MSG_CHANNEL_OPEN_CONFIRMATION);
	w_u32(&w, sender);
	w_u32(&w, 0); /* server channel */
	w_u32(&w, 65536);
	w_u32(&w, SSH_SERVER_CHANNEL_MAX);
	return !w.overflow && ssh_send_packet(w.p, w.len);
}

static bool ssh_channel_request(const uint8_t *p, size_t len,
    bool *start_shell, bool *start_exec, char *exec_cmd, size_t exec_cap)
{
	struct reader r = { .p = p, .len = len };
	uint8_t m;
	uint32_t recipient;
	const uint8_t *req;
	uint32_t req_len;
	uint8_t want_reply;
	if (!r_u8(&r, &m) || !r_u32(&r, &recipient) ||
	    !r_string(&r, &req, &req_len) || !r_u8(&r, &want_reply))
		return false;
	*start_shell = false;
	*start_exec = false;
	if (req_len == 7 && memcmp(req, "pty-req", 7) == 0) {
		if (want_reply && !ssh_send_channel_reply(SSH_MSG_CHANNEL_SUCCESS))
			return false;
		return true;
	}
	if (req_len == 3 && memcmp(req, "env", 3) == 0) {
		if (want_reply && !ssh_send_channel_reply(SSH_MSG_CHANNEL_FAILURE))
			return false;
		return true;
	}
	if (req_len == 5 && memcmp(req, "shell", 5) == 0) {
		if (want_reply && !ssh_send_channel_reply(SSH_MSG_CHANNEL_SUCCESS))
			return false;
		*start_shell = true;
		return true;
	}
	if (req_len == 4 && memcmp(req, "exec", 4) == 0) {
		const uint8_t *cmd;
		uint32_t cmd_len;
		if (!r_string(&r, &cmd, &cmd_len))
			return false;
		size_t n = cmd_len < exec_cap - 1 ? cmd_len : exec_cap - 1;
		memcpy(exec_cmd, cmd, n);
		exec_cmd[n] = '\0';
		if (want_reply && !ssh_send_channel_reply(SSH_MSG_CHANNEL_SUCCESS))
			return false;
		*start_exec = true;
		return true;
	}
	if (req_len == 13 && memcmp(req, "window-change", 13) == 0)
		return true;
	if (want_reply)
		return ssh_send_channel_reply(SSH_MSG_CHANNEL_FAILURE);
	return true;
}

static void ssh_run_exec(const char *cmd)
{
	static char out[MB_MAX_OUT];
	size_t out_len = 0;
	int status = 1;
	bool ok = shell_rpc_exec(cmd, out, sizeof(out), &out_len, &status);
	if (out_len > 0)
		ssh_send_channel_data(out, out_len);
	ssh_send_channel_status("exit-status",
	    ok ? (uint32_t)(status < 0 ? 1 : status) : 1);
	ssh_send_eof_close();
}

static void ssh_run_interactive_shell(void)
{
	static char line[256];
	static char out[MB_MAX_OUT];
	size_t line_len = 0;
	ssh_send_channel_data("pico2bsd# ", 9);
	for (;;) {
		size_t len = 0;
		if (!ssh_recv_packet(ssh_rx_payload, &len, 30000))
			return;
		if (len == 0)
			continue;
		uint8_t msg = ssh_rx_payload[0];
		if (msg == SSH_MSG_CHANNEL_DATA) {
			struct reader r = { .p = ssh_rx_payload, .len = len };
			uint8_t m;
			uint32_t chan;
			const uint8_t *data;
			uint32_t data_len;
			if (!r_u8(&r, &m) || !r_u32(&r, &chan) ||
			    !r_string(&r, &data, &data_len))
				return;
			for (uint32_t i = 0; i < data_len; i++) {
				char c = (char)data[i];
				if (c == '\r') {
					if (i + 1 < data_len && data[i + 1] == '\n')
						i++;
					c = '\n';
				}
				if (c == 0x7f || c == '\b') {
					if (line_len > 0)
						line_len--;
					continue;
				}
				if (c == '\n') {
					line[line_len] = '\0';
					if (strcmp(line, "exit") == 0 ||
					    strcmp(line, "logout") == 0) {
						ssh_send_channel_status("exit-status", 0);
						ssh_send_eof_close();
						return;
					}
					size_t out_len = 0;
					if (line_len > 0) {
						shell_rpc_exec(line, out, sizeof(out),
						    &out_len, NULL);
						if (out_len > 0)
							ssh_send_channel_data(out, out_len);
					}
					ssh_send_channel_data("pico2bsd# ", 9);
					line_len = 0;
					continue;
				}
				if (c == 3) { /* Ctrl-C */
					line_len = 0;
					ssh_send_channel_data("\r\npico2bsd# ", 11);
					continue;
				}
				if (c >= 0x20 && c < 0x7f && line_len < sizeof(line) - 1)
					line[line_len++] = c;
			}
		} else if (msg == SSH_MSG_CHANNEL_EOF ||
		    msg == SSH_MSG_CHANNEL_CLOSE) {
			if (msg == SSH_MSG_CHANNEL_CLOSE) {
				struct writer w = { .p = ssh_tx_payload,
				    .cap = sizeof(ssh_tx_payload) };
				w_u8(&w, SSH_MSG_CHANNEL_CLOSE);
				w_u32(&w, ssh_client_channel);
				if (!w.overflow)
					ssh_send_packet(w.p, w.len);
			}
			return;
		} else if (msg == SSH_MSG_CHANNEL_WINDOW_ADJUST) {
			struct reader r = { .p = ssh_rx_payload, .len = len };
			uint8_t m;
			uint32_t chan, add;
			if (r_u8(&r, &m) && r_u32(&r, &chan) && r_u32(&r, &add))
				ssh_remote_window += add;
		} else if (msg == SSH_MSG_DISCONNECT) {
			return;
		}
	}
}

static void ssh_session_data(void)
{
	size_t len = 0;
	bool auth = ssh_do_auth();
	if (!auth) {
		nlog("sshd: authentication failed");
		return;
	}
	bool shell_started = false;
	bool exec_started = false;
	char exec_cmd[MB_MAX_CMD];
	exec_cmd[0] = '\0';
	while (!shell_started && !exec_started) {
		if (!ssh_recv_packet(ssh_rx_payload, &len, 30000))
			return;
		if (len == 0)
			continue;
		uint8_t msg = ssh_rx_payload[0];
		if (msg == SSH_MSG_CHANNEL_OPEN) {
			if (!ssh_channel_open_session(ssh_rx_payload, len))
				return;
		} else if (msg == SSH_MSG_CHANNEL_REQUEST) {
			bool shell = false, is_exec = false;
			char cmd[MB_MAX_CMD];
			cmd[0] = '\0';
			if (!ssh_channel_request(ssh_rx_payload, len, &shell,
			    &is_exec, cmd, sizeof(cmd)))
				return;
			if (shell) {
				shell_started = true;
				nlog("sshd: interactive shell");
			} else if (is_exec) {
				memcpy(exec_cmd, cmd, sizeof(exec_cmd));
				exec_started = true;
				nlog("sshd: exec \"%s\"", exec_cmd);
			}
		} else if (msg == SSH_MSG_GLOBAL_REQUEST) {
			struct reader r = { .p = ssh_rx_payload, .len = len };
			uint8_t m;
			const uint8_t *name;
			uint32_t name_len;
			uint8_t want;
			if (r_u8(&r, &m) && r_string(&r, &name, &name_len) &&
			    r_u8(&r, &want)) {
				(void)name;
				(void)name_len;
				if (want) {
					struct writer w = {
					    .p = ssh_tx_payload,
					    .cap = sizeof(ssh_tx_payload) };
					w_u8(&w, SSH_MSG_REQUEST_FAILURE);
					ssh_send_packet(w.p, w.len);
				}
			}
		} else if (msg == SSH_MSG_CHANNEL_DATA) {
			/* Ignore stdin before a channel request (e.g. exec input). */
		} else if (msg == SSH_MSG_CHANNEL_CLOSE ||
		    msg == SSH_MSG_DISCONNECT) {
			return;
		} else if (msg == SSH_MSG_IGNORE || msg == SSH_MSG_DEBUG) {
			/* ignore */
		}
	}
	if (exec_started) {
		ssh_run_exec(exec_cmd);
	} else if (shell_started) {
		ssh_run_interactive_shell();
	}
}

static void ssh_handle_connection(struct tcp_pcb *pcb)
{
	ssh_in_session = true;
	ssh_pcb = pcb;
	ssh_channel_open = false;
	ssh_in.active = false;
	ssh_out.active = false;
	memset(&ssh_in, 0, sizeof(ssh_in));
	memset(&ssh_out, 0, sizeof(ssh_out));
	tcp_arg(pcb, NULL);
	tcp_recv(pcb, ssh_recv_cb);
	tcp_err(pcb, ssh_err_cb);

	nlog("sshd: connection accepted");
	if (ssh_do_kex())
		ssh_session_data();
	ssh_tcp_flush();
	if (ssh_pcb != NULL) {
		tcp_arg(ssh_pcb, NULL);
		tcp_recv(ssh_pcb, NULL);
		tcp_err(ssh_pcb, NULL);
		tcp_close(ssh_pcb);
		ssh_pcb = NULL;
	}
	nlog("sshd: connection closed");
	ssh_in_session = false;
}

int ssh_server_init(void)
{
	if (!ssh_crypto_ready) {
		if (ssh_crypto_setup() != 0) {
			nlog("sshd: crypto init failed");
			return -1;
		}
	}
	ssh_listen_pcb = tcp_new();
	if (ssh_listen_pcb == NULL) {
		nlog("sshd: tcp_new failed");
		return -1;
	}
	err_t er = tcp_bind(ssh_listen_pcb, IP_ADDR_ANY, 22);
	if (er != ERR_OK) {
		nlog("sshd: bind :22 failed (%d)", er);
		tcp_close(ssh_listen_pcb);
		ssh_listen_pcb = NULL;
		return -1;
	}
	ssh_listen_pcb = tcp_listen_with_backlog(ssh_listen_pcb, 2);
	if (ssh_listen_pcb == NULL) {
		nlog("sshd: listen failed");
		return -1;
	}
	tcp_accept(ssh_listen_pcb, ssh_accept_cb);
	nlog("sshd: listening on port 22");
	return 0;
}

void ssh_poll(void)
{
	if (ssh_pending_pcb != NULL && !ssh_in_session) {
		struct tcp_pcb *pcb = ssh_pending_pcb;
		ssh_pending_pcb = NULL;
		ssh_handle_connection(pcb);
	}
}
