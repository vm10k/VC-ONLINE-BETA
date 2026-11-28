#include <winsock2.h>
#include <ws2tcpip.h>
#include "util.h"
#include "coop.h"
#include "net.h"
#include "conditions.h"
#include "mirror.h"
#include "ragdoll.h"
#include <string.h>
#include <stdlib.h>
#include <string>

NetPlayer g_players[MAX_PLAYERS];
int g_localId = -1;
void (*g_onWorld)(const MsgWorld &w);
void (*g_onState)(const MsgState &s);
void (*g_onVehicle)(const MsgVehicle &v);
void (*g_onVehRemove)(uint32_t id);
void (*g_onPed)(const MsgPed &p);
void (*g_onPedRemove)(uint8_t owner, uint32_t handle);

static bool HandleEntityMsg(const uint8_t *buf, int len)
{
    if (buf[0] == MSG_VEHICLE && len >= (int)sizeof(MsgVehicle)) {
        if (g_onVehicle) g_onVehicle(*(const MsgVehicle *)buf);
        return true;
    }
    if (buf[0] == MSG_VEH_REMOVE && len >= (int)sizeof(MsgVehRemove)) {
        if (g_onVehRemove) g_onVehRemove(((const MsgVehRemove *)buf)->id);
        return true;
    }
    if (buf[0] == MSG_PED && len >= (int)sizeof(MsgPed)) {
        if (g_onPed) g_onPed(*(const MsgPed *)buf);
        return true;
    }
    if (buf[0] == MSG_RAGDOLL) { RagdollOnMsg(buf, len); return true; }
    if (buf[0] == MSG_PED_REMOVE && len >= (int)sizeof(MsgPedRemove)) {
        const MsgPedRemove *r = (const MsgPedRemove *)buf;
        if (g_onPedRemove) g_onPedRemove(r->owner, r->handle);
        return true;
    }
    return false;
}

struct NetAddr {
    union {
        sockaddr sa;
        sockaddr_in in;
        sockaddr_in6 in6;
        sockaddr_storage ss;
    };
    int len() const { return sa.sa_family == AF_INET6 ? sizeof(sockaddr_in6) : sizeof(sockaddr_in); }
    uint16_t port() const { return ntohs(sa.sa_family == AF_INET6 ? in6.sin6_port : in.sin_port); }
    void setPort(uint16_t p) {
        if (sa.sa_family == AF_INET6) in6.sin6_port = htons(p);
        else in.sin_port = htons(p);
    }
};

static SOCKET g_sock = INVALID_SOCKET;
static NetAddr g_hostAddr, g_relayAddr;
static bool g_useRelay;
static NetAddr g_peerAddr[MAX_PLAYERS];
static uint32_t g_lastHello;
void (*g_onReliable)(int from, const uint8_t *data, int len);
void (*g_onJoin)(int peer);
bool g_peerRejoin[MAX_PLAYERS];
void (*g_onNotice)(const char *fr, const char *en, int player);
static bool g_everAccepted;

static uint32_t NewSession()
{
    static uint32_t prev;
    uint32_t s;
    do s = (GetTickCount() * 2654435761u) ^ (GetCurrentProcessId() << 7) ^ ((uint32_t)rand() << 3) ^ (uint32_t)rand();
    while ((uint8_t)s == (uint8_t)prev);
    prev = s;
    return s;
}

uint32_t g_netMuteUntil, g_netMuteSendUntil;
uint16_t g_myPing;
void (*g_onRdv)(const MsgRdv &r);

enum { RL_QUEUE = 2048 };
struct RlOut { uint32_t seq; uint16_t len; uint8_t data[MAX_RELIABLE_PAYLOAD]; };
struct RlStream {
    RlOut queue[RL_QUEUE];
    uint32_t nextSeq;
    uint32_t acked;
    uint32_t expected;
    uint32_t lastResend;
    uint32_t stuckSince;
    uint32_t gapSince;
};
static RlStream g_rl[MAX_PLAYERS];

