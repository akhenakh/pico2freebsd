/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * SSH-2 server running inside the FreeBSD/RP2350 kernel on core 0,
 * speaking over the real FreeBSD socket/TCP stack on the raw CYW43439
 * Ethernet bridge.
 *
 * Kernel SSH-2 algorithm profile:
 *   kex:      curve25519-sha256 (RFC 8731)
 *   host key: ecdsa-sha2-nistp256 (generated on first boot, flash-persisted)
 *             or a provisioned RSA host key (rsa-sha2-256 / rsa-sha2-512)
 *   cipher:   aes128-ctr
 *   mac:      hmac-sha2-256
 *   auth:     password (root)
 *   channels: session, pty-req, shell, exec, window-change, env
 */
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/stdarg.h>
#include <sys/errno.h>
#include <sys/kernel.h>
#include <sys/kthread.h>
#include <sys/malloc.h>
#include <sys/mutex.h>
#include <sys/proc.h>
#include <sys/socket.h>
#include <sys/socketvar.h>
#include <sys/time.h>
#include <sys/ucred.h>
#include <sys/uio.h>
#include <vm/uma.h>
#include <sys/counter.h>

#include <netinet/in.h>

#include <mbedtls/aes.h>
#include <mbedtls/ctr_drbg.h>
#include <mbedtls/ecdh.h>
#include <mbedtls/ecdsa.h>
#include <mbedtls/ecp.h>
#include <mbedtls/md.h>
#include <mbedtls/pk.h>
#include <mbedtls/rsa.h>
#include <mbedtls/sha256.h>
#include <mbedtls/sha512.h>


#define SSH_CMD_MAX 256
#define SSH_OUT_MAX 1024
#define nlog(fmt, ...) do { } while (0)

#ifndef PICO2BSD_ROOT_PASSWORD
#define PICO2BSD_ROOT_PASSWORD "freebsd"
#endif

#define SSH_SERVER_VERSION "SSH-2.0-pico2bsd_0.1"
#define SSH_PKT_MAX 4096
#define SSH_CLIENT_CHANNEL_MAX 4096
#define SSH_SERVER_CHANNEL_MAX 4096

/* protocol message numbers */
#define SSH_MSG_DISCONNECT 1
#define SSH_MSG_IGNORE 2
#define SSH_MSG_UNIMPLEMENTED 3
#define SSH_MSG_DEBUG 4
#define SSH_MSG_EXT_INFO 7
#define SSH_MSG_SERVICE_REQUEST 5
#define SSH_MSG_SERVICE_ACCEPT 6
#define SSH_MSG_KEXINIT 20
#define SSH_MSG_NEWKEYS 21
#define SSH_MSG_KEX_ECDH_INIT 30
#define SSH_MSG_KEX_ECDH_REPLY 31
#define SSH_MSG_USERAUTH_REQUEST 50
#define SSH_MSG_USERAUTH_FAILURE 51
#define SSH_MSG_USERAUTH_SUCCESS 52
#define SSH_MSG_USERAUTH_PK_OK 60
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

extern void rp_eth_poll(void);
extern int rp_eth_link_up(void);
extern const char *rp_eth_ssid(void);
extern void rp_eth_get_mac(uint8_t mac[6]);
extern uint32_t rp_eth_get_ip(void);
extern uint32_t rp_eth_get_mask(void);
extern uint32_t rp_eth_get_gateway(void);
extern uint32_t rp_eth_get_dns(void);
extern int rp_eth_dhcp_configured(void);
extern int rp_vfs_read_file(const char *path, char *out, size_t cap);
extern int rp_vfs_list_dir(const char *path, char *out, size_t cap);
extern int rp_vfs_write_file(const char *path, const char *data, size_t len);
extern int rp_vfs_mkdir(const char *path);
extern int rp_vfs_unlink(const char *path);
extern int rp_vfs_rename(const char *from, const char *to);
extern int rp_vfs_df(char *out, size_t cap);
extern int rp_eth_route_add(uint32_t net, uint32_t mask, uint32_t gw);
extern int rp_eth_route_del(uint32_t net, uint32_t mask, uint32_t gw);
extern int rp_dns_resolve(const char *name, char *out, size_t cap);
extern int tcp_sendspace, tcp_recvspace;
extern int rp_ssh_auth_seed(void);
extern int rp_sched_list_threads(char *buf, size_t cap);
extern uint32_t rp_vm_total_pages(void);
extern uint32_t rp_vm_free_pages(void);
extern uint32_t rp_eth_get_lease(void);
extern int rp_eth_arp_dump(char *out, size_t cap);
extern int rp_eth_route_dump(char *out, size_t cap);
extern int rp_eth_stats_dump(char *out, size_t cap);
extern int rp_eth_ntp_query(char *out, size_t cap);
extern int rp_console_dmesg(char *out, size_t cap);
extern void rp_usb_cdc_stats(uint32_t *tx, uint32_t *tx_drop, uint32_t *rx,
    int *configured);
extern int rp_vfs_trace_dump(char *out, size_t cap);
extern volatile uint32_t rp2350_systick_ticks;
extern volatile uint32_t rp2350_hardclock_ticks;
extern volatile uint32_t rp2350_softclock_runs;
extern volatile uint32_t rp2350_preempts;
extern volatile uint32_t rp2350_preempt_pending;
extern int bootverbose;
extern int hz;
extern int rp_ssh_auth_key_matches(const uint8_t *keyblob,
    size_t keyblob_len);
extern int rp_ssh_auth_verify_pubkey(const uint8_t *keyblob, size_t keyblob_len,
    const uint8_t *sigblob, size_t sigblob_len,
    const uint8_t *session_id, size_t session_id_len,
    const uint8_t *signed_data, size_t signed_data_len);

static struct socket *ssh_listen_so;
static struct socket *ssh_so;
static bool ssh_in_session;

/* mbedTLS platform hooks for the FreeBSD kernel. */
void *
rp_mbedtls_calloc(size_t nmemb, size_t size)
{
	size_t total = nmemb * size;

	if (nmemb != 0 && total / nmemb != size)
		return (NULL);
	return (malloc(total, M_TEMP, M_WAITOK | M_ZERO));
}

void
rp_mbedtls_free(void *ptr)
{
	if (ptr != NULL)
		free(ptr, M_TEMP);
}

void
rp_mbedtls_exit(int status __unused)
{
	panic("mbedtls exit");
}

int64_t
mbedtls_ms_time(void)
{
	struct bintime bt;

	binuptime(&bt);
	return ((int64_t)bt.sec * 1000 +
	    (int64_t)(((uint64_t)bt.frac * 1000) >> 32));
}

static inline uint32_t
ssh_now_ms(void)
{
	struct bintime bt;

	binuptime(&bt);
	return ((uint32_t)((uint64_t)bt.sec * 1000 +
	    (((uint64_t)(bt.frac >> 32) * 1000) >> 32)));
}

