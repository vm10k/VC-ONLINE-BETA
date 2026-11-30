
// Partage securise de la sauvegarde de l'hote.
#include "util.h"
#include "coop.h"
#include "net.h"
#include "game.h"
#include "saveshare.h"
#include "mirror.h"
#include "overlay.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

using namespace game;

enum {
    RL_SAVE_BEGIN = 20,
    RL_SAVE_DATA  = 21,
    RL_SAVE_END   = 22,

    COOP_SLOT = 7,
    MAX_SAVE_SIZE = 8 * 1024 * 1024,
    CHUNK = MAX_RELIABLE_PAYLOAD - 8,
    SAVE_TIMEOUT_MS = 30000
};

static uint8_t *Menu()
{
    return (uint8_t *)0x869630;
}

static int &CurrSaveSlot()
{
    return *(int *)(Menu() + 0x100);
}

static void SlotPath(int slot, char *out, int n)
{
    _snprintf(out, n, "%s%i.b", (const char *)0x97509C, slot + 1);
    out[n - 1] = 0;
}

static void PopulateSlotInfo()
{
    ((void(__cdecl *)())0x61D4A0)();
}

// FNV-1a: detecte les erreurs accidentelles de transfert.
// Ce n'est PAS une authentification cryptographique.
static uint32_t Checksum(const uint8_t *d, int n)
{
    uint32_t h = 2166136261u;

    for (int i = 0; i < n; i++)
        h = (h ^ d[i]) * 16777619u;

    return h;
}

// -----------------------------------------------------------------------------
// HOTE
// -----------------------------------------------------------------------------

static uint8_t *g_hostSave;
static int g_hostSaveLen;

bool HostHasSave()
{
    return g_hostSave != NULL && g_hostSaveLen > 0;
}

void SendHostSave(int peer)
{
    if (!HostHasSave())
        return;

    uint8_t buf[MAX_RELIABLE_PAYLOAD];

    // Debut du transfert.
    buf[0] = RL_SAVE_BEGIN;
    memcpy(buf + 1, &g_hostSaveLen, 4);

    if (peer < 0)
        NetSendReliable(buf, 5);
    else
        NetSendReliableTo(peer, buf, 5);

    // Donnees : offsets strictement croissants.
    for (int off = 0; off < g_hostSaveLen; off += CHUNK) {
        int n = g_hostSaveLen - off;
        if (n > CHUNK)
            n = CHUNK;

        buf[0] = RL_SAVE_DATA;
        memcpy(buf + 1, &off, 4);
        memcpy(buf + 5, g_hostSave + off, n);

        if (peer < 0)
            NetSendReliable(buf, 5 + n);
        else
            NetSendReliableTo(peer, buf, 5 + n);
    }

    // Fin et checksum.
    uint32_t sum = Checksum(g_hostSave, g_hostSaveLen);

    buf[0] = RL_SAVE_END;
    memcpy(buf + 1, &sum, 4);

    if (peer < 0)
        NetSendReliable(buf, 5);
    else
        NetSendReliableTo(peer, buf, 5);

    Log("sauvegarde : %d octets envoyes (%s)",
        g_hostSaveLen,
        peer < 0 ? "a tous" : "a un invite");
}