static void SendTo(const NetAddr &to, const void *data, int len);
static void RlReset(RlStream &r) { memset(&r, 0, sizeof(r)); r.nextSeq = 1; r.expected = 1; }
enum { TIMEOUT_MS = 15000 };
static uint32_t g_session;
static uint32_t g_peerSession[MAX_PLAYERS];
static uint8_t RlGen(int peer) { return (uint8_t)(g_cfg.host ? g_peerSession[peer] : g_session); }
enum { RL_HDR = 6 };
static void Disconnect(int i);

bool NetIsHost() { return g_cfg.host; }

bool NearOtherPlayer(const float *p, uint8_t area, float r)
{
    for (int i = 0; i < MAX_PLAYERS; i++) {
        const NetPlayer &g = g_players[i];
        if (i == g_localId || !g.connected || !g.state.inGame || g.state.area != area || GetTickCount() - g.lastStateAt > 3000) continue;
        float dx = g.state.pos[0] - p[0], dy = g.state.pos[1] - p[1], dz = g.state.pos[2] - p[2];
        if (dx * dx + dy * dy + dz * dz < r * r) return true;
    }
    return false;
}

bool NearAnyGuest(const float *p, uint8_t area, float r)
{
    for (int i = 1; i < MAX_PLAYERS; i++) {
        const NetPlayer &g = g_players[i];
        if (!g.connected || !g.state.inGame || g.state.area != area || GetTickCount() - g.lastStateAt > 3000) continue;
        float dx = g.state.pos[0] - p[0], dy = g.state.pos[1] - p[1], dz = g.state.pos[2] - p[2];
        if (dx * dx + dy * dy + dz * dz < r * r) return true;
    }
    return false;
}

static void SendTo(const NetAddr &to, const void *data, int len)
{
    if ((g_netMuteUntil && GetTickCount() < g_netMuteUntil) || (g_netMuteSendUntil && GetTickCount() < g_netMuteSendUntil)) return;
    if (g_cfg.host && g_useRelay && !(len >= 4 && (!memcmp(data, "VCHR", 4) || !memcmp(data, "VCHD", 4)))) {
        if (len <= 0 || len > 1400) return;
        uint8_t pkt[1500];
        pkt[0] = 'R'; pkt[1] = 'E'; pkt[2] = 'L';
        if (to.sa.sa_family == AF_INET6) {
            pkt[3] = 6;
            memcpy(pkt + 4, &to.in6.sin6_addr, 16);
            memcpy(pkt + 20, &to.in6.sin6_port, 2);
            memcpy(pkt + 22, data, len);
            sendto(g_sock, (const char *)pkt, len + 22, 0, (const sockaddr *)&g_relayAddr.sa, g_relayAddr.len());
        } else {
            pkt[3] = 4;
            memcpy(pkt + 4, &to.in.sin_addr, 4);
            memcpy(pkt + 8, &to.in.sin_port, 2);
            memcpy(pkt + 10, data, len);
            sendto(g_sock, (const char *)pkt, len + 10, 0, (const sockaddr *)&g_relayAddr.sa, g_relayAddr.len());
        }
        return;
    }
    sendto(g_sock, (const char *)data, len, 0, (const sockaddr *)&to.sa, to.len());
}

void NetStop()
{
    if (g_sock == INVALID_SOCKET) return;
    NetSendBye();
    if (g_cfg.host && g_useRelay) {
        sendto(g_sock, "VCHD", 4, 0, (const sockaddr *)&g_relayAddr.sa, g_relayAddr.len());
        g_useRelay = false;
    }
    SOCKET s = g_sock;
    g_sock = INVALID_SOCKET;
    closesocket(s);
    for (int i = 0; i < MAX_PLAYERS; i++) g_players[i].connected = false;
    for (auto &r : g_rl) RlReset(r);
    g_localId = -1;
    WSACleanup();
    Log("reseau : arrete (salon ferme ou deconnexion)");
}

static const NetAddr *PeerAddr(int peer);