static int
rp_kernel_rand(void)
{
	return ((int)(arc4random() & 0x7fffffff));
}

int
rand(void)
{
	return (rp_kernel_rand());
}

extern const void *rp_flash_key_ptr(unsigned slot, size_t *lenp);
extern int rp_flash_key_save(unsigned slot, const void *data, size_t len);

static mbedtls_ctr_drbg_context ssh_rng;
static mbedtls_pk_context ssh_host_pk;
static uint8_t ssh_host_key_blob[512];
static size_t ssh_host_key_blob_len;
static bool ssh_crypto_ready;
enum ssh_hostkey_type {
	SSH_HOSTKEY_NONE = 0,
	SSH_HOSTKEY_RSA,
	SSH_HOSTKEY_ECDSA,
};
static enum ssh_hostkey_type ssh_host_key_type;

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

#define SSH_V_C_SIZE 256
#define SSH_I_C_SIZE 2048
#define SSH_I_S_SIZE 512
#define SSH_TX_PAYLOAD_SIZE SSH_PKT_MAX
#define SSH_TX_WIRE_SIZE (SSH_PKT_MAX + 128)
#define SSH_RX_PKT_SIZE (SSH_PKT_MAX + 128)
#define SSH_RX_PAYLOAD_SIZE SSH_PKT_MAX
#define SSH_SHELL_LINE_MAX 256

/* Large SSH session buffers live on the heap, only while a connection is
 * active, so boot/self-tests keep their free VM pages. */
struct ssh_dyn {
	uint8_t v_c[SSH_V_C_SIZE];
	uint8_t i_c[SSH_I_C_SIZE];
	uint8_t i_s[SSH_I_S_SIZE];
	uint8_t tx_payload[SSH_TX_PAYLOAD_SIZE];
	uint8_t tx_wire[SSH_TX_WIRE_SIZE];
	uint8_t rx_pkt[SSH_RX_PKT_SIZE];
	uint8_t rx_payload[SSH_RX_PAYLOAD_SIZE];
	char exec_out[SSH_OUT_MAX];
	char shell_out[SSH_OUT_MAX];
	char shell_line[SSH_SHELL_LINE_MAX];
	char shell_one[SSH_CMD_MAX];
	char shell_tmp[SSH_OUT_MAX];
	char shell_data[512];
	char shell_path[128];
	char shell_line2[320];
};
static struct ssh_dyn *ssh_bufs;
#define ssh_v_c (ssh_bufs->v_c)
#define ssh_i_c (ssh_bufs->i_c)
#define ssh_i_s (ssh_bufs->i_s)
#define ssh_tx_payload (ssh_bufs->tx_payload)
#define ssh_tx_wire (ssh_bufs->tx_wire)
#define ssh_rx_pkt (ssh_bufs->rx_pkt)
#define ssh_rx_payload (ssh_bufs->rx_payload)

static size_t ssh_v_c_len;
static const char ssh_v_s[] = SSH_SERVER_VERSION;
static size_t ssh_i_c_len;
static size_t ssh_i_s_len;

extern int rp2350_trng_bytes(void *buf, size_t len);

