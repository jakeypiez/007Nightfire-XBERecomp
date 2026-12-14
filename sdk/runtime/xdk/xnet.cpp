// System link on host sockets (Winsock on Windows, BSD/POSIX sockets on macOS/POSIX).
// The game reaches the network only through the XNet winsock thunks, replaced here.
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <cerrno>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/ioctl.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
#include <chrono>
#include <thread>
#endif

#include <algorithm>
#include <array>
#include <random>

#include "app/app.h"
#include "xdk/hle.h"

using kernel::HostPtr;
using kernel::R32;
using kernel::W32;

namespace {

#ifndef _WIN32
using SOCKET = int;
constexpr SOCKET INVALID_SOCKET = -1;
using socklen_t_host = socklen_t;

constexpr int WSA_IO_PENDING = 997;
constexpr int WSA_IO_INCOMPLETE = 996;
constexpr int WSA_OPERATION_ABORTED = 995;
constexpr int WSAEINTR = 10004;
constexpr int WSAEACCES = 10013;
constexpr int WSAEFAULT = 10014;
constexpr int WSAEINVAL = 10022;
constexpr int WSAEMFILE = 10024;
constexpr int WSAEWOULDBLOCK = 10035;
constexpr int WSAEINPROGRESS = 10036;
constexpr int WSAEALREADY = 10037;
constexpr int WSAENOTSOCK = 10038;
constexpr int WSAEMSGSIZE = 10040;
constexpr int WSAEPROTONOSUPPORT = 10043;
constexpr int WSAESOCKTNOSUPPORT = 10044;
constexpr int WSAEOPNOTSUPP = 10045;
constexpr int WSAEAFNOSUPPORT = 10047;
constexpr int WSAEADDRINUSE = 10048;
constexpr int WSAEADDRNOTAVAIL = 10049;
constexpr int WSAENETDOWN = 10050;
constexpr int WSAENETUNREACH = 10051;
constexpr int WSAECONNABORTED = 10053;
constexpr int WSAECONNRESET = 10054;
constexpr int WSAENOBUFS = 10055;
constexpr int WSAEISCONN = 10056;
constexpr int WSAENOTCONN = 10057;
constexpr int WSAESHUTDOWN = 10058;
constexpr int WSAETIMEDOUT = 10060;
constexpr int WSAECONNREFUSED = 10061;
constexpr int WSAEHOSTUNREACH = 10065;
constexpr int WSAHOST_NOT_FOUND = 11001;

int ErrnoToWsa(int e) {
    switch (e) {
        case 0: return 0;
        case EINTR: return WSAEINTR;
        case EACCES: return WSAEACCES;
        case EFAULT: return WSAEFAULT;
        case EINVAL: return WSAEINVAL;
        case EMFILE: return WSAEMFILE;
        case EAGAIN:
#if EWOULDBLOCK != EAGAIN
        case EWOULDBLOCK:
#endif
        case EINPROGRESS: return WSAEWOULDBLOCK;
        case EALREADY: return WSAEALREADY;
        case ENOTSOCK:
        case EBADF: return WSAENOTSOCK;
        case EMSGSIZE: return WSAEMSGSIZE;
        case EPROTONOSUPPORT: return WSAEPROTONOSUPPORT;
        case ESOCKTNOSUPPORT: return WSAESOCKTNOSUPPORT;
        case EOPNOTSUPP: return WSAEOPNOTSUPP;
        case EAFNOSUPPORT: return WSAEAFNOSUPPORT;
        case EADDRINUSE: return WSAEADDRINUSE;
        case EADDRNOTAVAIL: return WSAEADDRNOTAVAIL;
        case ENETDOWN: return WSAENETDOWN;
        case ENETUNREACH: return WSAENETUNREACH;
        case ECONNABORTED: return WSAECONNABORTED;
        case ECONNRESET: return WSAECONNRESET;
        case ENOBUFS: return WSAENOBUFS;
        case EISCONN: return WSAEISCONN;
        case ENOTCONN: return WSAENOTCONN;
        case ESHUTDOWN: return WSAESHUTDOWN;
        case ETIMEDOUT: return WSAETIMEDOUT;
        case ECONNREFUSED: return WSAECONNREFUSED;
        case EHOSTUNREACH: return WSAEHOSTUNREACH;
        default: return WSAEINVAL;
    }
}

int CloseSock(SOCKET s) { return ::close(s); }
int LastWsaError() { return ErrnoToWsa(errno); }
void SleepMs(unsigned ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); }
#else
using socklen_t_host = int;
int CloseSock(SOCKET s) { return ::closesocket(s); }
int LastWsaError() { return WSAGetLastError(); }
void SleepMs(unsigned ms) { Sleep(ms); }
#endif

// XNADDR: ina, inaOnline, wPortOnline, abEnet[6], abOnline[20]
constexpr uint32_t kXnAddrSize = 0x24;
constexpr uint32_t kXnAddrEnet = 0x0A;
// WSAOVERLAPPED: Internal, InternalHigh, Offset, OffsetHigh, hEvent
constexpr uint32_t kOvlStatus = 0x00;
constexpr uint32_t kOvlBytes = 0x04;
constexpr uint32_t kOvlEvent = 0x10;
constexpr uint32_t kOvlPending = 0x103;
// XNDNS: iStatus, cina, aina[8]
constexpr uint32_t kXnDnsSize = 0x28;
// fd_set: fd_count, fd_array[64]
constexpr uint32_t kFdSetMax = 64;