static void RlSendOne(int peer, const RlOut &o)
{
    uint8_t pkt[RL_HDR + MAX_RELIABLE_PAYLOAD];
    pkt[0] = MSG_RELIABLE;
    pkt[1] = RlGen(peer);
    memcpy(pkt + 2, &o.seq, 4);
    memcpy(pkt + RL_HDR, o.data, o.len);
    if (const NetAddr *a = PeerAddr(peer)) SendTo(*a, pkt, RL_HDR + o.len);
}

static void RlPush(int peer, const void *data, int len)
{
    RlStream &r = g_rl[peer];
    if (r.nextSeq - r.acked > RL_QUEUE) {
        Log("reseau : file fiable pleine pour %d, coupure pour resynchroniser", peer);
        Disconnect(peer);
        return;
    }
    if (g_cfg.logScripts && ((const uint8_t *)data)[0] == 4) Log("reseau : fiable n%u vers %d, %d octets", r.nextSeq, peer, len);
    RlOut &o = r.queue[r.nextSeq % RL_QUEUE];
    o.seq = r.nextSeq++;
    o.len = (uint16_t)len;
    memcpy(o.data, data, len);
    RlSendOne(peer, o);
}

static void RlResend(int peer, uint32_t now)
{
    RlStream &r = g_rl[peer];
    if (r.acked + 1 >= r.nextSeq) { r.stuckSince = 0; return; }
    if (!r.stuckSince) r.stuckSince = now;
    if (now - r.stuckSince > 10000) {
        Log("reseau : flux fiable vers %d bloque (n%u sans accuse depuis 10 s)", peer, r.acked + 1);
        r.stuckSince = now;
        if (g_cfg.host) { uint8_t m = MSG_RESYNC; if (const NetAddr *a = PeerAddr(peer)) SendTo(*a, &m, 1); }
        else Disconnect(0);
        return;
    }
    if (now - r.lastResend < 150) return;
    r.lastResend = now;
    int sent = 0;
    for (uint32_t s = r.acked + 1; s < r.nextSeq && sent < 32; s++, sent++) RlSendOne(peer, r.queue[s % RL_QUEUE]);
}

static void RlReceive(int peer, const uint8_t *buf, int len)
{
    if (len < RL_HDR + 1 || len - RL_HDR > MAX_RELIABLE_PAYLOAD) return;
    RlStream &r = g_rl[peer];
    if (buf[1] != RlGen(peer)) return;
    uint32_t seq, now = GetTickCount();
    memcpy(&seq, buf + 2, 4);
    if (g_cfg.logScripts && buf[RL_HDR] == 4) Log("reseau : fiable n%u (attendu %u) type %d, %d octets", seq, r.expected, buf[RL_HDR], len - RL_HDR);
    if (seq == r.expected) {
        r.expected++;
        r.gapSince = 0;
        if (g_onReliable) g_onReliable(peer, buf + RL_HDR, len - RL_HDR);
    } else if (seq > r.expected) {
        if (!r.gapSince) r.gapSince = now;
        else if (now - r.gapSince > 5000) {
            Log("reseau : flux fiable de %d desynchronise (attendu n%u, recu n%u depuis 5 s)", peer, r.expected, seq);
            r.gapSince = 0;
            if (!g_cfg.host) { Disconnect(0); return; }
            uint8_t m = MSG_RESYNC;
            if (const NetAddr *a = PeerAddr(peer)) SendTo(*a, &m, 1);
        }
    }
    uint8_t ack[RL_HDR] = { MSG_ACK, RlGen(peer) };
    uint32_t a = r.expected - 1;
    memcpy(ack + 2, &a, 4);
    if (const NetAddr *addr = PeerAddr(peer)) SendTo(*addr, ack, RL_HDR);
}

static void RlAck(int peer, const uint8_t *buf, int len)
{
    if (len < RL_HDR || buf[1] != RlGen(peer)) return;
    uint32_t a;
    memcpy(&a, buf + 2, 4);
    if (a > g_rl[peer].acked && a < g_rl[peer].nextSeq) { g_rl[peer].acked = a; g_rl[peer].stuckSince = 0; }
}

void NetSendReliableTo(int peer, const void *data, int len)
{
    if (g_sock == INVALID_SOCKET || !g_cfg.host || peer <= 0 || peer >= MAX_PLAYERS || !g_players[peer].connected) return;
    if (len <= MAX_RELIABLE_PAYLOAD) RlPush(peer, data, len);
}

