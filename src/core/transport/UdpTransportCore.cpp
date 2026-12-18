#include "core/transport/UdpTransportCore.h"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#pragma comment(lib, "ws2_32.lib")
#endif

#include <cstring>
#include <vector>

#include "core/protocol/MessageCodec.h"

namespace svc::core::transport {

namespace {

constexpr std::size_t kHeaderSize = 1 + 16; // [kind:1][playerId:16]
constexpr uint8_t     kAuthMagic[4] = {'S', 'V', 'C', '!'};

#ifdef _WIN32
void ensureWinsockInitialized() {
    static bool const init = [] {
        WSADATA wsa{};
        WSAStartup(MAKEWORD(2, 2), &wsa);
        return true;
    }();
    (void)init;
}
#endif

} // namespace

UdpTransportCore::UdpTransportCore() {
#ifdef _WIN32
    ensureWinsockInitialized();
#endif
}

UdpTransportCore::~UdpTransportCore() { stop(); }

bool UdpTransportCore::startServer(
    uint16_t       bindPort,
    AudioCallback  onAudio,
    AuthCallback   onClientAuthed,
    SecretResolver secretResolver
) {
#ifdef _WIN32
    stop();
    SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s == INVALID_SOCKET) return false;

    DWORD timeoutMs = 100;
    if (setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<char const*>(&timeoutMs), sizeof(timeoutMs)) != 0) {
        closesocket(s);
        return false;
    }

    sockaddr_in addr{};
    addr.sin_family      = AF_INET;
    addr.sin_addr.s_addr = INADDR_ANY;
    addr.sin_port        = htons(bindPort);

    if (bind(s, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == SOCKET_ERROR) {
        closesocket(s);
        return false;
    }

    sockaddr_in actual{};
    int         actualLen = sizeof(actual);
    if (getsockname(s, reinterpret_cast<sockaddr*>(&actual), &actualLen) == 0) {
        boundPort_.store(ntohs(actual.sin_port));
    } else {
        boundPort_.store(bindPort);
    }

    sock_           = static_cast<std::uintptr_t>(s);
    onAudio_        = std::move(onAudio);
    onAuth_         = std::move(onClientAuthed);
    secretResolver_ = std::move(secretResolver);
    isServer_.store(true);
    running_.store(true);

    recvThread_ = std::thread([this] { receiveLoop(); });
    return true;
#else
    (void)bindPort;
    (void)onAudio;
    (void)onClientAuthed;
    (void)secretResolver;
    return false;
#endif
}

bool UdpTransportCore::startClient(
    std::string const&     serverHost,
    uint16_t               serverPort,
    PlayerId const&        localPlayerId,
    crypto::Aes128Gcm::Key secret,
    AudioCallback          onAudio,
    AuthCallback           onAuthed
) {
#ifdef _WIN32
    stop();

    addrinfo hints{};
    hints.ai_family   = AF_INET;
    hints.ai_socktype = SOCK_DGRAM;
    addrinfo* res     = nullptr;
    std::string host  = serverHost.empty() ? "127.0.0.1" : serverHost;
    std::string port  = std::to_string(serverPort);
    if (getaddrinfo(host.c_str(), port.c_str(), &hints, &res) != 0 || !res) {
        return false;
    }

    auto const* sin = reinterpret_cast<sockaddr_in const*>(res->ai_addr);
    remoteIpNet_    = sin->sin_addr.s_addr;
    remotePortNet_  = sin->sin_port;
    freeaddrinfo(res);

    SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s == INVALID_SOCKET) return false;

    DWORD timeoutMs = 100;
    if (setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<char const*>(&timeoutMs), sizeof(timeoutMs)) != 0) {
        closesocket(s);
        return false;
    }

    sockaddr_in local{};
    local.sin_family      = AF_INET;
    local.sin_addr.s_addr = INADDR_ANY;
    local.sin_port        = 0;
    if (bind(s, reinterpret_cast<sockaddr*>(&local), sizeof(local)) == SOCKET_ERROR) {
        closesocket(s);
        return false;
    }

    sockaddr_in actual{};
    int         actualLen = sizeof(actual);
    if (getsockname(s, reinterpret_cast<sockaddr*>(&actual), &actualLen) == 0) {
        boundPort_.store(ntohs(actual.sin_port));
    }

    sock_          = static_cast<std::uintptr_t>(s);
    localPlayerId_ = localPlayerId;
    clientSecret_  = secret;
    onAudio_       = std::move(onAudio);
    onAuth_        = std::move(onAuthed);
    isServer_.store(false);
    clientAuthed_.store(false);
    running_.store(true);

    {
        std::lock_guard lock(qualityMutex_);
        quality_ = {};
    }
    outstanding_ = false;
    sendClientAuth();
    recvThread_ = std::thread([this] { receiveLoop(); });
    return true;