constexpr uint32_t kSocketError = 0xFFFFFFFF;
constexpr uint32_t kLinkUp = 0x01 | 0x02 | 0x08;   // active, 100 Mbps, full duplex
constexpr uint32_t kXnAddrEthernet = 0x02 | 0x04;  // ethernet, static address
#ifdef _WIN32
constexpr DWORD kUdpConnReset = 0x9800000C;  // SIO_UDP_CONNRESET: off, or a send to a closed port fails the next recv
#endif
constexpr int kLoopbackInstances = 8;

struct Socket {
    SOCKET s = INVALID_SOCKET;
    bool udp = false;
    bool nonblocking = false;  // the guest's FIONBIO; the host socket is always nonblocking
    uint16_t port = 0;         // bound, network order
};

struct Span {
    uint32_t ptr, len;
};

// the byte count and flags pointers are only written when the call completes at once, as in Winsock:
// a title may pass its flags on the stack
struct PendingRecv {
    uint32_t sock, ovl, from, fromlen;
    std::vector<Span> spans;  // copied: the title's WSABUF array may live on its stack
};

std::mutex g_lock;
std::unordered_map<uint32_t, Socket> g_sockets;
uint32_t g_next_socket = 0x100;
std::vector<PendingRecv> g_pending;

std::once_flag g_init;
int g_instance = 0;
uint32_t g_local = 0;  // network order
std::array<uint8_t, 8> g_kid{};
std::unordered_map<uint32_t, std::array<uint8_t, kXnAddrSize>> g_peers;

thread_local uint32_t t_error = 0;

std::atomic<uint32_t> g_remote{0};  // the last public address a packet came from
std::mutex g_nat_lock;
std::unordered_map<uint64_t, uint16_t> g_nat;  // (peer address, our port) -> the port its packets come from
std::vector<uint32_t> g_public;                // public addresses packets came from, the latest last
constexpr size_t kMaxPublic = 8;

std::string Ip(uint32_t a) {
    char s[32];
    std::snprintf(s, sizeof(s), "%u.%u.%u.%u", a & 0xFF, (a >> 8) & 0xFF, (a >> 16) & 0xFF, a >> 24);
    return s;
}
std::string Addr(const sockaddr_in& a) { return Ip(a.sin_addr.s_addr) + ":" + std::to_string(ntohs(a.sin_port)); }

bool Private(uint32_t a) {
    uint8_t b0 = a & 0xFF, b1 = (a >> 8) & 0xFF;
    return b0 == 10 || b0 == 127 || (b0 == 172 && (b1 & 0xF0) == 16) || (b0 == 192 && b1 == 168) ||
           (b0 == 169 && b1 == 254);
}

uint64_t NatKey(uint32_t address, uint16_t port) { return uint64_t(address) << 16 | port; }

// the F10 join address, resolved when it changes; 0 for none
uint32_t JoinAddress() {
    static std::mutex m;
    static std::string last;
    static uint32_t address = 0;
    std::string text;
    {
        std::lock_guard<std::recursive_mutex> ui(app::UiLock());
        text = app::Get().join_ip;
    }
    size_t first = text.find_first_not_of(" \t");
    if (first == std::string::npos) text.clear();
    else {
        text.erase(0, first);
        text.erase(text.find_last_not_of(" \t") + 1);
    }
    std::lock_guard<std::mutex> lock(m);
    if (text == last) return address;
    last = text;
    address = 0;
    addrinfo hints{};
    hints.ai_family = AF_INET;
    addrinfo* res = nullptr;
    if (!text.empty() && getaddrinfo(text.c_str(), nullptr, &hints, &res) == 0) {
        address = reinterpret_cast<sockaddr_in*>(res->ai_addr)->sin_addr.s_addr;
        freeaddrinfo(res);
    }
    if (!text.empty()) LOGI("xnet: join %s -> %s", text.c_str(), address ? Ip(address).c_str() : "not found");
    return address;
}

uint32_t PrimaryAddress() {
    uint32_t addr = htonl(INADDR_LOOPBACK);
    SOCKET s = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    sockaddr_in to{};
#ifdef __APPLE__
    to.sin_len = sizeof(to);
#endif
    to.sin_family = AF_INET;
    to.sin_port = htons(53);
    to.sin_addr.s_addr = htonl(0x08080808);  // no packet is sent: connect only picks the route
    sockaddr_in me{};
    socklen_t_host len = sizeof(me);
    if (s != INVALID_SOCKET && ::connect(s, reinterpret_cast<sockaddr*>(&to), sizeof(to)) == 0 &&
        ::getsockname(s, reinterpret_cast<sockaddr*>(&me), &len) == 0 && me.sin_addr.s_addr)
        addr = me.sin_addr.s_addr;
    if (s != INVALID_SOCKET) CloseSock(s);
    return addr;
}

void Pump();

