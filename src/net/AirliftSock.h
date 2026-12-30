#pragma once

// TCP client sockets over Adafruit Fruit Jam's ESP32-C6 (nina-fw / AirLift).
// Mirrors WifiSock's contract one-to-one so ZiFiSock dispatches here whenever
// BOARD_IS(FRUIT_JAM) && Config::zifi_transport == 2.
//
// Phase 1: TCP client sockets (HTTP, HTTPS via RP2350 TlsSock, Online Catalog,
// FTP client, SSH, SFTP). TCP server (Ftpd) is Phase 2.
//
// Compiled out entirely when PICOSPECCY_AIRLIFT is 0.

#if PICOSPECCY_AIRLIFT

#include <stdint.h>
#include <stddef.h>

namespace AirliftSock {

bool begin(bool mux);
bool ready();
int  sock_open(const char* host, uint16_t port, bool tls, uint32_t timeout_ms);
int  sock_send(int id, const uint8_t* buf, size_t len, uint32_t timeout_ms);
int  sock_recv(int id, uint8_t* buf, size_t maxlen, uint32_t timeout_ms);
bool sock_recv_line(int id, char* buf, size_t maxlen, uint32_t timeout_ms);
void sock_close(int id);
bool sock_closed(int id);
bool isClosed(int id);
void end();

// Phase 2 stubs (Ftpd TCP server)
bool server_listen(uint16_t port);
int  server_accept(uint32_t timeout_ms);
void server_stop();

}  // namespace AirliftSock

#endif  // PICOSPECCY_AIRLIFT