static void HostWatchLoad()
{
    static bool wasLoading;
    static bool wasRestarting;

    bool loading = MenuWantToLoad() != 0;
    bool restarting = MenuWantToRestart() != 0;

    if (loading && !wasLoading) {
        int slot = CurrSaveSlot();

        // Le jeu possede huit emplacements : indices 0 a 7.
        if (slot < 0 || slot >= 8) {
            Log("sauvegarde : emplacement hote invalide (%d)", slot);
        } else {
            char path[MAX_PATH];
            SlotPath(slot, path, sizeof(path));

            FILE *f = fopen(path, "rb");

            if (f) {
                bool ok = true;

                if (fseek(f, 0, SEEK_END) != 0)
                    ok = false;

                long n = ok ? ftell(f) : -1;

                if (n <= 0 || n > MAX_SAVE_SIZE)
                    ok = false;

                if (ok && fseek(f, 0, SEEK_SET) != 0)
                    ok = false;

                uint8_t *d = NULL;

                if (ok) {
                    d = (uint8_t *)malloc((size_t)n);
                    if (!d)
                        ok = false;
                }

                if (ok && fread(d, 1, (size_t)n, f) != (size_t)n)
                    ok = false;

                if (fclose(f) != 0)
                    ok = false;

                if (ok) {
                    free(g_hostSave);
                    g_hostSave = d;
                    g_hostSaveLen = (int)n;

                    Log("sauvegarde : emplacement %d charge (%ld octets)",
                        slot + 1, n);

                    SendHostSave(-1);
                    MirrorGuestsGetHostSave();
                } else {
                    free(d);
                    Log("sauvegarde : fichier hote invalide ou lecture impossible");
                }
            } else {
                Log("sauvegarde : impossible de lire %s", path);
            }
        }
    } else if (restarting && !wasRestarting && !loading) {
        free(g_hostSave);
        g_hostSave = NULL;
        g_hostSaveLen = 0;

        if (GameState() == GS_PLAYING)
            MirrorHostNewGame();
    }

    wasLoading = loading;
    wasRestarting = restarting;
}

// -----------------------------------------------------------------------------
// INVITE
// -----------------------------------------------------------------------------

static uint8_t *g_rx;
static int g_rxLen;
static int g_rxGot;
static bool g_loadPending;
static uint32_t g_rxStartedAt;

bool g_saveIncoming;

bool GuestWaitingForSave()
{
    return g_saveIncoming || g_loadPending;
}

static void ResetReceive()
{
    free(g_rx);
    g_rx = NULL;

    g_rxLen = 0;
    g_rxGot = 0;
    g_rxStartedAt = 0;

    g_saveIncoming = false;
}

static void AbortReceive(const char *reason)
{
    Log("sauvegarde : transfert rejete (%s)", reason);
    ResetReceive();
}