void Init() {
    std::call_once(g_init, [] {
#ifdef _WIN32
        WSADATA wsa;
        WSAStartup(MAKEWORD(2, 2), &wsa);
#endif
        g_instance = app::Instance();
        g_local = g_instance ? htonl(0x7F000000u | uint32_t(g_instance)) : PrimaryAddress();
        LOGI("xnet: %s address %s", g_instance ? "loopback instance" : "LAN", Ip(g_local).c_str());
        std::thread(Pump).detach();
    });
}

uint32_t Fail(int err) {
    t_error = uint32_t(err);
    return kSocketError;
}
int HostError() {
    int e = LastWsaError();
    return e == WSAECONNRESET ? WSAEWOULDBLOCK : e;  // a port unreachable reply from an earlier send
}

Socket Find(uint32_t sock) {
    std::lock_guard<std::mutex> lock(g_lock);
    auto it = g_sockets.find(sock);
    return it == g_sockets.end() ? Socket{} : it->second;
}

// Xbox / Windows sockaddr_in: uint16_t sin_family, uint16_t sin_port, uint32_t sin_addr, uint8_t sin_zero[8]
// On macOS BSD, sockaddr_in begins with uint8_t sin_len + uint8_t sin_family, so serialize explicitly.
sockaddr_in GuestAddr(uint32_t va) {
    sockaddr_in a{};
    const auto* p = static_cast<const uint8_t*>(HostPtr(va));
    uint16_t fam = 0;
    std::memcpy(&fam, p, 2);
#ifdef __APPLE__
    a.sin_len = sizeof(a);
#endif
    a.sin_family = (fam == 2) ? AF_INET : fam;
    std::memcpy(&a.sin_port, p + 2, 2);
    std::memcpy(&a.sin_addr.s_addr, p + 4, 4);
    return a;
}

void WriteGuestAddr(uint32_t va, const sockaddr_in& a) {
    uint8_t out[16] = {};
    uint16_t fam = uint16_t(a.sin_family);
    std::memcpy(out, &fam, 2);
    std::memcpy(out + 2, &a.sin_port, 2);
    std::memcpy(out + 4, &a.sin_addr.s_addr, 4);
    std::memcpy(HostPtr(va), out, 16);
}

void Signal(uint32_t event) {
    if (!event) return;
    if (auto o = kernel::FromHandle(event)) kernel::SetEvent(*o);
}

bool Wait(SOCKET s, bool write, int ms) {
    fd_set f;
    FD_ZERO(&f);
    FD_SET(s, &f);
    timeval tv{ms / 1000, (ms % 1000) * 1000};
#ifdef _WIN32
    int nfds = 0;
#else
    int nfds = int(s) + 1;
#endif
    return ::select(nfds, write ? nullptr : &f, write ? &f : nullptr, nullptr, &tv) > 0;
}

std::vector<Span> Spans(uint32_t bufs, uint32_t count) {
    std::vector<Span> v;
    for (uint32_t i = 0; i < count; i++) v.push_back({R32(bufs + 8 * i + 4), R32(bufs + 8 * i)});
    return v;
}

// one datagram into guest buffers: bytes, or -1 with err
int Recv(uint32_t sock, SOCKET s, const std::vector<Span>& spans, uint32_t from, uint32_t fromlen, int& err) {
    thread_local std::vector<uint8_t> buf(65536);
    sockaddr_in src{};
    socklen_t_host sl = sizeof(src);
    int n = int(::recvfrom(s, reinterpret_cast<char*>(buf.data()), int(buf.size()), 0, reinterpret_cast<sockaddr*>(&src), &sl));
    if (n < 0) {
        err = HostError();
        if (err != WSAEWOULDBLOCK) LOG_FIRST(20, "xnet: recv %X failed (%d)", sock, err);
        return -1;
    }
    int done = 0;
    for (const Span& sp : spans) {
        int c = std::min<int>(n - done, int(sp.len));
        if (c <= 0) break;
        std::memcpy(HostPtr(sp.ptr), buf.data() + done, size_t(c));
        done += c;
    }
    if (done < n) LOG_FIRST(10, "xnet: %d byte datagram cut to %d", n, done);
    uint32_t peer = src.sin_addr.s_addr;
    if (peer != g_local && !Private(peer)) {
        if (g_remote.exchange(peer) != peer) LOGI("xnet: peer %s", Addr(src).c_str());
        auto it = g_sockets.find(sock);
        std::lock_guard<std::mutex> lock(g_nat_lock);
        if (it != g_sockets.end() && it->second.port) g_nat[NatKey(peer, it->second.port)] = src.sin_port;
        std::erase(g_public, peer);
        g_public.push_back(peer);
        if (g_public.size() > kMaxPublic) g_public.erase(g_public.begin());
    }
    if (from) WriteGuestAddr(from, src);
    if (fromlen) W32(fromlen, 16);
    return done;
}

