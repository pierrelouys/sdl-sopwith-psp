//
// PSP ad hoc (Wi-Fi, no access point) transport for network games.
//
// This replaces tcpcomm.c in the PSP build and implements the same byte
// stream API (commconnect / commlisten / commin / commout / commterm), so the
// game's protocol code in swasynio.c does not change.
//
// The radio side follows the Mario Kart 64 port's net_adhoc.c: load the net
// modules, sceNetInit, adhoc + adhocctl init, join a named ad hoc group, then
// use one PDP socket. PDP is datagram based and unreliable, but Sopwith needs
// an ordered, lossless byte stream, so a very small reliable layer is built on
// top of it:
//
//  - Every byte ever written gets an absolute stream offset.
//  - Every packet carries (offset of its first payload byte, how many of the
//    peer's bytes we have received in order, payload).
//  - The payload is always everything the peer has not yet acknowledged, so a
//    lost packet is repaired by the next one (the same idea as the MK64
//    port's input redundancy). The receiver only accepts bytes that continue
//    its stream exactly, so duplicates and reordering are harmless.
//
// Pairing: the host (commlisten) waits for a HELLO broadcast, the joiner
// (commconnect) broadcasts HELLO until a HOST packet answers. After that all
// packets are unicast between the two MAC addresses.
//
//

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include <pspkernel.h>
#include <pspctrl.h>
#include <psputility.h>
#include <psputility_netmodules.h>
#include <pspnet.h>
#include <pspnet_adhoc.h>
#include <pspnet_adhocctl.h>
#include <pspwlan.h>

#include "sw.h"
#include "swasynio.h"
#include "swtitle.h"
#include "tcpcomm.h"
#include "timer.h"
#include "video.h"

#define ADHOC_GROUP     "SOPWITH"       // at most 8 alphanumeric characters
#define ADHOC_PORT      0x5357          // 'SW'
#define ADHOC_BUFSIZE   0x2000
#define WOULD_BLOCK     0x80410709u     // PDP "nothing to read / buffer full"

#define PKT_HELLO       1               // joiner -> everyone: looking for a host
#define PKT_HOST        2               // host -> joiner: I am the host
#define PKT_DATA        3               // stream data and/or acknowledgement

#define HDR_LEN         16
#define MAX_PAYLOAD     512
#define TX_SIZE         4096            // power of two
#define RX_SIZE         4096            // power of two

#define RESEND_MS       100             // resend unacknowledged data after this
#define ACK_MS          30              // acknowledge received data after this
#define KEEPALIVE_MS    250             // send something at least this often
#define HELLO_MS        250             // joiner: repeat HELLO this often
#define PEER_TIMEOUT_MS 20000           // no packet at all from the peer
#define LINK_UP_MS      15000           // wait this long for the group

static int pdp = -1;
static bool modules_loaded[2];
static bool net_inited;
static bool adhocctl_inited;
static bool adhoc_inited;
static bool am_host;
static bool have_peer;
static bool failed;
static char error_msg[96];

static unsigned char my_mac[6];
static unsigned char peer_mac[6];
static const unsigned char bcast_mac[6] = {0xff, 0xff, 0xff, 0xff, 0xff, 0xff};

static unsigned char tx_buf[TX_SIZE];
static unsigned int tx_end;             // bytes ever written
static unsigned int tx_acked;           // bytes the peer has confirmed
static bool tx_new;                     // written since the last packet

static unsigned char rx_buf[RX_SIZE];
static unsigned int rx_count;           // bytes ever received in order
static unsigned int rx_read;            // bytes handed to commin()
static bool ack_owed;                   // received data we have not acked

static int last_send_ms;
static int last_recv_ms;
static int last_poll_ms = -1;

static void Fail(const char *what, int rc)
{
	if (!failed) {
		if (rc != 0) {
			snprintf(error_msg, sizeof(error_msg), "%s (%08X)",
			         what, (unsigned int) rc);
		} else {
			snprintf(error_msg, sizeof(error_msg), "%s", what);
		}
		fprintf(stderr, "adhoc: %s\n", error_msg);
	}
	failed = true;
}

bool commfailed(void)
{
	return failed;
}

const char *commerror(void)
{
	return error_msg;
}