// Writes to a temporary file, then replaces the cooperative save.
// The original save remains untouched if writing fails.
static bool WriteSaveAtomically(const uint8_t *data, int len)
{
    char path[MAX_PATH];
    char temp[MAX_PATH];

    SlotPath(COOP_SLOT, path, sizeof(path));

    int n = _snprintf(temp, sizeof(temp), "%s.vccoop.tmp", path);

    if (n < 0 || n >= (int)sizeof(temp))
        return false;

    FILE *f = fopen(temp, "wb");

    if (!f)
        return false;

    bool ok = fwrite(data, 1, (size_t)len, f) == (size_t)len;

    if (ok && fflush(f) != 0)
        ok = false;

    if (fclose(f) != 0)
        ok = false;

    if (!ok) {
        DeleteFileA(temp);
        return false;
    }

    // Same-directory replacement, avoiding a partially written destination.
    if (!MoveFileExA(
            temp,
            path,
            MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DeleteFileA(temp);
        return false;
    }

    return true;
}

void SaveShareOnReliable(int from, const uint8_t *d, int len)
{
    // This handler only runs on guests.
    if (g_cfg.host)
        return;

    if (!d || len < 1)
        return;

    // The host is player 0 in this protocol.
    // Never accept a save transfer from another guest.
    if (from != 0) {
        if (d[0] >= RL_SAVE_BEGIN && d[0] <= RL_SAVE_END)
            Log("securite : sauvegarde ignoree, expediteur %d non autorise", from);
        return;
    }

    switch (d[0]) {

    case RL_SAVE_BEGIN:
    {
        if (len != 5) {
            AbortReceive("debut mal forme");
            return;
        }

        int32_t declaredLen;
        memcpy(&declaredLen, d + 1, 4);

        ResetReceive();

        if (declaredLen <= 0 || declaredLen > MAX_SAVE_SIZE) {
            Log("securite : taille de sauvegarde refusee (%d)", declaredLen);
            return;
        }

        g_rx = (uint8_t *)malloc((size_t)declaredLen);

        if (!g_rx) {
            Log("sauvegarde : memoire insuffisante");
            return;
        }

        g_rxLen = declaredLen;
        g_rxGot = 0;
        g_rxStartedAt = GetTickCount();
        g_saveIncoming = true;

        Log("sauvegarde : reception de %d octets", g_rxLen);
        return;
    }

    case RL_SAVE_DATA:
    {
        if (len <= 5 || !g_rx || !g_saveIncoming) {
            AbortReceive("donnees inattendues");
            return;
        }

        if (GetTickCount() - g_rxStartedAt > SAVE_TIMEOUT_MS) {
            AbortReceive("delai depasse");
            return;
        }

        int32_t off;
        memcpy(&off, d + 1, 4);

        int n = len - 5;

        // Require strictly sequential, non-overlapping chunks.
        if (off < 0 || off != g_rxGot || n > CHUNK ||
            n > g_rxLen - g_rxGot) {
            AbortReceive("offset ou taille de bloc invalide");
            return;
        }

        memcpy(g_rx + g_rxGot, d + 5, (size_t)n);
        g_rxGot += n;

        return;
    }

    case RL_SAVE_END:
    {
        if (len != 5 || !g_rx || !g_saveIncoming) {
            AbortReceive("fin inattendue");
            return;
        }

        if (GetTickCount() - g_rxStartedAt > SAVE_TIMEOUT_MS) {
            AbortReceive("delai depasse");
            return;
        }

        uint32_t receivedSum;
        memcpy(&receivedSum, d + 1, 4);

        if (g_rxGot != g_rxLen) {
            AbortReceive("transfert incomplet");
            return;
        }

        if (Checksum(g_rx, g_rxLen) != receivedSum) {
            AbortReceive("checksum incorrect");
            return;
        }

        // Do not overwrite the existing save until the transfer is complete.
        g_saveIncoming = false;

        if (!WriteSaveAtomically(g_rx, g_rxLen)) {
            AbortReceive("ecriture ou remplacement impossible");
            return;
        }

        ResetReceive();

        PopulateSlotInfo();

        g_loadPending = true;

        Log("sauvegarde : recue et ecrite dans l'emplacement %d",
            COOP_SLOT + 1);

        return;
    }

    default:
        return;
    }
}

static void GuestLoad()
{
    // Discard transfers that never completed.
    if (g_saveIncoming && g_rxStartedAt &&
        GetTickCount() - g_rxStartedAt > SAVE_TIMEOUT_MS) {
        AbortReceive("transfert expire");
    }

    if (!g_loadPending)
        return;

    int state = GameState();

    if ((state == GS_FRONTEND || state == GS_PLAYING) && MenuActive()) {
        CurrSaveSlot() = COOP_SLOT;
        MenuRequestPage(12);

        g_loadPending = false;
        OverlayLoadedHostSave();
    }
    else if (state == GS_PLAYING && !MenuActive()) {
        *(bool *)(0x869630 + 0x12) = true;
    }
}

static void HostAutoLoad()
{
    static uint32_t atMenu;

    if (g_cfg.startSlot < 1 ||
        g_cfg.startSlot > 8 ||
        GameState() != GS_FRONTEND ||
        !MenuActive()) {
        atMenu = 0;
        return;
    }

    if (!atMenu) {
        atMenu = GetTickCount();
        return;
    }

    if (GetTickCount() - atMenu < 1500)
        return;

    CurrSaveSlot() = g_cfg.startSlot - 1;
    PopulateSlotInfo();
    MenuRequestPage(12);

    Log("sauvegarde : chargement de l'emplacement %d",
        g_cfg.startSlot);

    g_cfg.startSlot = -1;
}

void SaveShareFrame()
{
    if (g_cfg.host) {
        HostAutoLoad();
        HostWatchLoad();
    } else {
        GuestLoad();
    }
}