int SendOnce(SOCKET s, const uint8_t* data, int len, const sockaddr_in* to) {
    if (!to) return int(::send(s, reinterpret_cast<const char*>(data), len, 0));
    sockaddr_in d = *to;
    if (d.sin_addr.s_addr == INADDR_BROADCAST) {
        std::vector<sockaddr_in> also;
        if (uint32_t join = JoinAddress()) {
            also.push_back(d);
            also.back().sin_addr.s_addr = join;
        }
        {
            std::lock_guard<std::mutex> lock(g_nat_lock);
            for (uint32_t peer : g_public) {
                also.push_back(d);
                also.back().sin_addr.s_addr = peer;
                if (auto it = g_nat.find(NatKey(peer, d.sin_port)); it != g_nat.end()) also.back().sin_port = it->second;
            }
        }
        for (const sockaddr_in& a : also)
            ::sendto(s, reinterpret_cast<const char*>(data), len, 0, reinterpret_cast<const sockaddr*>(&a), sizeof(a));
    } else {
        std::lock_guard<std::mutex> lock(g_nat_lock);
        auto it = g_nat.find(NatKey(d.sin_addr.s_addr, d.sin_port));
        if (it != g_nat.end()) d.sin_port = it->second;
    }
    if (g_instance && d.sin_addr.s_addr == INADDR_BROADCAST) {
        for (int i = 1; i <= kLoopbackInstances; i++) {
            if (i == g_instance) continue;
            d.sin_addr.s_addr = htonl(0x7F000000u | uint32_t(i));
            ::sendto(s, reinterpret_cast<const char*>(data), len, 0, reinterpret_cast<sockaddr*>(&d), sizeof(d));
        }
        return len;
    }
    return int(::sendto(s, reinterpret_cast<const char*>(data), len, 0, reinterpret_cast<const sockaddr*>(&d), sizeof(d)));
}

int Send(uint32_t sock, SOCKET s, const uint8_t* data, int len, const sockaddr_in* to) {
    int n = SendOnce(s, data, len, to);
    if (n < 0) LOG_FIRST(20, "xnet: send %X failed (%d)", sock, LastWsaError());
    return n;
}

std::vector<uint8_t> Gather(uint32_t bufs, uint32_t count) {
    std::vector<uint8_t> v;
    for (const Span& sp : Spans(bufs, count)) {
        auto p = static_cast<const uint8_t*>(HostPtr(sp.ptr));
        v.insert(v.end(), p, p + sp.len);
    }
    return v;
}

void Complete(uint32_t ovl, uint32_t status, uint32_t bytes) {
    W32(ovl + kOvlBytes, bytes);
    W32(ovl + kOvlStatus, status);
    Signal(R32(ovl + kOvlEvent));
}

// with g_lock held: false while no datagram is waiting
bool TryComplete(PendingRecv& p) {
    auto it = g_sockets.find(p.sock);
    if (it == g_sockets.end()) {
        Complete(p.ovl, WSAENOTSOCK, 0);
        return true;
    }
    int err = 0;
    int n = Recv(p.sock, it->second.s, p.spans, p.from, p.fromlen, err);
    if (n < 0 && err == WSAEWOULDBLOCK) return false;
    Complete(p.ovl, n < 0 ? uint32_t(err) : 0, n < 0 ? 0 : uint32_t(n));
    return true;
}

void Pump() {
    for (;;) {
        fd_set set;
        FD_ZERO(&set);
        int count = 0;
        int max_fd = -1;
        {
            std::lock_guard<std::mutex> lock(g_lock);
            for (auto& p : g_pending) {
                auto it = g_sockets.find(p.sock);
                if (it != g_sockets.end() && count < FD_SETSIZE) {
                    SOCKET s = it->second.s;
#ifndef _WIN32
                    if (s >= FD_SETSIZE) continue;
                    if (int(s) > max_fd) max_fd = int(s);
#endif
                    FD_SET(s, &set);
                    count++;
                }
            }
        }
        if (!count) {
            SleepMs(1);
            continue;
        }
        timeval tv{0, 2000};
        if (::select(max_fd + 1, &set, nullptr, nullptr, &tv) <= 0) {
            SleepMs(1);
            continue;
        }
        std::lock_guard<std::mutex> lock(g_lock);
        for (size_t i = 0; i < g_pending.size();) {
            auto it = g_sockets.find(g_pending[i].sock);
            bool ready = it == g_sockets.end() || FD_ISSET(it->second.s, &set);
            if (ready && TryComplete(g_pending[i]))
                g_pending.erase(g_pending.begin() + ptrdiff_t(i));
            else
                i++;
        }
    }
}

void OwnXnAddr(uint8_t* x) {
    std::memset(x, 0, kXnAddrSize);
    std::memcpy(x, &g_local, 4);
    // Microsoft's OUI, then the address's last three bytes
    const uint8_t mac[6] = {0x00, 0x50, 0xF2, uint8_t(g_local >> 8), uint8_t(g_local >> 16), uint8_t(g_local >> 24)};
    std::memcpy(x + kXnAddrEnet, mac, 6);
}

void Random(uint32_t va, uint32_t n) {
    static std::mutex m;
    static std::mt19937 rng{std::random_device{}()};
    std::lock_guard<std::mutex> lock(m);
    auto p = static_cast<uint8_t*>(HostPtr(va));
    for (uint32_t i = 0; i < n; i++) p[i] = uint8_t(rng());
}

}  // namespace