#else
    (void)serverHost;
    (void)serverPort;
    (void)localPlayerId;
    (void)secret;
    (void)onAudio;
    (void)onAuthed;
    return false;
#endif
}

void UdpTransportCore::stop() {
    running_.store(false);
    // The socket has a bounded receive timeout. Finish callbacks before closing it.
    if (recvThread_.joinable()) recvThread_.join();
    boundPort_.store(0);
    clientAuthed_.store(false);
#ifdef _WIN32
    if (sock_ != static_cast<std::uintptr_t>(INVALID_SOCKET)) {
        closesocket(static_cast<SOCKET>(sock_));
        sock_ = static_cast<std::uintptr_t>(INVALID_SOCKET);
    }
#endif
    std::lock_guard lock(peersMutex_);
    peers_.clear();
}

void UdpTransportCore::registerClientSecret(PlayerId const& playerId, crypto::Aes128Gcm::Key const& secret) {
    std::lock_guard lock(peersMutex_);
    auto&           p = peers_[playerId];
    p.secret          = secret;
    p.hasAddr         = false;
}

void UdpTransportCore::removeClient(PlayerId const& playerId) {
    std::lock_guard lock(peersMutex_);
    peers_.erase(playerId);
}

bool UdpTransportCore::isPeerAuthenticated(PlayerId const& playerId) const {
    std::lock_guard lock(peersMutex_);
    auto            it = peers_.find(playerId);
    return it != peers_.end() && it->second.hasAddr
        && std::chrono::steady_clock::now() - it->second.lastSeen < std::chrono::seconds(6);
}

bool UdpTransportCore::sendClientAuth() {
    if (outstanding_) {
        std::lock_guard lock(qualityMutex_);
        quality_.record(-1);
    }
    outstanding_ = true;
    probeSent_ = std::chrono::steady_clock::now();
    if (!running_.load() || isServer_.load()) return false;

    std::vector<uint8_t> plain(sizeof(kAuthMagic) + localPlayerId_.size());
    std::memcpy(plain.data(), kAuthMagic, sizeof(kAuthMagic));
    std::memcpy(plain.data() + sizeof(kAuthMagic), localPlayerId_.data(), localPlayerId_.size());

    auto sealed = crypto::Aes128Gcm::encrypt(clientSecret_, localPlayerId_, plain);
    if (!sealed) return false;

    std::vector<uint8_t> dgram(kHeaderSize + sealed->size());
    dgram[0] = static_cast<uint8_t>(DatagramKind::Auth);
    std::memcpy(dgram.data() + 1, localPlayerId_.data(), 16);
    std::memcpy(dgram.data() + kHeaderSize, sealed->data(), sealed->size());

    return sendRawTo(dgram.data(), dgram.size(), remoteIpNet_, remotePortNet_);
}