void NetSendReliable(const void *data, int len)
{
    if (g_sock == INVALID_SOCKET || g_localId < 0 || len > MAX_RELIABLE_PAYLOAD) return;
    if (g_cfg.host) {
        for (int i = 1; i < MAX_PLAYERS; i++) if (g_players[i].connected) RlPush(i, data, len);
    } else {
        RlPush(0, data, len);
    }
}

static void ParseHostPort(const char *in, std::string &outHost, int &outPort)
{
    outHost = in;
    outPort = g_cfg.port;
    if (!outHost.empty() && outHost[0] == '[') {
        size_t rb = outHost.find(']');
        if (rb != std::string::npos) {
            if (rb + 1 < outHost.size() && outHost[rb + 1] == ':') {
                outPort = atoi(outHost.c_str() + rb + 2);
            }
            outHost = outHost.substr(1, rb - 1);
        }
    } else {
        size_t c1 = outHost.find(':'), c2 = outHost.rfind(':');
        if (c1 != std::string::npos && c1 == c2) {
            outPort = atoi(outHost.c_str() + c1 + 1);
            outHost = outHost.substr(0, c1);
        }
    }
}

bool NetStart()
{
    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) { Log("reseau : WSAStartup a echoue"); return false; }
    for (auto &r : g_rl) RlReset(r);
    srand(GetTickCount());
    g_session = NewSession();

    std::string hostStr;
    int dstPort = g_cfg.port;
    ParseHostPort(g_cfg.address, hostStr, dstPort);

    addrinfo hints = {}, *res = NULL;
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_DGRAM;
    if (!hostStr.empty() && _stricmp(hostStr.c_str(), "127.0.0.1") != 0 && _stricmp(hostStr.c_str(), "localhost") != 0) {
        getaddrinfo(hostStr.c_str(), NULL, &hints, &res);
    }

    int family = (res && res->ai_family == AF_INET6) ? AF_INET6 : AF_INET;
    g_sock = socket(family, SOCK_DGRAM, IPPROTO_UDP);
    u_long nb = 1;
    ioctlsocket(g_sock, FIONBIO, &nb);
    int bufSize = 1 << 20;
    setsockopt(g_sock, SOL_SOCKET, SO_RCVBUF, (const char *)&bufSize, sizeof(bufSize));
    setsockopt(g_sock, SOL_SOCKET, SO_SNDBUF, (const char *)&bufSize, sizeof(bufSize));

    NetAddr local = {};
    local.sa.sa_family = (ADDRESS_FAMILY)family;
    local.setPort((u_short)(g_cfg.host ? g_cfg.port : 0));
    bind(g_sock, (sockaddr *)&local.sa, local.len());

    if (g_cfg.host) {
        g_localId = 0;
        g_players[0].connected = true;
        g_useRelay = false;
        Log("reseau : hote sur port %d", g_cfg.port);
        if (res) {
            memcpy(&g_relayAddr.ss, res->ai_addr, res->ai_addrlen);
            g_relayAddr.setPort((u_short)dstPort);
            g_useRelay = true;
            char vchr[48] = "VCHR";
            lstrcpynA(vchr + 4, g_cfg.playerName, sizeof(vchr) - 4);
            sendto(g_sock, vchr, (int)strlen(vchr), 0, (const sockaddr *)&g_relayAddr.sa, g_relayAddr.len());
            Log("reseau : relais %s:%d (fam=%d)", hostStr.c_str(), dstPort, g_relayAddr.sa.sa_family);
        }
    } else {
        if (!res) {
            Log("reseau : adresse '%s' introuvable", g_cfg.address);
            return false;
        }
        memcpy(&g_hostAddr.ss, res->ai_addr, res->ai_addrlen);
        g_hostAddr.setPort((u_short)dstPort);
        Log("reseau : invite vers %s:%d (fam=%d)", hostStr.c_str(), dstPort, g_hostAddr.sa.sa_family);
    }
    if (res) freeaddrinfo(res);
    return true;
}