namespace xnet {

void CloseSockets() {
    std::lock_guard<std::mutex> lock(g_lock);
    for (auto& [id, socket] : g_sockets) CloseSock(socket.s);
    g_sockets.clear();
    g_pending.clear();
}

}  // namespace xnet

HLE_STDCALL(XNetStartup, 1) {
    Init();
    return 0;
}
HLE_STDCALL(WSAStartup, 2) {
    Init();
    if (a[1]) {
        std::memset(HostPtr(a[1]), 0, 400);
        W32(a[1], 0x02020202);  // wVersion, wHighVersion
    }
    return 0;
}
HLE_STDCALL(XNetGetEthernetLinkStatus, 0) { return kLinkUp; }
HLE_STDCALL(XOnlineStartup, 1) { return 0; }
HLE_STDCALL(XOnlineCleanup, 0) { return 0; }
HLE_STDCALL(WSAGetLastError, 0) { return t_error; }

HLE_STDCALL(XNetRandom, 2) {
    Random(a[0], a[1]);
    return 0;
}
HLE_STDCALL(XNetCreateKey, 2) {
    Random(a[0], 8);
    Random(a[1], 16);
    kernel::G<uint8_t>(a[0]) &= 0x0F;
    return 0;
}
HLE_STDCALL(XNetRegisterKey, 2) {
    std::lock_guard<std::mutex> lock(g_lock);
    std::memcpy(g_kid.data(), HostPtr(a[0]), 8);
    return 0;
}
HLE_STDCALL(XNetUnregisterKey, 1) { return 0; }

HLE_STDCALL(XNetGetTitleXnAddr, 1) {
    Init();
    OwnXnAddr(static_cast<uint8_t*>(HostPtr(a[0])));
    return kXnAddrEthernet;
}
HLE_STDCALL(XNetXnAddrToInAddr, 3) {
    uint32_t ina = R32(a[0]);
    if (!ina) return WSAEINVAL;
    if (ina != g_local && Private(ina) && !g_instance) {
        uint32_t join = JoinAddress(), remote = g_remote;
        if (join && !Private(join)) ina = join;
        else if (remote) ina = remote;
    }
    {
        std::lock_guard<std::mutex> lock(g_lock);
        std::memcpy(g_peers[ina].data(), HostPtr(a[0]), kXnAddrSize);
    }
    W32(a[2], ina);
    return 0;
}
HLE_STDCALL(XNetInAddrToXnAddr, 3) {
    uint32_t ina = a[0];
    uint8_t x[kXnAddrSize];
    std::lock_guard<std::mutex> lock(g_lock);
    auto it = g_peers.find(ina);
    if (!ina || ina == g_local) {
        OwnXnAddr(x);
    } else if (it != g_peers.end()) {
        std::memcpy(x, it->second.data(), kXnAddrSize);
    } else {
        std::memset(x, 0, kXnAddrSize);
        std::memcpy(x, &ina, 4);
    }
    if (a[1]) std::memcpy(HostPtr(a[1]), x, kXnAddrSize);
    if (a[2]) std::memcpy(HostPtr(a[2]), g_kid.data(), 8);
    return 0;
}

HLE_STDCALL(XNetDnsLookup, 3) {
    std::string name = kernel::ReadCString(a[0], 256);
    uint32_t dns = mem::AllocSystem(kXnDnsSize);
    std::memset(HostPtr(dns), 0, kXnDnsSize);
    addrinfo hints{};
    hints.ai_family = AF_INET;
    addrinfo* res = nullptr;
    uint32_t count = 0;
    if (getaddrinfo(name.c_str(), nullptr, &hints, &res) == 0) {
        for (addrinfo* r = res; r && count < 8; r = r->ai_next)
            W32(dns + 8 + 4 * count++, reinterpret_cast<sockaddr_in*>(r->ai_addr)->sin_addr.s_addr);
        freeaddrinfo(res);
    }
    W32(dns, count ? 0 : WSAHOST_NOT_FOUND);
    W32(dns + 4, count);
    W32(a[2], dns);
    LOGI("xnet: dns %s -> %u addresses", name.c_str(), count);
    Signal(a[1]);
    return 0;
}
HLE_STDCALL(XNetDnsRelease, 1) {
    if (a[0]) mem::FreeSystem(a[0]);
    return 0;
}

static uint32_t AddSocket(SOCKET s, bool udp) {
#ifdef _WIN32
    u_long on = 1;
    ::ioctlsocket(s, FIONBIO, &on);
    if (udp) {
        BOOL off = FALSE;
        DWORD ret = 0;
        WSAIoctl(s, kUdpConnReset, &off, sizeof(off), nullptr, 0, &ret, nullptr, nullptr);
    }
#else
    int flags = fcntl(s, F_GETFL, 0);
    if (flags >= 0) fcntl(s, F_SETFL, flags | O_NONBLOCK);
#ifdef SO_NOSIGPIPE
    int no_sigpipe = 1;
    ::setsockopt(s, SOL_SOCKET, SO_NOSIGPIPE, &no_sigpipe, sizeof(no_sigpipe));
#endif
#endif
    std::lock_guard<std::mutex> lock(g_lock);
    uint32_t id = g_next_socket;
    g_next_socket += 4;
    g_sockets[id] = {s, udp, false, 0};
    return id;
}