// Select cancels waiting, as in the options menu; ctlbreak() also pumps the
// SDL events, which is what lets HOME -> Exit Game work while we wait.
static bool AbortRequested(void)
{
	SceCtrlData pad;

	if (ctlbreak()) {
		return true;
	}
	sceCtrlPeekBufferPositive(&pad, 1);
	return (pad.Buttons & PSP_CTRL_SELECT) != 0;
}

// For the game's own wait loops (swasynio.c).
bool commabort(void)
{
	if (AbortRequested()) {
		Fail("cancelled", 0);
		return true;
	}
	return false;
}

static void Put32(unsigned char *p, unsigned int v)
{
	p[0] = v & 0xff;
	p[1] = (v >> 8) & 0xff;
	p[2] = (v >> 16) & 0xff;
	p[3] = (v >> 24) & 0xff;
}

static unsigned int Get32(const unsigned char *p)
{
	return p[0] | (p[1] << 8) | (p[2] << 16) | ((unsigned int) p[3] << 24);
}

// ---------------------------------------------------------------------------
// Radio bring-up and tear-down

void commterm(void)
{
	if (pdp >= 0) {
		sceNetAdhocPdpDelete(pdp, 0);
		pdp = -1;
	}
	if (adhocctl_inited) {
		sceNetAdhocctlDisconnect();
		sceNetAdhocctlTerm();
		adhocctl_inited = false;
	}
	if (adhoc_inited) {
		sceNetAdhocTerm();
		adhoc_inited = false;
	}
	if (net_inited) {
		sceNetTerm();
		net_inited = false;
	}
	if (modules_loaded[1]) {
		sceUtilityUnloadNetModule(PSP_NET_MODULE_ADHOC);
		modules_loaded[1] = false;
	}
	if (modules_loaded[0]) {
		sceUtilityUnloadNetModule(PSP_NET_MODULE_COMMON);
		modules_loaded[0] = false;
	}
	have_peer = false;
}

// Returns true when the group is joined and the PDP socket exists.
static bool StartRadio(void)
{
	static bool atexit_set;
	struct productStruct product;
	int rc, state = 0, waited;

	failed = false;
	error_msg[0] = '\0';
	have_peer = false;
	tx_end = tx_acked = 0;
	rx_count = rx_read = 0;
	tx_new = false;
	ack_owed = false;
	last_poll_ms = -1;

	if (!atexit_set) {
		atexit(commterm);
		atexit_set = true;
	}

	if (sceWlanGetSwitchState() != 1) {
		Fail("WLAN switch is off", 0);
		return false;
	}

	rc = sceUtilityLoadNetModule(PSP_NET_MODULE_COMMON);
	if (rc < 0) {
		Fail("load NET_COMMON failed", rc);
		return false;
	}
	modules_loaded[0] = true;

	rc = sceUtilityLoadNetModule(PSP_NET_MODULE_ADHOC);
	if (rc < 0) {
		Fail("load NET_ADHOC failed", rc);
		return false;
	}
	modules_loaded[1] = true;

	rc = sceNetInit(0x20000, 0x20, 0x1000, 0x20, 0x1000);  // 128 KB pool
	if (rc < 0) {
		Fail("sceNetInit failed", rc);
		return false;
	}
	net_inited = true;

	rc = sceNetAdhocInit();
	if (rc < 0) {
		Fail("sceNetAdhocInit failed", rc);
		return false;
	}
	adhoc_inited = true;

	memset(&product, 0, sizeof(product));
	product.unknown = 0;
	memcpy(product.product, "SOPWITHPS", 9);
	rc = sceNetAdhocctlInit(0x2000, 0x20, &product);
	if (rc < 0) {
		Fail("sceNetAdhocctlInit failed", rc);
		return false;
	}
	adhocctl_inited = true;

	rc = sceNetAdhocctlConnect(ADHOC_GROUP);
	if (rc < 0) {
		Fail("sceNetAdhocctlConnect failed", rc);
		return false;
	}

	for (waited = 0; waited < LINK_UP_MS; waited += 50) {
		sceNetAdhocctlGetState(&state);
		if (state == 1) {  // connected
			break;
		}
		if (AbortRequested()) {
			Fail("cancelled", 0);
			return false;
		}
		sceKernelDelayThread(50 * 1000);
	}
	if (state != 1) {
		Fail("could not join the ad hoc group", state);
		return false;
	}

	sceWlanGetEtherAddr(my_mac);
	pdp = sceNetAdhocPdpCreate(my_mac, ADHOC_PORT, ADHOC_BUFSIZE, 0);
	if (pdp < 0) {
		rc = pdp;
		pdp = -1;
		Fail("sceNetAdhocPdpCreate failed", rc);
		return false;
	}

	fprintf(stderr, "adhoc: group %s joined, mac %02X:%02X:%02X:%02X:%02X:%02X\n",
	        ADHOC_GROUP, my_mac[0], my_mac[1], my_mac[2], my_mac[3],
	        my_mac[4], my_mac[5]);
	return true;
}