bool UdpTransportCore::sendAudio(PlayerId const& targetPeerId, protocol::VoiceMessage const& message) {
    if (!running_.load()) return false;

    auto encoded = protocol::MessageCodec::encode(message);
    if (encoded.empty()) return false;

    if (!isServer_.load()) {
        if (!clientAuthed_.load()) return false;
        auto sealed = crypto::Aes128Gcm::encrypt(clientSecret_, localPlayerId_, encoded);
        if (!sealed) return false;

        std::vector<uint8_t> dgram(kHeaderSize + sealed->size());
        dgram[0] = static_cast<uint8_t>(DatagramKind::Audio);
        std::memcpy(dgram.data() + 1, localPlayerId_.data(), 16);
        std::memcpy(dgram.data() + kHeaderSize, sealed->data(), sealed->size());
        return sendRawTo(dgram.data(), dgram.size(), remoteIpNet_, remotePortNet_);
    }

    return sendServerFrame(targetPeerId, encoded);
}

void UdpTransportCore::sendAudioBatch(std::span<PlayerId const> recipients, protocol::VoiceMessage const& message) {
    if (!running_.load() || !isServer_.load() || recipients.empty()) return;
    auto encoded = protocol::MessageCodec::encode(message);
    if (encoded.empty()) return;
    for (auto const& id : recipients) sendServerFrame(id, encoded);
}

bool UdpTransportCore::sendServerFrame(PlayerId const& targetPeerId, std::span<uint8_t const> encoded) {
    PeerEndpoint ep;
    {
        std::lock_guard lock(peersMutex_);
        auto            it = peers_.find(targetPeerId);
        if (it == peers_.end() || !it->second.hasAddr) return false;
        ep = it->second;
    }

    auto sealed = crypto::Aes128Gcm::encrypt(ep.secret, targetPeerId, encoded);
    if (!sealed) return false;

    std::vector<uint8_t> dgram(kHeaderSize + sealed->size());
    dgram[0] = static_cast<uint8_t>(DatagramKind::Audio);
    std::memcpy(dgram.data() + 1, targetPeerId.data(), 16);
    std::memcpy(dgram.data() + kHeaderSize, sealed->data(), sealed->size());
    return sendRawTo(dgram.data(), dgram.size(), ep.ipv4Net, ep.portNet);
}

bool UdpTransportCore::sendRawTo(uint8_t const* data, std::size_t len, uint32_t dstIpNet, uint16_t dstPortNet) {
#ifdef _WIN32
    if (sock_ == static_cast<std::uintptr_t>(INVALID_SOCKET)) return false;
    sockaddr_in dst{};
    dst.sin_family      = AF_INET;
    dst.sin_addr.s_addr = dstIpNet;
    dst.sin_port        = dstPortNet;
    int const sent      = sendto(
        static_cast<SOCKET>(sock_),
        reinterpret_cast<char const*>(data),
        static_cast<int>(len),
        0,
        reinterpret_cast<sockaddr const*>(&dst),
        sizeof(dst)
    );
    return sent == static_cast<int>(len);
#else
    (void)data;
    (void)len;
    (void)dstIpNet;
    (void)dstPortNet;
    return false;
#endif
}

void UdpTransportCore::receiveLoop() {
#ifdef _WIN32
    using namespace std::chrono;
    auto nextProbe = steady_clock::now() + seconds(2);
    std::vector<uint8_t> buf(2048);
    while (running_.load()) {
        if (!isServer_.load()) {
            auto const now = steady_clock::now();
            if (clientAuthed_.load() && now - lastAck_ >= seconds(6)) clientAuthed_.store(false);
            if (now >= nextProbe) {
                sendClientAuth();
                nextProbe = now + seconds(2);
            }
        }
        sockaddr_in src{};
        int         srcLen = sizeof(src);
        int const   n      = recvfrom(
            static_cast<SOCKET>(sock_),
            reinterpret_cast<char*>(buf.data()),
            static_cast<int>(buf.size()),
            0,
            reinterpret_cast<sockaddr*>(&src),
            &srcLen
        );
        if (n <= 0) continue;
        handleDatagram(buf.data(), static_cast<std::size_t>(n), src.sin_addr.s_addr, src.sin_port);
    }
#endif
}

