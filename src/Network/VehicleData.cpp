/*
 Copyright (C) 2024 BeamMP Ltd., BeamMP team and contributors.
 Licensed under AGPL-3.0 (or later), see <https://www.gnu.org/licenses/>.
 SPDX-License-Identifier: AGPL-3.0-or-later
*/

#include "Network/network.hpp"
#include "Zlib/Compressor.h"
#include <stdexcept>

#if defined(_WIN32)
#include <ws2tcpip.h>
#include <winsock2.h>
#elif defined(__linux__) || defined(__APPLE__)
#include "linuxfixes.h"
#include <arpa/inet.h>
#include <cstring>
#include <fcntl.h>
#include <netdb.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>
#endif

#include "Logger.h"
#include <array>
#include <string>
#include <thread>
#include <chrono>

SOCKET UDPSock = -1;
sockaddr_in* ToServer = nullptr;

void UDPSend(std::string Data) {
    if (ClientID == -1 || UDPSock == -1) {
        if (ClientID == -1)
            warn("UDPSend: ClientID is -1, cannot send");
        if (UDPSock == -1)
            warn("UDPSend: UDPSock is -1, cannot send");
        return;
    }
    if (Data.length() > 400) {
        auto res = Comp(std::span<char>(Data.data(), Data.size()));
        Data = "ABG:" + std::string(res.data(), res.size());
    }
    std::string Packet = char(ClientID + 1) + std::string(":") + Data;
    int sendOk = sendto(UDPSock, Packet.c_str(), int(Packet.size()), 0, (sockaddr*)ToServer, sizeof(*ToServer));
    if (sendOk == SOCKET_ERROR) {
        int err = WSAGetLastError();
        error("UDPSend failed: error=" + std::to_string(err) + ", packet size=" + std::to_string(Packet.size()) + ", ClientID=" + std::to_string(ClientID));
    } else {
        static int sendCount = 0;
        sendCount++;
        if (sendCount <= 5 || sendCount % 20 == 0) {
            info("UDPSend: Sent " + std::to_string(sendOk) + " bytes (total sent: " + std::to_string(sendCount) + "), data preview='" + Data.substr(0, std::min(size_t(10), Data.length())) + "'");
        }
    }
}

void SendLarge(std::string Data) {
    if (Data.length() > 400) {
        auto res = Comp(std::span<char>(Data.data(), Data.size()));
        Data = "ABG:" + std::string(res.data(), res.size());
    }
    TCPSend(Data, TCPSock);
}