// ---------------------------------------------------------------------------
// Packets

static void SendPacket(const unsigned char *dest, int type,
                       unsigned int off, const unsigned char *payload, int len)
{
	unsigned char pkt[HDR_LEN + MAX_PAYLOAD];

	pkt[0] = 'S';
	pkt[1] = 'W';
	pkt[2] = type;
	pkt[3] = 0;
	Put32(pkt + 4, off);
	Put32(pkt + 8, rx_count);
	pkt[12] = len & 0xff;
	pkt[13] = (len >> 8) & 0xff;
	pkt[14] = pkt[15] = 0;
	if (len > 0) {
		memcpy(pkt + HDR_LEN, payload, len);
	}
	// Non-blocking. If the send buffer is full the packet is dropped, which
	// the stream layer already tolerates.
	sceNetAdhocPdpSend(pdp, (unsigned char *) dest, ADHOC_PORT, pkt,
	                   HDR_LEN + len, 0, 1);
	last_send_ms = Timer_GetMS();
}

// Sends the unacknowledged part of the stream (possibly empty: then it is
// just an acknowledgement / keepalive) to the peer.
static void SendData(void)
{
	unsigned int n = tx_end - tx_acked;
	unsigned char chunk[MAX_PAYLOAD];
	unsigned int i;

	if (n > MAX_PAYLOAD) {
		n = MAX_PAYLOAD;
	}
	for (i = 0; i < n; ++i) {
		chunk[i] = tx_buf[(tx_acked + i) & (TX_SIZE - 1)];
	}
	SendPacket(peer_mac, PKT_DATA, tx_acked, chunk, n);
	tx_new = false;
	ack_owed = false;
}

static void HandlePacket(const unsigned char *from, const unsigned char *pkt,
                         int len)
{
	int type, plen;
	unsigned int off, ack, skip, room, n, i;

	if (len < HDR_LEN || pkt[0] != 'S' || pkt[1] != 'W') {
		return;
	}
	type = pkt[2];
	plen = pkt[12] | (pkt[13] << 8);
	if (HDR_LEN + plen > len) {
		return;
	}

	if (type == PKT_HELLO) {
		// Only a host answers, and only to one peer.
		if (am_host && (!have_peer
		             || memcmp(from, peer_mac, 6) == 0)) {
			memcpy(peer_mac, from, 6);
			have_peer = true;
			last_recv_ms = Timer_GetMS();
			SendPacket(peer_mac, PKT_HOST, 0, NULL, 0);
		}
		return;
	}
	if (type == PKT_HOST) {
		if (!am_host && !have_peer) {
			memcpy(peer_mac, from, 6);
			have_peer = true;
			last_recv_ms = Timer_GetMS();
		}
		return;
	}
	if (type != PKT_DATA || !have_peer || memcmp(from, peer_mac, 6) != 0) {
		return;
	}

	last_recv_ms = Timer_GetMS();
	off = Get32(pkt + 4);
	ack = Get32(pkt + 8);

	// The peer's acknowledgement of our stream.
	if (ack > tx_acked && ack <= tx_end) {
		tx_acked = ack;
	}

	// Their data: accept only the part that continues our stream exactly.
	if (plen > 0) {
		if (off <= rx_count && off + plen > rx_count) {
			skip = rx_count - off;
			room = RX_SIZE - (rx_count - rx_read);
			n = plen - skip;
			if (n > room) {
				n = room;
			}
			for (i = 0; i < n; ++i) {
				rx_buf[(rx_count + i) & (RX_SIZE - 1)]
				    = pkt[HDR_LEN + skip + i];
			}
			rx_count += n;
		}
		ack_owed = true;  // also re-acks duplicates, which repairs lost acks
	}
}