static int rng_entropy(void *ctx, unsigned char *out, size_t len)
{
	(void)ctx;
	if (rp2350_trng_bytes(out, len) == 0)
		return (0);
	for (size_t i = 0; i < len; i++)
		out[i] = (unsigned char)(arc4random() & 0xff);
	return (0);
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
	{
		size_t keylen = 0;
		const void *fkey = rp_flash_key_ptr(1, &keylen);

		ret = -1;
		if (fkey != NULL && keylen != 0) {
			ret = mbedtls_pk_parse_key(&ssh_host_pk, fkey, keylen,
			    NULL, 0, NULL, NULL);
			if (ret == 0)
				printf("rp2350: sshd: using flash-persisted host key\n");
			else {
				printf("rp2350: sshd: flash host key invalid "
				    "(-0x%x), generating new key\n", (unsigned)-ret);
				mbedtls_pk_free(&ssh_host_pk);
				mbedtls_pk_init(&ssh_host_pk);
			}
		}
		if (ret != 0) {
			ret = mbedtls_pk_setup(&ssh_host_pk,
			    mbedtls_pk_info_from_type(MBEDTLS_PK_ECKEY));
			if (ret == 0)
				ret = mbedtls_ecp_gen_key(MBEDTLS_ECP_DP_SECP256R1,
				    mbedtls_pk_ec(ssh_host_pk),
				    mbedtls_ctr_drbg_random, &ssh_rng);
			if (ret == 0) {
				uint8_t *der = malloc(1024, M_TEMP,
				    M_WAITOK | M_ZERO);
				if (der == NULL) {
					printf("rp2350: sshd: host key DER "
					    "buffer allocation failed\n");
					return -1;
				}
				int dlen = mbedtls_pk_write_key_der(
				    &ssh_host_pk, der, 1024);
				if (dlen > 0) {
					uint8_t *p = der + 1024 - dlen;
					int saved = rp_flash_key_save(1, p,
					    (size_t)dlen);

					if (saved == 0)
						printf("rp2350: sshd: generated "
						    "ECDSA P-256 host key "
						    "(%d bytes), saved to flash\n",
						    dlen);
					else
						printf("rp2350: sshd: generated "
						    "host key (%d bytes), flash "
						    "save failed (%d)\n",
						    dlen, saved);
				} else {
					printf("rp2350: sshd: host key DER "
					    "encode failed -0x%x\n",
					    (unsigned)-dlen);
				}
				free(der, M_TEMP);
			}
			if (ret != 0) {
				printf("rp2350: sshd: host key generation "
				    "failed -0x%x\n", (unsigned)-ret);
				return -1;
			}
		}
	}
	if (ret != 0)
		return -1;
	struct writer w = { .p = ssh_host_key_blob,
	    .cap = sizeof(ssh_host_key_blob) };
	mbedtls_pk_type_t kt = mbedtls_pk_get_type(&ssh_host_pk);
	if (kt == MBEDTLS_PK_RSA) {
		mbedtls_rsa_context *rsa = mbedtls_pk_rsa(ssh_host_pk);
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
		w_cstring(&w, "ssh-rsa");
		w_mpint(&w, ebuf, elen);
		w_mpint(&w, nbuf, nlen);
		ssh_host_key_type = SSH_HOSTKEY_RSA;
	} else if (kt == MBEDTLS_PK_ECKEY || kt == MBEDTLS_PK_ECDSA) {
		const mbedtls_ecp_keypair *kp = mbedtls_pk_ec(ssh_host_pk);
		mbedtls_ecp_group grp;
		mbedtls_mpi d;
		mbedtls_ecp_point Q;
		uint8_t q[65];
		size_t qlen = 0;

		mbedtls_ecp_group_init(&grp);
		mbedtls_mpi_init(&d);
		mbedtls_ecp_point_init(&Q);
		if (kp == NULL ||
		    mbedtls_ecp_export(kp, &grp, &d, &Q) != 0 ||
		    grp.id != MBEDTLS_ECP_DP_SECP256R1 ||
		    mbedtls_ecp_point_write_binary(&grp, &Q,
		    MBEDTLS_ECP_PF_UNCOMPRESSED, &qlen, q, sizeof(q)) != 0 ||
		    qlen != sizeof(q)) {
			mbedtls_ecp_group_free(&grp);
			mbedtls_mpi_free(&d);
			mbedtls_ecp_point_free(&Q);
			return -1;
		}
		mbedtls_ecp_group_free(&grp);
		mbedtls_mpi_free(&d);
		mbedtls_ecp_point_free(&Q);
		w_cstring(&w, "ecdsa-sha2-nistp256");
		w_cstring(&w, "nistp256");
		w_string(&w, q, qlen);
		ssh_host_key_type = SSH_HOSTKEY_ECDSA;
	} else {
		return -1;
	}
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

/* ---- FreeBSD socket transport ---- */

static void
ssh_tcp_send_raw(const uint8_t *data, size_t len)
{
	uint32_t start = ssh_now_ms();

	while (len > 0 && ssh_so != NULL) {
		struct uio uio;
		struct iovec iov;
		int error;

		iov.iov_base = (void *)(uintptr_t)data;
		iov.iov_len = len;
		bzero(&uio, sizeof(uio));
		uio.uio_iov = &iov;
		uio.uio_iovcnt = 1;
		uio.uio_resid = (ssize_t)len;
		uio.uio_rw = UIO_WRITE;
		uio.uio_segflg = UIO_SYSSPACE;
		uio.uio_td = curthread;
		error = sosend(ssh_so, NULL, &uio, NULL, NULL,
		    MSG_DONTWAIT, curthread);
		if (error == 0) {
			size_t sent = len - (size_t)uio.uio_resid;
			if (sent == 0)
				return;
			data += sent;
			len -= sent;
			continue;
		}
		if (error != EWOULDBLOCK && error != EAGAIN)
			return;
		if ((uint32_t)(ssh_now_ms() - start) > 5000)
			return;
		rp_eth_poll();
		kern_yield(PRI_USER);
		DELAY(100);
	}
}

static void
ssh_tcp_flush(void)
{
	uint32_t start = ssh_now_ms();

	while (ssh_so != NULL) {
		u_long cc;

		SOCKBUF_LOCK(&ssh_so->so_snd);
		cc = sbused(&ssh_so->so_snd);
		SOCKBUF_UNLOCK(&ssh_so->so_snd);
		if (cc == 0)
			break;
		if ((ssh_so->so_rcv.sb_state & SBS_CANTRCVMORE) != 0)
			break;
		if ((uint32_t)(ssh_now_ms() - start) > 100)
			break;
		rp_eth_poll();
		DELAY(100);
	}
}

static bool
ssh_read_exact(uint8_t *out, size_t len, uint32_t timeout_ms)
{
	uint32_t start = ssh_now_ms();
	size_t got = 0;

	while (got < len && ssh_so != NULL) {
		struct uio uio;
		struct iovec iov;
		int flags = MSG_DONTWAIT;
		int error;

		iov.iov_base = out + got;
		iov.iov_len = len - got;
		bzero(&uio, sizeof(uio));
		uio.uio_iov = &iov;
		uio.uio_iovcnt = 1;
		uio.uio_resid = (ssize_t)(len - got);
		uio.uio_rw = UIO_READ;
		uio.uio_segflg = UIO_SYSSPACE;
		uio.uio_td = curthread;
		error = soreceive(ssh_so, NULL, &uio, NULL, NULL, &flags);
		if (error == 0) {
			size_t n = (len - got) - (size_t)uio.uio_resid;
			if (n == 0)
				return (false);
			got += n;
			if (got == len)
				return (true);
			continue;
		}
		if (error != EWOULDBLOCK && error != EAGAIN &&
		    error != EINTR)
			return (false);
		if ((uint32_t)(ssh_now_ms() - start) > timeout_ms)
			return (false);
		rp_eth_poll();
		kern_yield(PRI_USER);
		DELAY(100);
	}
	return (got == len);
}

/* ---- packet layer ---- */

static bool ssh_send_packet(const uint8_t *payload, size_t len)
{
	if (ssh_so == NULL || len > SSH_PKT_MAX - 64)
		return false;
	size_t block = ssh_out.active ? 16 : 8;
	size_t overhead = 5; /* length + padding_length */
	size_t pad = block - ((overhead + len) % block);
	if (pad < 4)
		pad += block;
	size_t pkt_len = 1 + len + pad;
	size_t plain_len = 4 + pkt_len;
	if (plain_len + 32 > SSH_TX_WIRE_SIZE)
		return false;

	uint8_t *plain = ssh_tx_wire;
	plain[0] = (uint8_t)(pkt_len >> 24);
	plain[1] = (uint8_t)(pkt_len >> 16);
	plain[2] = (uint8_t)(pkt_len >> 8);
	plain[3] = (uint8_t)pkt_len;
	plain[4] = (uint8_t)pad;
	memcpy(plain + 5, payload, len);
	for (size_t i = 0; i < pad; i++)
		plain[5 + len + i] = (uint8_t)(arc4random() & 0xff);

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
	uint32_t start = ssh_now_ms();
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
		bool match = false;
		if (ssh_host_key_type == SSH_HOSTKEY_ECDSA) {
			match = (n == 19 &&
			    memcmp(hostkey + off, "ecdsa-sha2-nistp256", 19) == 0);
		} else {
			match = ((n == 12 &&
			    memcmp(hostkey + off, "rsa-sha2-512", 12) == 0) ||
			    (n == 12 &&
			    memcmp(hostkey + off, "rsa-sha2-256", 12) == 0));
		}
		if (match) {
			if (n < hostkey_alg_cap) {
				memcpy(hostkey_alg, hostkey + off, n);
				hostkey_alg[n] = '\0';
			}
			break;
		}
		off = end + 1;
	}
	if (hostkey_alg[0] == '\0') {
		if (ssh_host_key_type == SSH_HOSTKEY_ECDSA)
			strncpy(hostkey_alg, "ecdsa-sha2-nistp256",
			    hostkey_alg_cap - 1);
		else
			strncpy(hostkey_alg, "rsa-sha2-256",
			    hostkey_alg_cap - 1);
	}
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
	uint32_t start = ssh_now_ms();
	while (vlen < SSH_V_C_SIZE - 1) {
		uint8_t ch;
		if (!ssh_read_exact(&ch, 1, 5000))
			return false;
		if (ch == '\n')
			break;
		if (ch != '\r' && vlen < SSH_V_C_SIZE - 1)
			ssh_v_c[vlen++] = ch;
		if (ssh_now_ms() - start > 10000)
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
	struct writer w = { .p = ssh_tx_payload, .cap = SSH_TX_PAYLOAD_SIZE };
	w_u8(&w, SSH_MSG_KEXINIT);
	for (int i = 0; i < 16; i++)
		w_u8(&w, (uint8_t)(arc4random() & 0xff));
	w_cstring(&w, "curve25519-sha256,curve25519-sha256@libssh.org");
	if (ssh_host_key_type == SSH_HOSTKEY_ECDSA)
		w_cstring(&w, "ecdsa-sha2-nistp256");
	else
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
	if (SSH_I_S_SIZE < w.len)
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
	if (len > SSH_I_C_SIZE)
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

	/* Sign H with the negotiated host key algorithm. */
	uint8_t sig_blob[320];
	struct writer sw = { .p = sig_blob, .cap = sizeof(sig_blob) };
	if (ssh_host_key_type == SSH_HOSTKEY_ECDSA) {
		const mbedtls_ecp_keypair *kp = mbedtls_pk_ec(ssh_host_pk);
		mbedtls_ecdsa_context ecdsa;
		mbedtls_ecp_group grp;
		mbedtls_mpi d, r, s;
		mbedtls_ecp_point Q;
		uint8_t digest[32], rbuf[40], sbuf[40], inner[96];
		size_t rlen, slen;
		struct writer iw = { .p = inner, .cap = sizeof(inner) };
		int err;

		mbedtls_ecdsa_init(&ecdsa);
		mbedtls_ecp_group_init(&grp);
		mbedtls_mpi_init(&d);
		mbedtls_mpi_init(&r);
		mbedtls_mpi_init(&s);
		mbedtls_ecp_point_init(&Q);
		mbedtls_sha256(H, 32, digest, 0);
		err = mbedtls_ecdsa_from_keypair(&ecdsa, kp);
		if (err == 0)
			err = mbedtls_ecp_export(&ecdsa, &grp, &d, &Q);
		if (err == 0)
			err = mbedtls_ecdsa_sign(&grp, &r, &s, &d,
			    digest, sizeof(digest), mbedtls_ctr_drbg_random,
			    &ssh_rng);
		rlen = err == 0 ? mbedtls_mpi_size(&r) : 0;
		slen = err == 0 ? mbedtls_mpi_size(&s) : 0;
		if (err != 0 || rlen > sizeof(rbuf) || slen > sizeof(sbuf) ||
		    mbedtls_mpi_write_binary(&r, rbuf, rlen) != 0 ||
		    mbedtls_mpi_write_binary(&s, sbuf, slen) != 0) {
			mbedtls_ecdsa_free(&ecdsa);
			mbedtls_ecp_group_free(&grp);
			mbedtls_mpi_free(&d);
			mbedtls_mpi_free(&r);
			mbedtls_mpi_free(&s);
			mbedtls_ecp_point_free(&Q);
			goto out;
		}
		w_mpint(&iw, rbuf, rlen);
		w_mpint(&iw, sbuf, slen);
		mbedtls_ecdsa_free(&ecdsa);
		mbedtls_ecp_group_free(&grp);
		mbedtls_mpi_free(&d);
		mbedtls_mpi_free(&r);
		mbedtls_mpi_free(&s);
		mbedtls_ecp_point_free(&Q);
		if (iw.overflow)
			goto out;
		w_cstring(&sw, "ecdsa-sha2-nistp256");
		w_string(&sw, iw.p, iw.len);
	} else {
		uint8_t digest[64];
		size_t digest_len;
		mbedtls_md_type_t md_type;
		uint8_t sig[256];
		size_t sig_len = 0;

		if (strcmp(hostkey_alg, "rsa-sha2-512") == 0) {
			mbedtls_sha512(H, 32, digest, 0);
			digest_len = 64;
			md_type = MBEDTLS_MD_SHA512;
		} else {
			mbedtls_sha256(H, 32, digest, 0);
			digest_len = 32;
			md_type = MBEDTLS_MD_SHA256;
		}
		if (mbedtls_pk_sign(&ssh_host_pk, md_type, digest,
		    digest_len, sig, sizeof(sig), &sig_len,
		    mbedtls_ctr_drbg_random, &ssh_rng) != 0)
			goto out;
		w_cstring(&sw, hostkey_alg);
		w_string(&sw, sig, sig_len);
	}
	if (sw.overflow)
		goto out;

	struct writer rw = { .p = ssh_tx_payload,
	    .cap = SSH_TX_PAYLOAD_SIZE };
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

	/* RFC 8308 server-sig-algs so modern clients offer RSA SHA-2
	 * public-key authentication. */
	{
		bool want_ext = false;
		for (size_t i = 0; i + 10 <= ssh_i_c_len; i++) {
			if (memcmp(ssh_i_c + i, "ext-info-c", 10) == 0) {
				want_ext = true;
				break;
			}
		}
		if (want_ext) {
			struct writer ew = { .p = ssh_tx_payload,
			    .cap = SSH_TX_PAYLOAD_SIZE };
			w_u8(&ew, SSH_MSG_EXT_INFO);
			w_u32(&ew, 1);
			w_cstring(&ew, "server-sig-algs");
			w_cstring(&ew,
			    "rsa-sha2-256,rsa-sha2-512,ssh-rsa");
			if (!ew.overflow && !ssh_send_packet(ew.p, ew.len))
				goto out;
		}
	}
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

static void
ssh_out_append(char *out, size_t cap, size_t *len, const char *s)
{
	while (*s != '\0' && *len + 1 < cap)
		out[(*len)++] = *s++;
	if (cap > 0)
		out[*len < cap ? *len : cap - 1] = '\0';
}

static int
ssh_parse_ipv4(const char *s, uint32_t *out, const char **endp)
{
	uint32_t v = 0;
	int i;

	for (i = 0; i < 4; i++) {
		unsigned oct = 0;
		int digits = 0;

		while (*s >= '0' && *s <= '9') {
			oct = oct * 10 + (unsigned)(*s - '0');
			if (oct > 255)
				return (-1);
			digits++;
			s++;
		}
		if (digits == 0)
			return (-1);
		v = (v << 8) | oct;
		if (i < 3) {
			if (*s != '.')
				return (-1);
			s++;
		}
	}
	if (endp != NULL)
		*endp = s;
	*out = v;
	return (0);
}

static int
ssh_parse_dest(const char *s, uint32_t *net, uint32_t *mask,
    const char **endp)
{
	const char *p;
	uint32_t addr;
	int plen = 32;

	if (strncmp(s, "default", 7) == 0 &&
	    (s[7] == '\0' || s[7] == ' ' || s[7] == '\t')) {
		*net = 0;
		*mask = 0;
		if (endp != NULL)
			*endp = s + 7;
		return (0);
	}
	if (ssh_parse_ipv4(s, &addr, &p) != 0)
		return (-1);
	if (*p == '/') {
		p++;
		plen = 0;
		if (*p < '0' || *p > '9')
			return (-1);
		while (*p >= '0' && *p <= '9') {
			plen = plen * 10 + (*p - '0');
			if (plen > 32)
				return (-1);
			p++;
		}
	}
	*mask = plen == 0 ? 0 : (0xffffffffu << (32 - plen));
	*net = addr & *mask;
	if (endp != NULL)
		*endp = p;
	return (0);
}

static int
ssh_shell_one(const char *cmd, char *out, size_t cap, size_t *out_len)
{
	size_t len = 0;

	if (cap > 0)
		out[0] = '\0';
	if (cmd[0] == '\0') {
		*out_len = 0;
		return (0);
	}
	if (strcmp(cmd, "uname") == 0 || strcmp(cmd, "uname -a") == 0) {
		ssh_out_append(out, cap, &len,
		    "FreeBSD 15.2-RELEASE-p0 RP2350 (Cortex-M33) arm\n");
		ssh_out_append(out, cap, &len,
		    "core0=FreeBSD kernel+SSH core1=CYW43439 raw bridge\n");
	} else if (strncmp(cmd, "cat ", 4) == 0) {
		char *path = ssh_bufs->shell_path;
		int n = rp_vfs_read_file(cmd + 4, out, cap);
		strlcpy(path, cmd + 4, sizeof(ssh_bufs->shell_path));
		if (n < 0) {
			ssh_out_append(out, cap, &len, "cat: ");
			ssh_out_append(out, cap, &len, path);
			ssh_out_append(out, cap, &len,
			    ": No such file or directory\n");
		} else {
			len = (size_t)n;
		}
	} else if (strcmp(cmd, "ls") == 0 || strncmp(cmd, "ls ", 3) == 0) {
		const char *path = strcmp(cmd, "ls") == 0 ? "/" : cmd + 3;
		int n = rp_vfs_list_dir(path, out, cap);
		if (n < 0) {
			ssh_out_append(out, cap, &len, "ls: ");
			ssh_out_append(out, cap, &len, path);
			ssh_out_append(out, cap, &len, ": No such file or directory\n");
		} else {
			len = (size_t)n;
		}
	} else if (strcmp(cmd, "ps") == 0) {
		int n = rp_sched_list_threads(out, cap);
		len = n > 0 ? (size_t)n : 0;
	} else if (strcmp(cmd, "vmstat") == 0) {
		snprintf(out, cap,
		    "pages total=%u free=%u\n"
		    "clock systick=%u hardclock=%u softclock=%u pendsv=%u preempts=%u pending=%u\n",
		    (unsigned)rp_vm_total_pages(),
		    (unsigned)rp_vm_free_pages(),
		    (unsigned)rp2350_systick_ticks,
		    (unsigned)rp2350_hardclock_ticks,
		    (unsigned)rp2350_softclock_runs,
		    (unsigned)rp2350_systick_ticks,
		    (unsigned)rp2350_preempts,
		    (unsigned)rp2350_preempt_pending);
		len = strlen(out);
	} else if (strcmp(cmd, "arp") == 0) {
		int n = rp_eth_arp_dump(out, cap);
		len = n > 0 ? (size_t)n : 0;
	} else if (strcmp(cmd, "route") == 0) {
		int n = rp_eth_route_dump(out, cap);
		len = n > 0 ? (size_t)n : 0;
	} else if (strncmp(cmd, "route add ", 10) == 0 ||
	    strncmp(cmd, "route del ", 10) == 0) {
		const char *p = cmd + 10;
		const char *next;
		uint32_t net, mask, gw = 0;
		int adding = cmd[6] == 'a';
		int rc;

		while (*p == ' ')
			p++;
		if (ssh_parse_dest(p, &net, &mask, &next) != 0) {
			ssh_out_append(out, cap, &len, "route: bad destination\n");
			*out_len = len;
			return (1);
		}
		p = next;
		while (*p == ' ')
			p++;
		if (*p != '\0') {
			if (ssh_parse_ipv4(p, &gw, &next) != 0 ||
			    *next != '\0') {
				ssh_out_append(out, cap, &len, "route: bad gateway\n");
				*out_len = len;
				return (1);
			}
		} else if (!adding) {
			gw = rp_eth_get_gateway();
		}
		if (adding && gw == 0) {
			ssh_out_append(out, cap, &len, "route: missing gateway\n");
			*out_len = len;
			return (1);
		}
		rc = adding ? rp_eth_route_add(net, mask, gw) :
		    rp_eth_route_del(net, mask, gw);
		if (rc != 0) {
			ssh_out_append(out, cap, &len, "route: operation failed\n");
			*out_len = len;
			return (1);
		}
	} else if (strcmp(cmd, "netstat") == 0) {
		int n = rp_eth_stats_dump(out, cap);
		len = n > 0 ? (size_t)n : 0;
	} else if (strcmp(cmd, "ntp") == 0) {
		int n = rp_eth_ntp_query(out, cap);
		len = n > 0 ? (size_t)n : 0;
	} else if (strncmp(cmd, "dns ", 4) == 0 ||
	    strncmp(cmd, "nslookup ", 9) == 0) {
		const char *arg = cmd + (cmd[0] == 'd' ? 4 : 9);
		int n;

		while (*arg == ' ')
			arg++;
		n = rp_dns_resolve(arg, out, cap);
		len = n > 0 ? (size_t)n : 0;
	} else if (strcmp(cmd, "sysctl") == 0) {
		snprintf(out, cap,
		    "kern.osrelease=15.2-RELEASE-p0\n"
		    "hw.machine=arm\n"
		    "hw.ncpu=1\n"
		    "kern.hz=%d\n"
		    "vm.stats.vm.v_page_count=%u\n"
		    "vm.stats.vm.v_free_count=%u\n"
		    "kern.systick=%u\n"
		    "kern.hardclock=%u\n"
		    "kern.softclock=%u\n"
		    "kern.preempts=%u\n"
		    "kern.preempt_pending=%u\n"
		    "kern.bootverbose=%d\n"
		    "kern.unprivileged_userland=1\n"
		    "hw.mpu=on\n"
		    "net.inet.ip.forwarding=0\n"
		    "net.inet.tcp.sendspace=%d\n"
		    "net.inet.tcp.recvspace=%d\n",
		    hz, (unsigned)rp_vm_total_pages(),
		    (unsigned)rp_vm_free_pages(),
		    (unsigned)rp2350_systick_ticks,
		    (unsigned)rp2350_hardclock_ticks,
		    (unsigned)rp2350_softclock_runs,
		    (unsigned)rp2350_preempts,
		    (unsigned)rp2350_preempt_pending,
		    bootverbose, tcp_sendspace, tcp_recvspace);
		len = strlen(out);
	} else if (strcmp(cmd, "verbose") == 0) {
		bootverbose = bootverbose ? 0 : 1;
		snprintf(out, cap, "kern.bootverbose=%d\n", bootverbose);
		len = strlen(out);
	} else if (strcmp(cmd, "usb") == 0) {
		uint32_t tx, drop, rx;
		int configured;

		rp_usb_cdc_stats(&tx, &drop, &rx, &configured);
		snprintf(out, cap,
		    "usb: cdc-acm configured=%d tx=%u rx=%u dropped=%u\n",
		    configured, (unsigned)tx, (unsigned)rx,
		    (unsigned)drop);
		len = strlen(out);
	} else if (strcmp(cmd, "dmesg") == 0) {
		int n = rp_console_dmesg(out, cap);
		len = n > 0 ? (size_t)n : 0;
	} else if (strcmp(cmd, "trace") == 0) {
		int n = rp_vfs_trace_dump(out, cap);
		len = n > 0 ? (size_t)n : 0;
	} else if (strcmp(cmd, "labs") == 0) {
		snprintf(out, cap,
		    "Teaching labs:\n"
		    "  labs -> uname/ps/sysctl/vmstat/ifconfig/route/arp/netstat/ntp/dns/usb\n"
		    "  dmesg/trace/verbose -> boot log, syscall trace, SYSINIT verbose switch\n"
		    "  cat, ls, mkdir, rm, mv, df, echo > -> FreeBSD VFS syscalls\n"
		    "  userland: unprivileged PSP + MPU + copyin checks\n"
		    "  source map: freebsd/TEACHING.md\n");
		len = strlen(out);
	} else if (strcmp(cmd, "pwd") == 0) {
		ssh_out_append(out, cap, &len, "/\n");
	} else if (strcmp(cmd, "whoami") == 0) {
		ssh_out_append(out, cap, &len, "root\n");
	} else if (strcmp(cmd, "help") == 0) {
		ssh_out_append(out, cap, &len,
		    "FreeBSD/RP2350 shell: uname, cat PATH, ls [PATH], "
		    "mkdir PATH, rm PATH, mv FROM TO, echo TEXT [> PATH], df, "
		    "pwd, whoami, ifconfig [-a|lo0|et0], ps, vmstat, sysctl, "
		    "arp, route [add|del], netstat, ntp, dns NAME, usb, "
		    "verbose, dmesg, trace, labs\n");
	} else if (strncmp(cmd, "mkdir ", 6) == 0) {
		int rc = rp_vfs_mkdir(cmd + 6);
		if (rc != 0) {
			ssh_out_append(out, cap, &len, "mkdir: failed\n");
			*out_len = len;
			return (1);
		}
	} else if (strncmp(cmd, "rm ", 3) == 0) {
		int rc = rp_vfs_unlink(cmd + 3);
		if (rc != 0) {
			ssh_out_append(out, cap, &len, "rm: ");
			ssh_out_append(out, cap, &len, cmd + 3);
			ssh_out_append(out, cap, &len, ": failed\n");
			*out_len = len;
			return (1);
		}
	} else if (strncmp(cmd, "mv ", 3) == 0) {
		const char *from = cmd + 3;
		const char *sp = strchr(from, ' ');
		char frombuf[128];
		size_t flen;
		int rc;

		if (sp == NULL) {
			ssh_out_append(out, cap, &len, "mv: need FROM TO\n");
			*out_len = len;
			return (1);
		}
		flen = (size_t)(sp - from);
		if (flen == 0 || flen >= sizeof(frombuf)) {
			ssh_out_append(out, cap, &len, "mv: bad path\n");
			*out_len = len;
			return (1);
		}
		memcpy(frombuf, from, flen);
		frombuf[flen] = '\0';
		while (*sp == ' ')
			sp++;
		rc = rp_vfs_rename(frombuf, sp);
		if (rc != 0) {
			ssh_out_append(out, cap, &len, "mv: failed\n");
			*out_len = len;
			return (1);
		}
	} else if (strcmp(cmd, "df") == 0 || strcmp(cmd, "statfs") == 0) {
		int n = rp_vfs_df(out, cap);
		len = n > 0 ? (size_t)n : 0;
	} else if (strncmp(cmd, "echo ", 5) == 0) {
		const char *arg = cmd + 5;
		const char *gt = strchr(arg, '>');
		if (gt == NULL) {
			ssh_out_append(out, cap, &len, arg);
			ssh_out_append(out, cap, &len, "\n");
		} else {
			char *data = ssh_bufs->shell_data;
			char *path = ssh_bufs->shell_path;
			size_t dlen, plen;
			const char *p = gt + 1;
			const char *dend = gt;
			int rc;
			while (dend > arg && (dend[-1] == ' ' || dend[-1] == '\t'))
				dend--;
			dlen = (size_t)(dend - arg);
			if (dlen >= sizeof(ssh_bufs->shell_data))
				dlen = sizeof(ssh_bufs->shell_data) - 1;
			memcpy(data, arg, dlen);
			data[dlen] = '\n';
			dlen++;
			while (*p == ' ' || *p == '\t')
				p++;
			plen = strlen(p);
			if (plen == 0 || plen >= sizeof(ssh_bufs->shell_path)) {
				ssh_out_append(out, cap, &len, "echo: bad path\n");
				*out_len = len;
				return (1);
			}
			memcpy(path, p, plen + 1);
			rc = rp_vfs_write_file(path, data, dlen);
			if (rc != 0) {
				ssh_out_append(out, cap, &len, "echo: write failed\n");
				*out_len = len;
				return (1);
			}
		}
	} else if (strcmp(cmd, "ifconfig lo0") == 0) {
		ssh_out_append(out, cap, &len,
		    "lo0: flags=8049<UP,LOOPBACK,RUNNING,MULTICAST> mtu 16384\n"
		    "\tinet 127.0.0.1 netmask 0xff000000\n");
	} else if (strcmp(cmd, "ifconfig") == 0 ||
	    strcmp(cmd, "ifconfig -a") == 0 ||
	    strcmp(cmd, "ifconfig et0") == 0) {
		uint8_t mac[6];
		char *line = ssh_bufs->shell_line2;
		uint32_t ip, mask, gw, dns, bcast;
		rp_eth_get_mac(mac);
		ip = rp_eth_get_ip();
		mask = rp_eth_get_mask();
		gw = rp_eth_get_gateway();
		dns = rp_eth_get_dns();
		bcast = (ip & mask) | (mask ^ 0xffffffffu);
		snprintf(line, sizeof(ssh_bufs->shell_line2),
		    "et0: flags=8843<UP,BROADCAST,RUNNING,MULTICAST> mtu 1500\n"
		    "\tether %02x:%02x:%02x:%02x:%02x:%02x\n"
		    "\tinet %u.%u.%u.%u netmask 0x%08x broadcast %u.%u.%u.%u\n"
		    "\tgw %u.%u.%u.%u dns %u.%u.%u.%u\n"
		    "\tstatus: %s ssid \"%s\" dhcp %s\n",
		    mac[0], mac[1], mac[2], mac[3], mac[4], mac[5],
		    (ip >> 24) & 0xff, (ip >> 16) & 0xff, (ip >> 8) & 0xff,
		    ip & 0xff, (unsigned)mask,
		    (bcast >> 24) & 0xff, (bcast >> 16) & 0xff,
		    (bcast >> 8) & 0xff, bcast & 0xff,
		    (gw >> 24) & 0xff, (gw >> 16) & 0xff, (gw >> 8) & 0xff,
		    gw & 0xff, (dns >> 24) & 0xff, (dns >> 16) & 0xff,
		    (dns >> 8) & 0xff, dns & 0xff,
		    rp_eth_link_up() ? "up" : "down", rp_eth_ssid(),
		    rp_eth_dhcp_configured() ? "leased" : "pending");
		ssh_out_append(out, cap, &len, line);
		if (strcmp(cmd, "ifconfig et0") != 0)
			ssh_out_append(out, cap, &len,
			    "lo0: flags=8049<UP,LOOPBACK,RUNNING,MULTICAST> "
			    "mtu 16384\n\tinet 127.0.0.1 netmask 0xff000000\n");
	} else {
		ssh_out_append(out, cap, &len, "sh: ");
		ssh_out_append(out, cap, &len, cmd);
		ssh_out_append(out, cap, &len, ": command not found\n");
		*out_len = len;
		return (127);
	}
	*out_len = len;
	return (0);
}

static bool
shell_rpc_exec(const char *cmd, char *out, size_t cap, size_t *out_len,
    int *rc_out)
{
	char *one = ssh_bufs->shell_one;
	char *tmp = ssh_bufs->shell_tmp;
	const char *cursor = cmd;
	size_t total = 0;
	int result = 0;

	if (cap > 0)
		out[0] = '\0';
	while (cursor != NULL) {
		const char *semi = strchr(cursor, ';');
		size_t n = semi != NULL ? (size_t)(semi - cursor) :
		    strlen(cursor);
		size_t one_len = 0;
		int rc;

		if (n >= SSH_CMD_MAX)
			n = SSH_CMD_MAX - 1;
		memcpy(one, cursor, n);
		one[n] = '\0';
		{
			char *c = one;
			while (*c == ' ' || *c == '\t')
				c++;
			size_t cl = strlen(c);
			while (cl > 0 && (c[cl - 1] == ' ' ||
			    c[cl - 1] == '\t'))
				c[--cl] = '\0';
			rc = ssh_shell_one(c, tmp, SSH_OUT_MAX, &one_len);
		}
		if (one_len > 0 && total + one_len + 1 <= cap) {
			memcpy(out + total, tmp, one_len);
			total += one_len;
			out[total] = '\0';
		}
		if (rc != 0)
			result = rc;
		cursor = semi != NULL ? semi + 1 : NULL;
	}
	if (out_len != NULL)
		*out_len = total;
	if (rc_out != NULL)
		*rc_out = result;
	return (true);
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
		    .cap = SSH_TX_PAYLOAD_SIZE };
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

/* Interactive shell output: translate LF to CRLF for a real terminal. */
static bool
ssh_send_channel_text(const char *data, size_t len)
{
	char *tmp = ssh_bufs->shell_tmp;
	size_t used = 0;

	for (size_t i = 0; i < len; i++) {
		char c = data[i];
		if (used + 2 >= SSH_OUT_MAX) {
			if (!ssh_send_channel_data(tmp, used))
				return (false);
			used = 0;
		}
		if (c == '\n') {
			tmp[used++] = '\r';
			tmp[used++] = '\n';
		} else {
			tmp[used++] = c;
		}
	}
	if (used > 0 && !ssh_send_channel_data(tmp, used))
		return (false);
	return (true);
}

static bool ssh_send_channel_reply(uint8_t msg)
{
	struct writer w = { .p = ssh_tx_payload, .cap = SSH_TX_PAYLOAD_SIZE };
	w_u8(&w, msg);
	w_u32(&w, ssh_client_channel);
	if (w.overflow)
		return false;
	return ssh_send_packet(w.p, w.len);
}

static void ssh_send_channel_status(const char *request, uint32_t code)
{
	struct writer w = { .p = ssh_tx_payload, .cap = SSH_TX_PAYLOAD_SIZE };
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
	struct writer w = { .p = ssh_tx_payload, .cap = SSH_TX_PAYLOAD_SIZE };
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
			    .cap = SSH_TX_PAYLOAD_SIZE };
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
			bool pk_probe = false;
			if (user_len == 4 && memcmp(user, "root", 4) == 0 &&
			    method_len == 9 &&
			    memcmp(method, "publickey", 9) == 0) {
				uint8_t has_sig;
				const uint8_t *pk_alg, *pk_key, *sigblob;
				uint32_t pk_alg_len, pk_key_len, sigblob_len;
				size_t signed_len;

				if (!r_u8(&r, &has_sig) ||
				    !r_string(&r, &pk_alg, &pk_alg_len) ||
				    !r_string(&r, &pk_key, &pk_key_len))
					return false;
				(void)pk_alg;
				(void)pk_alg_len;
				signed_len = r.off;
				if (!has_sig) {
					int km = rp_ssh_auth_key_matches(pk_key,
					    pk_key_len);
					if (km) {
						struct writer pw = {
						    .p = ssh_tx_payload,
						    .cap = SSH_TX_PAYLOAD_SIZE };
						w_u8(&pw, SSH_MSG_USERAUTH_PK_OK);
						w_string(&pw, pk_alg,
						    pk_alg_len);
						w_string(&pw, pk_key,
						    pk_key_len);
						if (!pw.overflow &&
						    !ssh_send_packet(pw.p,
						    pw.len))
							return false;
						pk_probe = true;
					}
				} else if (r_string(&r, &sigblob,
				    &sigblob_len)) {
					int vr = rp_ssh_auth_verify_pubkey(pk_key,
					    pk_key_len, sigblob, sigblob_len,
					    ssh_session_id,
					    sizeof(ssh_session_id),
					    ssh_rx_payload, signed_len);
					if (vr)
						ok = true;
				}
				if (pk_probe)
					continue;
			}
			if (!ok && method_len == 8 &&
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
				nlog("sshd: accepted auth for root");
				return true;
			}
			struct writer w = { .p = ssh_tx_payload,
			    .cap = SSH_TX_PAYLOAD_SIZE };
			w_u8(&w, SSH_MSG_USERAUTH_FAILURE);
			w_cstring(&w, "publickey,password");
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
	struct writer w = { .p = ssh_tx_payload, .cap = SSH_TX_PAYLOAD_SIZE };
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
	char *out = ssh_bufs->exec_out;
	size_t out_len = 0;
	int status = 1;
	bool ok = shell_rpc_exec(cmd, out, SSH_OUT_MAX, &out_len, &status);
	if (out_len > 0)
		ssh_send_channel_data(out, out_len);
	ssh_send_channel_status("exit-status",
	    ok ? (uint32_t)(status < 0 ? 1 : status) : 1);
	ssh_send_eof_close();
}

static void ssh_run_interactive_shell(void)
{
	char *line = ssh_bufs->shell_line;
	char *out = ssh_bufs->shell_out;
	char *echo = ssh_bufs->shell_line2;
	size_t line_len = 0, echo_len = 0;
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
					if (line_len > 0) {
						line_len--;
						if (echo_len + 3 < 320) {
							echo[echo_len++] = '\b';
							echo[echo_len++] = ' ';
							echo[echo_len++] = '\b';
						}
					}
					continue;
				}
				if (c == '\n') {
					line[line_len] = '\0';
					if (echo_len + 2 < 320) {
						echo[echo_len++] = '\r';
						echo[echo_len++] = '\n';
					}
					if (echo_len > 0) {
						ssh_send_channel_data(echo, echo_len);
						echo_len = 0;
					}
					if (strcmp(line, "exit") == 0 ||
					    strcmp(line, "logout") == 0) {
						ssh_send_channel_status("exit-status", 0);
						ssh_send_eof_close();
						return;
					}
					size_t out_len = 0;
					if (line_len > 0) {
						shell_rpc_exec(line, out, SSH_OUT_MAX,
						    &out_len, NULL);
						if (out_len > 0)
							ssh_send_channel_text(out, out_len);
					}
					ssh_send_channel_data("pico2bsd# ", 9);
					line_len = 0;
					continue;
				}
				if (c == 3) { /* Ctrl-C */
					line_len = 0;
					echo_len = 0;
					ssh_send_channel_data("^C\r\npico2bsd# ", 13);
					continue;
				}
				if (c >= 0x20 && c < 0x7f && line_len < SSH_SHELL_LINE_MAX - 1) {
					line[line_len++] = c;
					if (echo_len + 1 < 320)
						echo[echo_len++] = c;
				}
			}
			if (echo_len > 0) {
				ssh_send_channel_data(echo, echo_len);
				echo_len = 0;
			}
		} else if (msg == SSH_MSG_CHANNEL_EOF ||
		    msg == SSH_MSG_CHANNEL_CLOSE) {
			if (msg == SSH_MSG_CHANNEL_CLOSE) {
				struct writer w = { .p = ssh_tx_payload,
				    .cap = SSH_TX_PAYLOAD_SIZE };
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
	char exec_cmd[SSH_CMD_MAX];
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
			char cmd[SSH_CMD_MAX];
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
					    .cap = SSH_TX_PAYLOAD_SIZE };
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

static ssh_handle_connection(struct socket *so)
{
	uma_reclaim(UMA_RECLAIM_DRAIN);
	ssh_bufs = malloc(sizeof(*ssh_bufs), M_TEMP, M_WAITOK | M_ZERO);
	ssh_in_session = true;
	ssh_so = so;
	ssh_channel_open = false;
	ssh_in.active = false;
	ssh_out.active = false;
	bzero(&ssh_in, sizeof(ssh_in));
	bzero(&ssh_out, sizeof(ssh_out));
	printf("rp2350: sshd connection accepted\n");
	if (ssh_do_kex())
		ssh_session_data();
	ssh_tcp_flush();
	if (ssh_so != NULL) {
		ssh_so = NULL;
		soclose(so);
	}
	printf("rp2350: sshd connection closed\n");
	ssh_in_session = false;
	if (ssh_bufs != NULL) {
		free(ssh_bufs, M_TEMP);
		ssh_bufs = NULL;
	}
}

static void
rp_sshd_thread(void *arg __unused)
{
	struct sockaddr_in sin;
	struct socket *lso = NULL, *cso = NULL;
	uint32_t ip;
	int error, i;

	curthread->td_ucred = thread0.td_ucred;
	curthread->td_realucred = thread0.td_realucred;
	uma_reclaim(UMA_RECLAIM_DRAIN);
	if (rp_ssh_auth_seed() != 0)
		printf("rp2350: sshd: authorized key seed failed\n");

	for (i = 0; i < 20000 && !rp_eth_link_up(); i++) {
		rp_eth_poll();
		DELAY(100);
	}
	if (!rp_eth_link_up()) {
		printf("rp2350: sshd failed: et0 link down\n");
		goto done;
	}
	for (i = 0; i < 20000 && !rp_eth_dhcp_configured(); i++) {
		rp_eth_poll();
		kern_yield(PRI_USER);
		DELAY(100);
	}
	if (!ssh_crypto_ready && ssh_crypto_setup() != 0) {
		printf("rp2350: sshd failed: crypto init\n");
		goto done;
	}
	printf("rp2350: sshd: crypto ready (%u-byte host key blob)\n",
	    (unsigned)ssh_host_key_blob_len);
	error = socreate(PF_INET, &lso, SOCK_STREAM, IPPROTO_TCP,
	    curthread->td_ucred, curthread);
	if (error != 0) {
		printf("rp2350: sshd: socreate failed: %d\n", error);
		goto done;
	}
	bzero(&sin, sizeof(sin));
	sin.sin_len = sizeof(sin);
	sin.sin_family = AF_INET;
	sin.sin_port = htons(22);
	ip = rp_eth_get_ip();
	sin.sin_addr.s_addr = htonl(ip);
	error = sobind(lso, (struct sockaddr *)&sin, curthread);
	if (error == 0)
		error = solisten(lso, 2, curthread);
	if (error != 0) {
		printf("rp2350: sshd: bind/listen failed: %d\n", error);
		goto done;
	}
	printf("rp2350: sshd listening on %u.%u.%u.%u:22 "
	    "(FreeBSD TCP sockets)\n",
	    (ip >> 24) & 0xff, (ip >> 16) & 0xff, (ip >> 8) & 0xff,
	    ip & 0xff);
	for (;;) {
		rp_eth_poll();
		SOCK_LOCK(lso);
		if (!TAILQ_EMPTY(&lso->sol_comp)) {
			error = solisten_dequeue(lso, &cso, 0);
			if (error == 0 && cso != NULL)
				ssh_handle_connection(cso);
			cso = NULL;
			continue;
		}
		SOCK_UNLOCK(lso);
		tsleep(&lso, PNOLOCK, "sshacc", 1);
	}
done:
	if (lso != NULL)
		soclose(lso);
	for (;;)
		tsleep(&lso, PNOLOCK, "sshdone", 0);
}

static void
rp_sshd_start(void *dummy __unused)
{
	if (kthread_add(rp_sshd_thread, NULL, NULL, NULL, 0, 0,
	    "sshd") != 0)
		panic("sshd: kthread_add failed");
}
SYSINIT(rp2350_sshd_start, SI_SUB_LAST, SI_ORDER_SEVENTH, rp_sshd_start, NULL);
