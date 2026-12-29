/* -----------------------------------------------------------------------
 * GGPO.net (http://ggpo.net)  -  Copyright 2009 GroundStorm Studios, LLC.
 * Portions Copyright 2026 The Hollycast Authors
 *
 * Use of this software is governed by the MIT license that can be found
 * in the LICENSE file.
 */

#include "ggpo_types.h"
#include "udp.h"

SOCKET
CreateSocket(uint16 bind_port, int retries)
{
   SOCKET s;
   sockaddr_in sin;
   uint16 port;
   int optval = 1;

   s = socket(AF_INET, SOCK_DGRAM, 0);
   setsockopt(s, SOL_SOCKET, SO_REUSEADDR, (const char *)&optval, sizeof optval);
   optval = 0;
   setsockopt(s, SOL_SOCKET, SO_LINGER, (const char *)&optval, sizeof optval);

   // non-blocking...
#ifndef _WIN32
	fcntl(s, F_SETFL, O_NONBLOCK);
#else
	u_long iMode = 1;
	ioctlsocket(s, FIONBIO, &iMode);
#endif

   sin.sin_family = AF_INET;
   sin.sin_addr.s_addr = htonl(INADDR_ANY);
   for (port = bind_port; port <= bind_port + retries; port++) {
      sin.sin_port = htons(port);
      if (bind(s, (sockaddr *)&sin, sizeof sin) == 0) {
         Log("Udp bound to port: %d.", port);
         return s;
      }
   }
   closesocket(s);
   return INVALID_SOCKET;
}

Udp::Udp() :
   _socket(INVALID_SOCKET),
   _callbacks(NULL)
{
}

Udp::~Udp(void)
{
   if (_socket != INVALID_SOCKET) {
      closesocket(_socket);
      _socket = INVALID_SOCKET;
   }
}

void
Udp::Init(uint16 port, Poll *poll, Callbacks *callbacks, uintptr_t *bound_socket,
          const GGPODatagramTransport *transport)
{
   _callbacks = callbacks;
   poll->RegisterLoop(this);

   if (transport != nullptr) {
      _transport = *transport;
      return;
   }

   Log("binding udp socket to port %d.", port);
   if (bound_socket == nullptr) {
      _socket = CreateSocket(port, 0);
   } else {
      _socket = static_cast<SOCKET>(*bound_socket);
      *bound_socket = static_cast<uintptr_t>(INVALID_SOCKET);
   }
   if (_socket == INVALID_SOCKET)
	   throw GGPOException("Socket creation or bind failed", GGPO_ERRORCODE_NETWORK_ERROR);
}

void
Udp::SendTo(char *buffer, int len, int flags, struct sockaddr *dst, int destlen)
{
   if (_transport.send != nullptr) {
      _transport.send(_transport.context, buffer, len);
      return;
   }

   int res = sendto(_socket, buffer, len, flags, dst, destlen);
   if (res == SOCKET_ERROR) {
      const int error = WSAGetLastError();
      // Keep the bound socket through temporary failures. The protocol will
      // retransmit pending inputs and send fresh keepalives as needed.
#ifdef _WIN32
      if (error == WSAEWOULDBLOCK || error == WSAEINTR || error == WSAENOBUFS ||
          error == WSAEADDRNOTAVAIL || error == WSAENETDOWN || error == WSAENETUNREACH ||
          error == WSAEHOSTDOWN || error == WSAEHOSTUNREACH || error == WSAENETRESET ||
          error == WSAECONNRESET || error == WSAECONNREFUSED)
#else
      if (error == EAGAIN || error == EWOULDBLOCK || error == EINTR || error == ENOBUFS ||
          error == EADDRNOTAVAIL || error == ENODEV || error == ENETDOWN || error == ENETUNREACH ||
          error == EHOSTDOWN || error == EHOSTUNREACH || error == ENETRESET ||
          error == ECONNRESET || error == ECONNREFUSED)
#endif
         return;

      Log("Unexpected UDP sendto error %d.", error);
      ASSERT(false && "Unexpected UDP sendto error");
      return;
   }
   struct sockaddr_in *to = (struct sockaddr_in *)dst;
   char dst_ip[1024];
   Log("sent packet length %d to %s:%d (ret:%d).", len, inet_ntop(AF_INET, (void *)&to->sin_addr, dst_ip, ARRAY_SIZE(dst_ip)), ntohs(to->sin_port), res);
}

bool
Udp::OnLoopPoll(void *cookie)
{
   uint8          recv_buf[MAX_UDP_PACKET_SIZE];
   sockaddr_in    recv_addr;
   socklen_t      recv_addr_len;

   if (_transport.receive != nullptr) {
      // Give other GGPO poll handlers a turn even when the channel stays busy.
      constexpr int max_packets_per_poll = 64;
      sockaddr_in peer{};
      peer.sin_family = AF_INET;
      peer.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
      peer.sin_port = htons(GGPO_DATAGRAM_PEER_PORT);
      for (int i = 0; i < max_packets_per_poll; i++) {
         UdpMsg msg(UdpMsg::Invalid);
         const int len = _transport.receive(_transport.context, &msg, MAX_UDP_PACKET_SIZE);
         if (len <= 0)
            break;
         if (len >= static_cast<int>(sizeof(msg.hdr)) && len <= static_cast<int>(MAX_UDP_PACKET_SIZE))
            _callbacks->OnMsg(peer, &msg, len);
      }
      return true;
   }

   for (;;) {
      recv_addr_len = sizeof(recv_addr);
      int len = recvfrom(_socket, (char *)recv_buf, MAX_UDP_PACKET_SIZE, 0, (struct sockaddr *)&recv_addr, &recv_addr_len);

      // TODO: handle len == 0... indicates a disconnect.

      if (len == -1) {
         int error = WSAGetLastError();
         if (error != WSAEWOULDBLOCK) {
            Log("recvfrom WSAGetLastError returned %d (%x).", error, error);
         }
         break;
      } else if (len > 0) {
         char src_ip[1024];
         Log("recvfrom returned (len:%d  from:%s:%d).", len, inet_ntop(AF_INET, (void*)&recv_addr.sin_addr, src_ip, ARRAY_SIZE(src_ip)), ntohs(recv_addr.sin_port) );
         UdpMsg *msg = (UdpMsg *)recv_buf;
         _callbacks->OnMsg(recv_addr, msg, len);
      } 
   }
   return true;
}