// Reads everything waiting on the socket.
static void PollSocket(void)
{
	unsigned char buf[HDR_LEN + MAX_PAYLOAD + 64];
	unsigned char from[6];
	unsigned short port;
	int i, len, rc;

	if (pdp < 0) {
		return;
	}
	for (i = 0; i < 16; ++i) {
		len = sizeof(buf);
		rc = sceNetAdhocPdpRecv(pdp, from, &port, buf, &len, 0, 1);
		if (rc < 0) {
			break;  // nothing waiting (WOULD_BLOCK) or a transient error
		}
		HandlePacket(from, buf, len);
	}
}

// Called from every read: receive, then send if something is due.
static void Pump(void)
{
	int now = Timer_GetMS();
	bool unacked;

	if (pdp < 0 || !have_peer || failed) {
		return;
	}

	// At most one socket poll per millisecond; the game's loops call
	// commin() in a tight spin while they wait.
	if (now != last_poll_ms) {
		last_poll_ms = now;
		PollSocket();
	}

	if (now - last_recv_ms > PEER_TIMEOUT_MS) {
		Fail("connection lost: the other PSP stopped answering", 0);
		return;
	}

	unacked = tx_end != tx_acked;
	if ((unacked && (tx_new || now - last_send_ms >= RESEND_MS))
	 || (ack_owed && now - last_send_ms >= ACK_MS)
	 || now - last_send_ms >= KEEPALIVE_MS) {
		SendData();
	}
}

// ---------------------------------------------------------------------------
// The tcpcomm.h API

void commlisten(void)
{
	am_host = true;
	if (!StartRadio()) {
		return;
	}

	for (;;) {
		if (AbortRequested()) {
			Fail("cancelled", 0);
			return;
		}
		PollSocket();
		if (have_peer) {
			break;
		}
		sceKernelDelayThread(20 * 1000);
	}

	// Answer again right away; the joiner may have missed the first reply.
	SendPacket(peer_mac, PKT_HOST, 0, NULL, 0);
	last_recv_ms = Timer_GetMS();
	last_send_ms = Timer_GetMS();
	fprintf(stderr, "adhoc: joiner %02X:%02X:%02X:%02X:%02X:%02X\n",
	        peer_mac[0], peer_mac[1], peer_mac[2], peer_mac[3],
	        peer_mac[4], peer_mac[5]);
}

// The host argument is ignored: ad hoc games find each other by group.
void commconnect(char *host)
{
	int last_hello = 0;
	bool sent_hello = false;

	am_host = false;
	if (!StartRadio()) {
		return;
	}

	for (;;) {
		int now = Timer_GetMS();

		if (AbortRequested()) {
			Fail("cancelled", 0);
			return;
		}
		PollSocket();
		if (have_peer) {
			break;
		}
		if (!sent_hello || now - last_hello >= HELLO_MS) {
			SendPacket(bcast_mac, PKT_HELLO, 0, NULL, 0);
			last_hello = now;
			sent_hello = true;
		}
		sceKernelDelayThread(20 * 1000);
	}

	last_recv_ms = Timer_GetMS();
	last_send_ms = Timer_GetMS();
	fprintf(stderr, "adhoc: host %02X:%02X:%02X:%02X:%02X:%02X\n",
	        peer_mac[0], peer_mac[1], peer_mac[2], peer_mac[3],
	        peer_mac[4], peer_mac[5]);
}

// read a byte from the stream, -1 if none is waiting
int commin(void)
{
	Pump();

	if (failed) {
		ErrorExit("%s", error_msg);
		return -1;
	}
	if (rx_read == rx_count) {
		return -1;
	}
	return rx_buf[rx_read++ & (RX_SIZE - 1)];
}

// write a byte to the stream; it goes out with the next packet
void commout(unsigned char c)
{
	if (!have_peer || failed) {
		return;
	}
	if (tx_end - tx_acked >= TX_SIZE) {
		Fail("connection lost: send buffer full", 0);
		return;
	}
	tx_buf[tx_end & (TX_SIZE - 1)] = c;
	++tx_end;
	tx_new = true;
}

bool isNetworkGame(void)
{
	return have_peer && !failed;
}