HLE_STDCALL(socket, 3) {
    Init();
    uint32_t af = a[0], type = a[1];  // the protocol: UDP, or VDP, which is UDP between two copies of this
    if (af != AF_INET) return Fail(WSAEAFNOSUPPORT);
    bool udp = type == SOCK_DGRAM;
    if (!udp && type != SOCK_STREAM) return Fail(WSAESOCKTNOSUPPORT);
    SOCKET s = ::socket(AF_INET, int(type), udp ? IPPROTO_UDP : IPPROTO_TCP);
    if (s == INVALID_SOCKET) return Fail(HostError());
    return AddSocket(s, udp);
}
HLE_STDCALL(closesocket, 1) {
    std::lock_guard<std::mutex> lock(g_lock);
    auto it = g_sockets.find(a[0]);
    if (it == g_sockets.end()) return Fail(WSAENOTSOCK);
    for (size_t i = 0; i < g_pending.size();) {
        if (g_pending[i].sock == a[0])
            g_pending.erase(g_pending.begin() + ptrdiff_t(i));
        else
            i++;
    }
    CloseSock(it->second.s);
    g_sockets.erase(it);
    return 0;
}
HLE_STDCALL(shutdown, 2) {
    Socket k = Find(a[0]);
    if (k.s == INVALID_SOCKET) return Fail(WSAENOTSOCK);
    return ::shutdown(k.s, int(a[1])) == 0 ? 0 : Fail(HostError());
}
HLE_STDCALL(ioctlsocket, 3) {
    std::lock_guard<std::mutex> lock(g_lock);
    auto it = g_sockets.find(a[0]);
    if (it == g_sockets.end()) return Fail(WSAENOTSOCK);
    constexpr uint32_t kGuestFionbio = 0x8004667Eu;
    constexpr uint32_t kGuestFionread = 0x4004667Fu;
    if (a[1] == kGuestFionbio) {
        it->second.nonblocking = R32(a[2]) != 0;
        return 0;
    }
#ifdef _WIN32
    u_long v = R32(a[2]);
    if (::ioctlsocket(it->second.s, long(a[1]), &v) != 0) return Fail(HostError());
    W32(a[2], uint32_t(v));
#else
    if (a[1] == kGuestFionread) {
        int v = 0;
        if (::ioctl(it->second.s, FIONREAD, &v) != 0) return Fail(HostError());
        W32(a[2], uint32_t(v));
    } else {
        return Fail(WSAEINVAL);
    }
#endif
    return 0;
}
HLE_STDCALL(setsockopt, 5) {
    Socket k = Find(a[0]);
    if (k.s == INVALID_SOCKET) return Fail(WSAENOTSOCK);
    int level = int(a[1]);
    int opt = int(a[2]);
    if (::setsockopt(k.s, level, opt, static_cast<const char*>(HostPtr(a[3])), socklen_t_host(a[4])) == 0) return 0;
    LOG_FIRST(10, "xnet: setsockopt %X level %X option %X ignored (%d)", a[0], a[1], a[2], LastWsaError());
    return 0;
}
HLE_STDCALL(getsockopt, 5) {
    Socket k = Find(a[0]);
    if (k.s == INVALID_SOCKET) return Fail(WSAENOTSOCK);
    socklen_t_host len = socklen_t_host(R32(a[4]));
    if (::getsockopt(k.s, int(a[1]), int(a[2]), static_cast<char*>(HostPtr(a[3])), &len) != 0) return Fail(LastWsaError());
    W32(a[4], uint32_t(len));
    return 0;
}
HLE_STDCALL(getsockname, 3) {
    Socket k = Find(a[0]);
    if (k.s == INVALID_SOCKET) return Fail(WSAENOTSOCK);
    sockaddr_in me{};
    socklen_t_host len = sizeof(me);
    if (::getsockname(k.s, reinterpret_cast<sockaddr*>(&me), &len) != 0) return Fail(HostError());
    WriteGuestAddr(a[1], me);
    W32(a[2], 16);
    return 0;
}
HLE_STDCALL(bind, 3) {
    Socket k = Find(a[0]);
    if (k.s == INVALID_SOCKET) return Fail(WSAENOTSOCK);
    sockaddr_in at = GuestAddr(a[1]);
    if (g_instance && at.sin_addr.s_addr == INADDR_ANY) at.sin_addr.s_addr = g_local;
    if (::bind(k.s, reinterpret_cast<sockaddr*>(&at), sizeof(at)) != 0) {
        int e = HostError();
        LOGW("xnet: bind %X to %s failed (%d)", a[0], Addr(at).c_str(), e);
        return Fail(e);
    }
    LOGI("xnet: bind %X to %s", a[0], Addr(at).c_str());
    sockaddr_in me{};
    socklen_t_host len = sizeof(me);
    ::getsockname(k.s, reinterpret_cast<sockaddr*>(&me), &len);
    std::lock_guard<std::mutex> lock(g_lock);
    if (auto it = g_sockets.find(a[0]); it != g_sockets.end()) it->second.port = me.sin_port;
    return 0;
}
HLE_STDCALL(connect, 3) {
    Socket k = Find(a[0]);
    if (k.s == INVALID_SOCKET) return Fail(WSAENOTSOCK);
    sockaddr_in to = GuestAddr(a[1]);
    if (::connect(k.s, reinterpret_cast<sockaddr*>(&to), sizeof(to)) == 0) return 0;
    int e = HostError();
    if (e != WSAEWOULDBLOCK || k.nonblocking) return Fail(e);
    if (!Wait(k.s, true, 10000)) return Fail(WSAETIMEDOUT);
    int err = 0;
    socklen_t_host len = sizeof(err);
    ::getsockopt(k.s, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&err), &len);