void UDPParser(std::string_view Packet) {
    if (Packet.empty()) {
        debug("UDPParser: Empty packet received");
        return;
    }
    
    // Server sends UDP packets WITHOUT ClientID prefix (raw data)
    // Client sends UDP packets WITH ClientID+1: prefix
    // So we can use the packet directly from server
    
    // Debug first character to see what messages we're getting
    if (Packet.length() > 0) {
        char firstChar = Packet[0];
        if (firstChar == 'p' || firstChar == 'M' || firstChar == 'U' || firstChar == 'S') {
            info("UDPParser: Received message type '" + std::string(1, firstChar) + "', length=" + std::to_string(Packet.length()));
        }
    }
    
    if (Packet.substr(0, 4) == "ABG:") {
        auto substr = Packet.substr(4);
        try {
            auto res = DeComp(std::span<const char>(substr.data(), substr.size()));
            std::string DeCompPacket = std::string(res.data(), res.size());
            debug("UDPParser: Decompressed packet, new length=" + std::to_string(DeCompPacket.length()));
            ServerParser(DeCompPacket);
        } catch (const std::runtime_error& err) {
            error("Error in decompression of UDP, ignoring: " + std::string(err.what()));
        }
    } else {
        ServerParser(Packet);
    }
}
void UDPRcv() {
    sockaddr_in FromServer {};
#if defined(_WIN32)
    int clientLength = sizeof(FromServer);
#elif defined(__linux__) || defined(__APPLE__)
    socklen_t clientLength = sizeof(FromServer);
#endif
    ZeroMemory(&FromServer, clientLength);
    static thread_local std::array<char, 10240> Ret {};
    static int receiveCount = 0;
    if (UDPSock == -1) {
        warn("UDPRcv: UDPSock is -1, cannot receive");
        return;
    }
    int32_t Rcv = recvfrom(UDPSock, Ret.data(), Ret.size() - 1, 0, (sockaddr*)&FromServer, &clientLength);
    if (Rcv == SOCKET_ERROR) {
        int err = WSAGetLastError();
        // EAGAIN/EWOULDBLOCK means no data available (normal for non-blocking sockets)
        // On Windows, WSAEWOULDBLOCK is 10035
#if defined(_WIN32)
        if (err != WSAEWOULDBLOCK && err != WSAEINPROGRESS) {
#else
        if (err != EAGAIN && err != EWOULDBLOCK) {
#endif
            if (receiveCount == 0 || receiveCount % 100 == 0) {
                warn("UDPRcv: recvfrom failed with error: " + std::to_string(err) + " (errno=" + std::to_string(errno) + ")");
            }
        }
        return;
    }
    if (Rcv > 0) {
        Ret[Rcv] = 0;
        receiveCount++;
        if (receiveCount <= 5 || receiveCount % 20 == 0) {
            info("UDPRcv: Received " + std::to_string(Rcv) + " bytes (total received: " + std::to_string(receiveCount) + ")");
        }
        UDPParser(std::string_view(Ret.data(), Rcv));
    }
}
void UDPClientMain(const std::string& IP, int Port) {
#ifdef _WIN32
    WSADATA data;
    if (WSAStartup(514, &data)) {
        error("Can't start Winsock!");
        return;
    }
#endif

    delete ToServer;
    ToServer = new sockaddr_in;
    ToServer->sin_family = AF_INET;
    ToServer->sin_port = htons(Port);
    inet_pton(AF_INET, IP.c_str(), &ToServer->sin_addr);
    UDPSock = socket(AF_INET, SOCK_DGRAM, 0);
    if (UDPSock == -1) {
        error("UDPClientMain: Failed to create UDP socket, error: " + std::to_string(WSAGetLastError()));
        return;
    }
    
    // Set socket to non-blocking mode
#if defined(_WIN32)
    u_long mode = 1;
    if (ioctlsocket((SOCKET)UDPSock, FIONBIO, &mode) != 0) {
        error("UDPClientMain: Failed to set UDP socket to non-blocking, error: " + std::to_string(WSAGetLastError()));
        KillSocket(UDPSock);
        return;
    }
#else
    int flags = fcntl(UDPSock, F_GETFL, 0);
    if (flags == -1 || fcntl(UDPSock, F_SETFL, flags | O_NONBLOCK) == -1) {
        error("UDPClientMain: Failed to set UDP socket to non-blocking, error: " + std::to_string(errno));
        KillSocket(UDPSock);
        return;
    }
#endif
    
    info("UDPClientMain: Created UDP socket, ClientID=" + std::to_string(ClientID) + ", connecting to " + IP + ":" + std::to_string(Port));
    if (!magic.empty()) {
        info("UDPClientMain: Sending magic, size=" + std::to_string(magic.length()) + ", expected by server: 66 bytes (1+1+64)");
        std::string magicPacket = char(ClientID + 1) + std::string(":") + magic;
        info("UDPClientMain: Magic packet size=" + std::to_string(magicPacket.length()) + " bytes");
        UDPSend(magic);
    } else {
        warn("UDPClientMain: Magic is empty! Server won't be able to set UDP address.");
    }
    GameSend("P" + std::to_string(ClientID));
    TCPSend("H", TCPSock);
    info("UDPClientMain: Sending initial ping");
    UDPSend("p");
    info("Starting UDP receive loop");
    while (!Terminate) {
        UDPRcv();
        // Small sleep to prevent CPU spinning when no packets are available
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    debug("UDP receive loop done");
    KillSocket(UDPSock);
    WSACleanup();
}
