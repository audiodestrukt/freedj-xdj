// The CDJ-2000's Ethernet (the SH7763's E-DMAC + EtherC at 0xFEF00000) and
// a small IPv4 stack on it: ARP, a link-local address, UDP sockets (a
// datagram larger than a frame goes out in IP fragments; none are taken in),
// and a reset for every TCP connection attempt (we listen on none).  The
// sockets back the lwIP shim (shim/lwip/sockets.h) that freedj-esp's Link
// code is written against; net:: (p4/deck/main/net.h) is implemented here.
#pragma once
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
void net_init(const uint8_t mac[6]);
void net_poll(void);                    // take received frames; called from every yield

// UDP sockets.  Addresses and ports in network byte order, as in sockaddr_in.
int  udp_open(void);                    // -1 when all are taken
int  udp_bind(int s, uint16_t port);    // 0 on success
int  udp_big(int s);                    // let the socket take datagrams up to 9 KB (IP fragments reassembled); 0 on success
int  udp_send(int s, uint32_t ip, uint16_t port, const void *data, int len);
int  udp_recv(int s, void *buf, int max, uint32_t *ip, uint16_t *port);  // -1 when nothing waits
uint32_t udp_drops(void);             // datagrams dropped on a full socket queue, so far
int  udp_ready(int s);                  // a datagram waits
uint32_t udp_age_us(int s);           // how long the oldest waiting datagram has waited (0: none)

// TCP: listening ports and their connections, by index.  Host byte order.
int  tcp_listen(uint16_t port);         // 0 on success
int  tcp_accept(uint16_t port);
int  tcp_connect(uint32_t ip, uint16_t port);   // ours, to a peer: a connection (tcp_state for when it opens); -1: its MAC not known yet, try again; -2: none free
int  tcp_state(int c);                  // 1 open, 0 connecting, -1 refused / failed / gone         // a new connection on `port`, or -1
void net_diag(uint32_t ip);              // print why a peer is not heard (ARP, TX ring, drops)
int  tcp_recv(int c, void *buf, int max);   // bytes read; 0: none yet; -1: closed (the peer's FIN, read out) or gone
int  tcp_send(int c, const void *data, int len);   // bytes queued (fewer when the buffer is full); -1: gone
int  tcp_unsent(int c);                 // bytes queued and not yet acknowledged
void tcp_close(int c);                  // FIN once everything queued is sent; the slot frees itself
#ifdef __cplusplus
}
#endif