static const NetAddr *PeerAddr(int peer)
{
    if (g_cfg.host) return peer > 0 && peer < MAX_PLAYERS && g_players[peer].connected ? &g_peerAddr[peer] : NULL;
    return &g_hostAddr;
}

static bool SameAddr(const NetAddr &a, const NetAddr &b)
{
    if (a.sa.sa_family != b.sa.sa_family) return false;
    if (a.sa.sa_family == AF_INET6) {
        return !memcmp(&a.in6.sin6_addr, &b.in6.sin6_addr, 16) && a.in6.sin6_port == b.in6.sin6_port;
    }
    return a.in.sin_addr.s_addr == b.in.sin_addr.s_addr && a.in.sin_port == b.in.sin_port;
}

static bool StaleState(NetPlayer &p, const MsgState &s)
{
    if (p.connected && s.seq <= p.lastSeq && p.lastSeq - s.seq < 100000) return true;
    p.lastSeq = s.seq;
    return false;
}

static void Disconnect(int i)
{
    g_players[i].connected = false;
    if (!g_cfg.host && i == 0) { g_localId = -1; g_session = NewSession(); RlReset(g_rl[0]); }
}

static NetAddr g_banned[8];
static int g_bannedCount;

void NetKick(int id)
{
    if (!g_cfg.host || id <= 0 || id >= MAX_PLAYERS || !g_players[id].connected) return;
    MsgFull f = { MSG_FULL, 3, NET_VERSION };
    for (int k = 0; k < 3; k++) SendTo(g_peerAddr[id], &f, sizeof(f));
    if (g_bannedCount < 8) g_banned[g_bannedCount++] = g_peerAddr[id];
    Log("reseau : %s (joueur %d) expulse", g_players[id].state.name, id);
    if (g_onNotice) g_onNotice("a ete expulse", "was kicked", id);
    Disconnect(id);
    MsgBye b = { MSG_BYE, (uint8_t)id };
    for (int i = 1; i < MAX_PLAYERS; i++)
        if (i != id && g_players[i].connected) SendTo(g_peerAddr[i], &b, sizeof(b));
}