void UdpTransportCore::handleDatagram(uint8_t const* data, std::size_t len, uint32_t srcIpNet, uint16_t srcPortNet) {
    if (len <= kHeaderSize) return;
    auto const kind = static_cast<DatagramKind>(data[0]);
    PlayerId   peerId{};
    std::memcpy(peerId.data(), data + 1, 16);
    std::span<uint8_t const> sealed(data + kHeaderSize, len - kHeaderSize);

    if (isServer_.load()) {
        crypto::Aes128Gcm::Key secret{};
        bool                   found = false;
        {
            std::lock_guard lock(peersMutex_);
            if (auto it = peers_.find(peerId); it != peers_.end()) {
                secret = it->second.secret;
                found  = true;
            }
        }
        if (!found && secretResolver_) {
            if (auto derived = secretResolver_(peerId)) {
                secret = *derived;
                found  = true;
                std::lock_guard lock(peersMutex_);
                peers_[peerId].secret = secret;
            }
        }
        if (!found) return;

        auto plain = crypto::Aes128Gcm::decrypt(secret, peerId, sealed);
        if (!plain) return; // Auth tag failed -> silently drop tampered packet

        if (kind == DatagramKind::Auth) {
            if (plain->size() != sizeof(kAuthMagic) + 16
                || std::memcmp(plain->data(), kAuthMagic, sizeof(kAuthMagic)) != 0
                || std::memcmp(plain->data() + sizeof(kAuthMagic), peerId.data(), 16) != 0) {
                return;
            }
            bool initial = false;
            {
                std::lock_guard lock(peersMutex_);
                auto            it = peers_.find(peerId);
                if (it == peers_.end()) return;
                initial = !it->second.hasAddr;
                it->second.lastSeen = std::chrono::steady_clock::now();
                it->second.ipv4Net = srcIpNet;
                it->second.portNet = srcPortNet;
                it->second.hasAddr = true;
            }
            // Send encrypted AuthAck back
            auto ackSealed = crypto::Aes128Gcm::encrypt(secret, peerId, *plain);
            if (ackSealed) {
                std::vector<uint8_t> dgram(kHeaderSize + ackSealed->size());
                dgram[0] = static_cast<uint8_t>(DatagramKind::AuthAck);
                std::memcpy(dgram.data() + 1, peerId.data(), 16);
                std::memcpy(dgram.data() + kHeaderSize, ackSealed->data(), ackSealed->size());
                sendRawTo(dgram.data(), dgram.size(), srcIpNet, srcPortNet);
            }
            if (initial && onAuth_) onAuth_(peerId);
            return;
        }

        if (kind == DatagramKind::Audio) {
            {
                // Keep endpoint fresh on NAT rebinding once authenticated
                std::lock_guard lock(peersMutex_);
                auto            it = peers_.find(peerId);
                if (it == peers_.end() || !it->second.hasAddr) return;
                it->second.lastSeen = std::chrono::steady_clock::now();
                it->second.ipv4Net = srcIpNet;
                it->second.portNet = srcPortNet;
            }
            auto msg = protocol::MessageCodec::decode(*plain);
            if (msg && onAudio_) onAudio_(peerId, *msg);
        }
    } else {
        if (peerId != localPlayerId_) return;
        auto plain = crypto::Aes128Gcm::decrypt(clientSecret_, localPlayerId_, sealed);
        if (!plain) return;

        if (kind == DatagramKind::AuthAck) {
            lastAck_ = std::chrono::steady_clock::now();
            if (outstanding_) {
                outstanding_ = false;
                auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(lastAck_-probeSent_).count();
                std::lock_guard lock(qualityMutex_);
                quality_.record(static_cast<int>(ms));
            }
            if (!clientAuthed_.exchange(true) && onAuth_) onAuth_(localPlayerId_);
            return;
        }

        if (kind == DatagramKind::Audio) {
            auto msg = protocol::MessageCodec::decode(*plain);
            if (msg && onAudio_) onAudio_(kNullUuid, *msg);
        }
    }
}

} // namespace svc::core::transport