#ifndef _WIN32
    err = ErrnoToWsa(err);
#endif
    return err ? Fail(err) : 0;
}
HLE_STDCALL(listen, 2) {
    Socket k = Find(a[0]);
    if (k.s == INVALID_SOCKET) return Fail(WSAENOTSOCK);
    return ::listen(k.s, int(a[1])) == 0 ? 0 : Fail(LastWsaError());
}
HLE_STDCALL(accept, 3) {
    for (;;) {
        Socket k = Find(a[0]);
        if (k.s == INVALID_SOCKET) return Fail(WSAENOTSOCK);
        sockaddr_in from{};
        socklen_t_host len = sizeof(from);
        SOCKET s = ::accept(k.s, reinterpret_cast<sockaddr*>(&from), &len);
        if (s != INVALID_SOCKET) {
            if (a[1]) WriteGuestAddr(a[1], from);
            if (a[2]) W32(a[2], 16);
            LOGI("xnet: accept %X from %s", a[0], Addr(from).c_str());
            uint32_t id = AddSocket(s, false);
            std::lock_guard<std::mutex> lock(g_lock);
            g_sockets[id].nonblocking = k.nonblocking;  // as Winsock's accept: the listener's mode
            return id;
        }
        int e = LastWsaError();
        if (e != WSAEWOULDBLOCK || k.nonblocking) return Fail(e);
        Wait(k.s, false, 50);
    }
}
HLE_STDCALL(select, 5) {
    uint32_t guest[3] = {a[1], a[2], a[3]};
    fd_set host[3];
    std::vector<std::pair<uint32_t, SOCKET>> used[3];
    int total = 0;
    int max_fd = -1;
    for (int i = 0; i < 3; i++) {
        FD_ZERO(&host[i]);
        if (!guest[i]) continue;
        uint32_t n = std::min(R32(guest[i]), kFdSetMax);
        for (uint32_t j = 0; j < n; j++) {
            uint32_t id = R32(guest[i] + 4 + 4 * j);
            Socket k = Find(id);
            if (k.s == INVALID_SOCKET) continue;
#ifndef _WIN32
            if (k.s >= FD_SETSIZE) continue;
            if (int(k.s) > max_fd) max_fd = int(k.s);
#endif
            FD_SET(k.s, &host[i]);
            used[i].push_back({id, k.s});
            total++;
        }
    }
    timeval tv{};
    timeval* ptv = nullptr;
    if (a[4]) {
        tv.tv_sec = long(R32(a[4]));
        tv.tv_usec = long(R32(a[4] + 4));
        ptv = &tv;
    }
    int r = 0;
    if (!total) {
        if (ptv) SleepMs(unsigned(tv.tv_sec * 1000 + tv.tv_usec / 1000));
    } else {
        r = ::select(max_fd + 1, guest[0] ? &host[0] : nullptr, guest[1] ? &host[1] : nullptr,
                     guest[2] ? &host[2] : nullptr, ptv);
        if (r < 0) return Fail(HostError());
    }
    for (int i = 0; i < 3; i++) {
        if (!guest[i]) continue;
        uint32_t k = 0;
        for (auto& [id, s] : used[i])
            if (FD_ISSET(s, &host[i])) W32(guest[i] + 4 + 4 * k++, id);
        W32(guest[i], k);
    }
    return uint32_t(r);
}

HLE_STDCALL(recvfrom, 6) {
    std::vector<Span> spans{{a[1], a[2]}};
    for (;;) {
        Socket k = Find(a[0]);
        if (k.s == INVALID_SOCKET) return Fail(WSAENOTSOCK);
        int err = 0;
        int n;
        {
            std::lock_guard<std::mutex> lock(g_lock);
            n = Recv(a[0], k.s, spans, a[4], a[5], err);
        }
        if (n >= 0) return uint32_t(n);
        if (err != WSAEWOULDBLOCK || k.nonblocking) return Fail(err);
        Wait(k.s, false, 50);
    }
}
// stream sockets; a reset connection is an error here, not a stale port unreachable reply
HLE_STDCALL(recv, 4) {
    for (;;) {
        Socket k = Find(a[0]);
        if (k.s == INVALID_SOCKET) return Fail(WSAENOTSOCK);
        int n = int(::recv(k.s, static_cast<char*>(HostPtr(a[1])), int(a[2]), int(a[3])));
        if (n >= 0) return uint32_t(n);
        int e = LastWsaError();
        if (e != WSAEWOULDBLOCK || k.nonblocking) return Fail(e);
        Wait(k.s, false, 50);
    }
}
HLE_STDCALL(send, 4) {
    for (;;) {
        Socket k = Find(a[0]);
        if (k.s == INVALID_SOCKET) return Fail(WSAENOTSOCK);
        int n = int(::send(k.s, static_cast<const char*>(HostPtr(a[1])), int(a[2]), int(a[3])));
        if (n >= 0) return uint32_t(n);
        int e = LastWsaError();
        if (e != WSAEWOULDBLOCK || k.nonblocking) return Fail(e);
        Wait(k.s, true, 50);
    }
}
HLE_STDCALL(sendto, 6) {
    Socket k = Find(a[0]);
    if (k.s == INVALID_SOCKET) return Fail(WSAENOTSOCK);
    sockaddr_in to{};
    if (a[4]) to = GuestAddr(a[4]);
    int n = Send(a[0], k.s, static_cast<const uint8_t*>(HostPtr(a[1])), int(a[2]), a[4] ? &to : nullptr);
    return n < 0 ? Fail(HostError()) : uint32_t(n);
}