static void HostReceive(const uint8_t *buf, int len, const NetAddr &from)
{
    int id = -1;
    for (int i = 1; i < MAX_PLAYERS; i++)
        if (g_players[i].connected && SameAddr(g_peerAddr[i], from)) id = i;
    if (id < 0 && buf[0] == MSG_HELLO)
        for (int k = 0; k < g_bannedCount; k++)
            if (SameAddr(g_banned[k], from)) { MsgFull f = { MSG_FULL, 3, NET_VERSION }; SendTo(from, &f, sizeof(f)); return; }

    if (buf[0] == MSG_HELLO && len >= 2 && len < (int)sizeof(MsgHello)) {
        MsgFull f = { MSG_FULL, 2, NET_VERSION };
        SendTo(from, &f, sizeof(f));
        Log("reseau : un invite d'une autre version (%d) frappe a la porte", buf[1]);
        return;
    }
    if (buf[0] == MSG_HELLO && len >= (int)sizeof(MsgHello)) {
        const MsgHello *h = (const MsgHello *)buf;
        if (id >= 0 && h->session != g_peerSession[id]) {
            g_peerSession[id] = h->session;
            RlReset(g_rl[id]);
            g_players[id].lastSeq = 0;
            g_peerRejoin[id] = h->rejoin;
            Log("reseau : %s (joueur %d) se reconnecte", g_players[id].state.name, id);
            if (g_onNotice) g_onNotice("is back", "is back", id);
            if (g_onJoin) g_onJoin(id);
        }
        if (id < 0 && h->version == NET_VERSION) {
            for (int i = 1; i < MAX_PLAYERS && id < 0; i++) {
                if (!g_players[i].connected) {
                    id = i;
                    memset(&g_players[i], 0, sizeof(g_players[i]));
                    g_peerAddr[i] = from;
                    g_players[i].connected = true;
                    g_peerSession[i] = h->session;
                    RlReset(g_rl[i]);
                    lstrcpynA(g_players[i].state.name, h->name, sizeof(g_players[i].state.name));
                    g_peerRejoin[i] = len >= (int)sizeof(MsgHello) && h->rejoin;
                    Log("reseau : %s %s (joueur %d)", g_players[i].state.name, g_peerRejoin[i] ? "revient" : "entre", i);
                    if (g_onNotice) g_onNotice("joined the game", "joined the game", i);
                    if (g_onJoin) g_onJoin(i);
                }
            }
        }
        if (id < 0) {
            MsgFull f = { MSG_FULL, (uint8_t)(h->version == NET_VERSION ? 1 : 2), NET_VERSION };
            SendTo(from, &f, sizeof(f));
            return;
        }
        g_players[id].lastSeen = GetTickCount();
        MsgWelcome w = { MSG_WELCOME, (uint8_t)id };
        SendTo(from, &w, sizeof(w));
        return;
    }
    if (id < 0) return;
    g_players[id].lastSeen = GetTickCount();
    if (buf[0] == MSG_STATE && len >= (int)sizeof(MsgState)) {
        MsgState s = *(const MsgState *)buf;
        s.id = (uint8_t)id;
        if (StaleState(g_players[id], s)) return;
        g_players[id].state = s;
        g_players[id].lastStateAt = GetTickCount();
        if (g_onState) g_onState(s);
        for (int i = 1; i < MAX_PLAYERS; i++)
            if (i != id && g_players[i].connected) SendTo(g_peerAddr[i], &s, sizeof(s));
    } else if (buf[0] == MSG_RDV && len >= (int)sizeof(MsgRdv)) {
        MsgRdv r = *(const MsgRdv *)buf;
        r.player = (uint8_t)id;
        if (g_onRdv) g_onRdv(r);
        for (int i = 1; i < MAX_PLAYERS; i++)
            if (i != id && g_players[i].connected) SendTo(g_peerAddr[i], &r, sizeof(r));
    } else if (buf[0] == MSG_PING && len >= (int)sizeof(MsgPing)) {
        MsgPing p = *(const MsgPing *)buf;
        p.type = MSG_PONG;
        SendTo(g_peerAddr[id], &p, sizeof(p));
    } else if (buf[0] == MSG_RELIABLE) {
        RlReceive(id, buf, len);
    } else if (buf[0] == MSG_ACK) {
        RlAck(id, buf, len);
    } else if (HandleEntityMsg(buf, len)) {
        for (int i = 1; i < MAX_PLAYERS; i++)
            if (i != id && g_players[i].connected) SendTo(g_peerAddr[i], buf, len);
    } else if (buf[0] == MSG_BYE) {
        Log("reseau : joueur %d parti", id);
        Disconnect(id);
        MsgBye b = { MSG_BYE, (uint8_t)id };
        for (int i = 1; i < MAX_PLAYERS; i++)
            if (i != id && g_players[i].connected) SendTo(g_peerAddr[i], &b, sizeof(b));
    }
}

