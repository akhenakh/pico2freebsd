#ifndef PICO2BSD_LWIPOPTS_H
#define PICO2BSD_LWIPOPTS_H

/* lwIP configuration for the FreeBSD/RP2350 bare-metal port (NO_SYS poll). */
#define NO_SYS                      1
#define LWIP_DHCP                   1
#define LWIP_DNS                    1
#define LWIP_RAW                    1
#define LWIP_ICMP                   1
#define LWIP_TCP                    1
#define LWIP_UDP                    1
#define LWIP_NETIF_HOSTNAME         1
#define LWIP_NETIF_STATUS_CALLBACK  1
#define LWIP_SOCKET                 0
#define LWIP_NETCONN                0
/* The virtual AP does not answer ARP for the address it is leasing; skip ACD. */
#define LWIP_DHCP_DOES_ACD_CHECK    0

#define CYW43_HOST_NAME             "pico2bsd"

#define MEMP_NUM_TCP_PCB            24
#define MEMP_NUM_TCP_PCB_LISTEN     4
#define MEMP_NUM_TCP_SEG            48

#define MEM_ALIGNMENT               4
#define MEM_SIZE                    (48 * 1024)
#define TCP_WND                     (4 * TCP_MSS)
#define TCP_SND_BUF                 (4 * TCP_MSS)

#endif