namespace {

uint32_t SendOverlapped(uint32_t sock, uint32_t bufs, uint32_t count, uint32_t sent, uint32_t to_va, uint32_t ovl) {
    Socket k = Find(sock);
    if (k.s == INVALID_SOCKET) return Fail(WSAENOTSOCK);
    auto data = Gather(bufs, count);
    sockaddr_in to{};
    if (to_va) to = GuestAddr(to_va);
    int n = Send(sock, k.s, data.data(), int(data.size()), to_va ? &to : nullptr);
    if (n < 0) return Fail(HostError());
    if (sent) W32(sent, uint32_t(n));
    if (ovl) Complete(ovl, 0, uint32_t(n));
    return 0;
}

uint32_t RecvOverlapped(uint32_t sock, uint32_t bufs, uint32_t count, uint32_t received, uint32_t flags, uint32_t from,
                        uint32_t fromlen, uint32_t ovl) {
    PendingRecv p{sock, ovl, from, fromlen, Spans(bufs, count)};
    for (;;) {
        Socket k = Find(sock);
        if (k.s == INVALID_SOCKET) return Fail(WSAENOTSOCK);
        std::unique_lock<std::mutex> lock(g_lock);
        int err = 0;
        int n = Recv(sock, k.s, p.spans, from, fromlen, err);
        if (n >= 0) {
            if (received) W32(received, uint32_t(n));
            if (flags) W32(flags, 0);
            if (ovl) Complete(ovl, 0, uint32_t(n));
            return 0;
        }
        if (err != WSAEWOULDBLOCK) return Fail(err);
        if (ovl) {
            W32(ovl + kOvlStatus, kOvlPending);
            if (auto o = kernel::FromHandle(R32(ovl + kOvlEvent))) kernel::ResetEvent(*o);
            g_pending.push_back(std::move(p));
            return Fail(WSA_IO_PENDING);
        }
        if (k.nonblocking) return Fail(err);
        lock.unlock();
        Wait(k.s, false, 50);
    }
}

}  // namespace

HLE_STDCALL(WSARecvFrom, 9) { return RecvOverlapped(a[0], a[1], a[2], a[3], a[4], a[5], a[6], a[7]); }
HLE_STDCALL(WSARecv, 7) { return RecvOverlapped(a[0], a[1], a[2], a[3], a[4], 0, 0, a[5]); }
HLE_STDCALL(WSASendTo, 9) { return SendOverlapped(a[0], a[1], a[2], a[3], a[5], a[7]); }
HLE_STDCALL(WSASend, 7) { return SendOverlapped(a[0], a[1], a[2], a[3], 0, a[5]); }

HLE_STDCALL(WSAGetOverlappedResult, 5) {
    uint32_t ovl = a[1];
    for (;;) {
        {
            std::lock_guard<std::mutex> lock(g_lock);
            auto it = std::find_if(g_pending.begin(), g_pending.end(), [&](const PendingRecv& p) { return p.ovl == ovl; });
            if (it == g_pending.end() || TryComplete(*it)) {
                if (it != g_pending.end()) g_pending.erase(it);
                uint32_t status = R32(ovl + kOvlStatus);
                if (status == kOvlPending) {
                    t_error = WSA_IO_INCOMPLETE;
                    return 0;
                }
                if (a[2]) W32(a[2], R32(ovl + kOvlBytes));
                if (a[4]) W32(a[4], 0);
                if (status) {
                    t_error = status;
                    return 0;
                }
                return 1;
            }
        }
        if (!a[3]) {
            t_error = WSA_IO_INCOMPLETE;
            return 0;
        }
        SleepMs(1);
    }
}
HLE_STDCALL(WSACancelOverlappedIO, 1) {
    std::lock_guard<std::mutex> lock(g_lock);
    for (size_t i = 0; i < g_pending.size();) {
        if (g_pending[i].sock == a[0]) {
            Complete(g_pending[i].ovl, WSA_OPERATION_ABORTED, 0);
            g_pending.erase(g_pending.begin() + ptrdiff_t(i));
        } else {
            i++;
        }
    }
    return 0;
}