static void GuestReceive(const uint8_t *buf, int len, const NetAddr &from)
{
    if (!SameAddr(from, g_hostAddr)) return;
    g_players[0].lastSeen = GetTickCount();
    switch (buf[0]) {
    case MSG_RELIABLE:
        RlReceive(0, buf, len);
        break;
    case MSG_RDV:
        if (len >= (int)sizeof(MsgRdv) && g_onRdv) g_onRdv(*(const MsgRdv *)buf);
        break;
    case MSG_PONG:
        if (len >= (int)sizeof(MsgPing)) {
            uint32_t rtt = GetTickCount() - ((const MsgPing *)buf)->time;
            g_myPing = (uint16_t)(rtt > 9999 ? 9999 : rtt);
        }
        break;
    case MSG_ACK:
        RlAck(0, buf, len);
        break;
    case MSG_RESYNC:
        if (g_localId >= 0) { Log("reseau : l'hote demande une resynchronisation"); Disconnect(0); }
        break;
    case MSG_WELCOME:
        if (len >= (int)sizeof(MsgWelcome) && g_localId != ((const MsgWelcome *)buf)->id) {
            g_localId = ((const MsgWelcome *)buf)->id;
            g_players[0].connected = true;
            Log("reseau : accepte par l'hote, joueur %d", g_localId);
            if (g_everAccepted && g_onNotice) g_onNotice("reconnected to the host", "reconnected to the host", 0);
            g_everAccepted = true;
        }
        break;
    case MSG_FULL: {
        static uint32_t lastLog;
        const MsgFull *f = (const MsgFull *)buf;
        bool version = len >= (int)sizeof(MsgFull) && f->reason == 2;
        if (len >= 2 && f->reason == 3) {
            if (GetTickCount() - lastLog > 5000) {
                lastLog = GetTickCount();
                Log("reseau : expulse par l'hote");
                if (g_onNotice) g_onNotice("kicked you from the game", "kicked you from the game", 0);
            }
            break;
        }
        if (GetTickCount() - lastLog > 5000) {
            lastLog = GetTickCount();
            if (version) Log("reseau : l'hote refuse : version differente (la sienne %d, la notre %d)", f->hostVersion, NET_VERSION);
            else Log("reseau : l'hote refuse : partie pleine");
            if (g_onNotice) g_onNotice(version ? "different version from the host" : "game is full",
                                       version ? "different version from the host" : "game is full", 0);
        }
        break;
    }
    case MSG_STATE:
        if (len >= (int)sizeof(MsgState)) {
            const MsgState *s = (const MsgState *)buf;
            if (s->id < MAX_PLAYERS && s->id != g_localId) {
                NetPlayer &p = g_players[s->id];
                if (!p.connected) Log("reseau : %s (joueur %d) est la", s->name, s->id);
                if (StaleState(p, *s)) break;
                p.connected = true;
                p.state = *s;
                p.lastSeen = p.lastStateAt = GetTickCount();
                if (g_onState) g_onState(*s);
            }
        }
        break;
    case MSG_WORLD:
        if (len >= (int)sizeof(MsgWorld) && g_onWorld) g_onWorld(*(const MsgWorld *)buf);
        break;
    case MSG_VEHICLE:
    case MSG_VEH_REMOVE:
    case MSG_PED:
    case MSG_RAGDOLL:
    case MSG_PED_REMOVE:
        HandleEntityMsg(buf, len);
        break;
    case MSG_MARKER:
        OnMarker(buf, len);
        break;
    case MSG_CORONA:
        OnCorona(buf, len);
        break;
    case MSG_TIMERS:
        MirrorOnTimers(buf, len);
        break;
    case MSG_BYE:
        if (len >= (int)sizeof(MsgBye) && ((const MsgBye *)buf)->id < MAX_PLAYERS && ((const MsgBye *)buf)->id != g_localId) {
            int who = ((const MsgBye *)buf)->id;
            Log("reseau : joueur %d parti", who);
            if (g_onNotice) g_onNotice("left the game", "left the game", who);
            Disconnect(who);
        }
        break;
    }
}

void NetPoll()
{
    if (g_sock == INVALID_SOCKET) return;
    uint8_t buf[1600];
    NetAddr from = {};
    int fromLen;
    for (;;) {
        fromLen = sizeof(from.ss);
        int len = recvfrom(g_sock, (char *)buf, sizeof(buf), 0, (sockaddr *)&from.ss, &fromLen);
        if (len <= 0) break;
        if (g_netMuteUntil && GetTickCount() < g_netMuteUntil) continue;
        if (g_cfg.host) {
            if (g_useRelay && len > 4 && buf[0] == 'R' && buf[1] == 'E' && buf[2] == 'L') {
                NetAddr vfrom = {};
                if (buf[3] == 6 && len >= 22) {
                    vfrom.sa.sa_family = AF_INET6;
                    memcpy(&vfrom.in6.sin6_addr, buf + 4, 16);
                    memcpy(&vfrom.in6.sin6_port, buf + 20, 2);
                    HostReceive(buf + 22, len - 22, vfrom);
                } else if (buf[3] == 4 && len >= 10) {
                    vfrom.sa.sa_family = AF_INET;
                    memcpy(&vfrom.in.sin_addr, buf + 4, 4);
                    memcpy(&vfrom.in.sin_port, buf + 8, 2);
                    HostReceive(buf + 10, len - 10, vfrom);
                }
            } else HostReceive(buf, len, from);
        }
        else GuestReceive(buf, len, from);
    }

    uint32_t now = GetTickCount();
    if (g_cfg.host) {
        static uint32_t lastRelay;
        if (g_useRelay && now - lastRelay > 2000) {
            lastRelay = now;
            char vchr[48] = "VCHR";
            lstrcpynA(vchr + 4, g_cfg.playerName, sizeof(vchr) - 4);
            sendto(g_sock, vchr, (int)strlen(vchr), 0, (const sockaddr *)&g_relayAddr.sa, g_relayAddr.len());
        }
        for (int i = 1; i < MAX_PLAYERS; i++) if (g_players[i].connected) RlResend(i, now);
    }
    else if (g_localId >= 0) RlResend(0, now);
    static uint32_t lastPing;
    if (!g_cfg.host && g_localId >= 0 && now - lastPing > 2000) {
        lastPing = now;
        MsgPing p = { MSG_PING, now };
        SendTo(g_hostAddr, &p, sizeof(p));
    }
    if (!g_cfg.host && g_localId < 0 && now - g_lastHello > 1000) {
        MsgHello h = { MSG_HELLO, NET_VERSION };
        lstrcpynA(h.name, g_cfg.playerName, sizeof(h.name));
        h.rejoin = g_everAccepted && *(int *)0x9B5F08 == 9;
        h.session = g_session;
        SendTo(g_hostAddr, &h, sizeof(h));
        g_lastHello = now;
    }
    for (int i = 0; i < MAX_PLAYERS; i++) {
        if (i == g_localId || !g_players[i].connected) continue;
        if (now - g_players[i].lastSeen > TIMEOUT_MS) {
            Log("reseau : joueur %d ne repond plus", i);
            Disconnect(i);
        }
    }
}

void NetKeepAlive()
{
    if (g_sock == INVALID_SOCKET || g_localId < 0) return;
    MsgPing p = { MSG_PING, GetTickCount() };
    if (g_cfg.host) {
        if (g_useRelay) {
            char vchr[48] = "VCHR";
            lstrcpynA(vchr + 4, g_cfg.playerName, sizeof(vchr) - 4);
            sendto(g_sock, vchr, (int)strlen(vchr), 0, (const sockaddr *)&g_relayAddr.sa, g_relayAddr.len());
        }
        for (int i = 1; i < MAX_PLAYERS; i++) if (g_players[i].connected) SendTo(g_peerAddr[i], &p, sizeof(p));
    }
    else SendTo(g_hostAddr, &p, sizeof(p));
}

void NetSendToGuests(const void *data, int len)
{
    if (g_sock == INVALID_SOCKET || !g_cfg.host) return;
    for (int i = 1; i < MAX_PLAYERS; i++)
        if (g_players[i].connected) SendTo(g_peerAddr[i], data, len);
}

void NetSendToAll(const void *data, int len)
{
    if (g_sock == INVALID_SOCKET || g_localId < 0) return;
    if (g_cfg.host) NetSendToGuests(data, len);
    else SendTo(g_hostAddr, data, len);
}

void NetSendBye()
{
    if (g_sock == INVALID_SOCKET || g_localId < 0) return;
    MsgBye b = { MSG_BYE, (uint8_t)g_localId };
    for (int k = 0; k < 2; k++) {
        if (g_cfg.host) NetSendToGuests(&b, sizeof(b)); else SendTo(g_hostAddr, &b, sizeof(b));
    }
}

void NetSendState(const MsgState &s)
{
    if (g_sock == INVALID_SOCKET || g_localId < 0) return;
    if (g_cfg.host) {
        for (int i = 1; i < MAX_PLAYERS; i++)
            if (g_players[i].connected) SendTo(g_peerAddr[i], &s, sizeof(s));
    } else {
        SendTo(g_hostAddr, &s, sizeof(s));
    }
}
