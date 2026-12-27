#pragma once

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

// Live SRT stats for one player, written by the player's own worker thread
// (CSLSRole::sample_viewer_snd_drops, about once a second) and read by /stats.
// The /stats thread must never touch a player's SRT socket, because the
// worker can free it at any moment. It only reads these atomics.
struct PlayerStatsSnapshot
{
    // Worker-only, one history per counter per session. The pinned SRT
    // bytesWithHdr keeps payload bytes but loses 16 + 8 + 20 header bytes
    // per packet when its uint32_t packet count wraps.
    struct HeaderHistory
    {
        uint32_t previous = 0;
        uint64_t correction = 0;

        uint64_t restore(uint64_t bytes, uint32_t packets)
        {
            if (packets < previous)
                correction += (1ULL << 32) * 44;
            previous = packets;
            return bytes + correction;
        }
    };
    HeaderHistory sent_headers;
    HeaderHistory retrans_headers;

    std::atomic<double> rtt_ms{0};
    std::atomic<double> mbps_send_rate{0};
    std::atomic<int64_t> pkt_snd_drop_total{0};
    std::atomic<int64_t> pkt_retrans_total{0};
    std::atomic<uint64_t> byte_sent_total{0};
    std::atomic<uint64_t> byte_retrans_total{0};
    // Set by the worker when it tears the player's socket down, so the
    // registry stops counting the player before the role itself is freed.
    std::atomic<bool> closed{false};
    // Set by /disconnect-player (CSLSPlayerRegistry::request_kick). The thread
    // that owns the player (its worker, or the listener while authorization is
    // pending) reads it and does the teardown itself; the HTTP thread never
    // touches the role or its socket.
    std::atomic<bool> kick_requested{false};
};

struct PlayerRegistration
{
    // The player's publisher map key ("<app_uplive>/<stream>"). This is the
    // key after player-key resolution and uses the configured publisher
    // domain and app, so it matches the publisher's own map key.
    std::string stream_key;
    // Process-wide unique id of this player session (sls_next_player_session_id).
    // Two SRT sessions sharing one peer ip:port still get distinct ids.
    uint64_t session_id = 0;
    // Peer address as SLS reports it, for the per-peer pending cap.
    std::string peer_ip;
    // False while the on_event_url authorization is pending. Only authorized
    // players count against max_players_per_stream.
    bool authorized = false;
    // Skips the pending caps (loopback peers by default).
    bool pending_cap_exempt = false;
    std::string client_id;
    // Empty when the player connected without a player key.
    std::string player_key_id;
    int64_t connected_at_ms = 0;
    int latency_ms = 0;
    // Expires when the role is freed. Held as void so the registry does not
    // depend on CSLSRole and stays unit-testable.
    std::weak_ptr<void> liveness;
    std::shared_ptr<PlayerStatsSnapshot> snapshot;
};

struct PlayerView
{
    uint64_t session_id = 0;
    std::string client_id;
    std::string player_key_id;
    int64_t uptime_s = 0;
    int latency_ms = 0;
    double rtt_ms = 0;
    double mbps_send_rate = 0;
    int64_t pkt_snd_drop_total = 0;
    int64_t pkt_retrans_total = 0;
    uint64_t byte_sent_total = 0;
    uint64_t byte_retrans_total = 0;
};

// The players currently attached to each stream. Before this registry
// existed, player counts came from CSLSRoleList. That list is only the
// handoff queue between listener and worker, so a player dropped out of it
// as soon as a worker adopted it, and max_players_per_stream only ever
// counted players still waiting to be adopted.
//
// Limits applied by CSLSPlayerRegistry::admit. A value <= 0 means unlimited.
struct PlayerAdmissionLimits
{
    int max_authorized = 0;         // max_players_per_stream (or its per-key override)
    int max_pending_per_stream = 0; // player_pending_max_per_stream
    int max_pending_per_peer = 0;   // player_pending_max_per_ip
};

enum class PlayerAdmission
{
    ADMITTED,
    PLAYER_LIMIT,         // the stream already has max_authorized authorized players
    STREAM_PENDING_LIMIT, // the stream already has max_pending_per_stream pending players
    PEER_PENDING_LIMIT,   // the peer already has max_pending_per_peer pending players
    GONE                  // authorize(): no live registration has that session
};

const char *sls_player_admission_reason(PlayerAdmission result);

// One registry per server block, owned by CSLSManager next to that server's
// CSLSMapPublisher. The listener thread adds players and /stats reads them,
// so every access takes the mutex.
class CSLSPlayerRegistry
{
public:
    void add(PlayerRegistration registration);
    // Every live player of the stream, pending or authorized.
    int count(const std::string &stream_key);
    int count_authorized(const std::string &stream_key);
    int count_pending(const std::string &stream_key);
    std::vector<PlayerView> list(const std::string &stream_key, int64_t now_ms);

    // Registers a player if the limits allow it, atomically with the check.
    // An authorized registration is checked against max_authorized; a pending
    // one is also refused while the stream is already at max_authorized, and
    // is checked against the pending caps unless pending_cap_exempt is set.
    PlayerAdmission admit(PlayerRegistration registration, const PlayerAdmissionLimits &limits);

    // Marks a pending player authorized if the stream has room for one more
    // authorized player, atomically with the check. The caller tears the
    // player down on anything but ADMITTED.
    PlayerAdmission authorize(const std::string &stream_key, uint64_t session_id, int max_authorized);

    // Flags the live player with exactly this stream and session for teardown
    // by its owning thread. Returns false when no live registration matches.
    bool request_kick(const std::string &stream_key, uint64_t session_id);

private:
    // Drops closed and freed players. Caller holds m_mutex.
    void prune_locked(const std::string &stream_key);
    static bool is_live(const PlayerRegistration &player);

    std::mutex m_mutex;
    std::unordered_map<std::string, std::vector<PlayerRegistration>> m_players;
};

// A stable identifier for a peer IP that does not reveal the IP. It is an
// HMAC keyed with a random secret generated once per process. The whole IPv4
// space is small enough to brute-force a plain hash, and the secret prevents
// that. The same address gets the same id until SLS restarts. 16 hex chars.
std::string sls_player_client_id(const std::string &peer_ip);

// A new player session id: process-wide, monotonically increasing from 1 and
// never reused, including across SIGHUP reloads (each reload builds a new
// manager and registry, but they all draw from this one counter).
uint64_t sls_next_player_session_id();

// This process's boot epoch: 16 lowercase hex characters drawn once from the
// CSPRNG at startup. Session ids start again at 1 when SLS restarts, so a
// player is identified by (boot epoch, stream, session id): player hooks
// carry it as boot_epoch, /stats as bootEpoch, and /disconnect-player
// requires it, so a kick meant for an earlier boot never reaches a session of
// this one that reused the number.
const std::string &sls_boot_epoch();
// True for exactly 16 lowercase hex characters.
bool sls_valid_boot_epoch(const std::string &text);

// True for 127.0.0.0/8, ::1 and their IPv4-mapped forms.
bool sls_is_loopback_peer(const std::string &peer_ip);

// Players a listener holds while their on_event_url verdict is pending. An
// internal reader (a loopback peer while player_pending_count_loopback is 0,
// or one whose player key the resolver answered with {"reserved": true}, as
// hosted and preview readers are) draws on its own budget, so a flood of
// public pending players can never refuse it.
constexpr size_t SLS_MAX_PUBLIC_PENDING_PLAYERS = 1024;
constexpr size_t SLS_MAX_INTERNAL_PENDING_PLAYERS = 256;
bool sls_pending_player_room(bool internal, size_t public_pending, size_t internal_pending);

// A resolver-reserved key grants internal pending capacity to the peer that
// presents it, and only while that key holds fewer than
// SLS_MAX_RESERVED_GRANTS_PER_KEY grants and the peer fewer than
// SLS_MAX_RESERVED_GRANTS_PER_PEER. Past either cap the reader is public, so a
// copied hosted or preview key cannot claim the internal budget before the
// webhook binds the key to its source address and refuses the copy.
constexpr size_t SLS_MAX_RESERVED_GRANTS_PER_KEY = 1;
constexpr size_t SLS_MAX_RESERVED_GRANTS_PER_PEER = 4;
bool sls_reserved_grant_allowed(size_t key_grants, size_t peer_grants);

// The player-key cache and in-flight lookups are keyed by key and peer
// address: the resolver sends internal_class and bound_peer only to the bound
// peer, so one peer's answer must never stand for another's. The address is
// read without an IPv4-mapped "::ffff:" prefix.
std::string sls_player_key_cache_key(const std::string &key, const std::string &peer_ip);

// True when the resolver classed the key internal ("h" or "p") and verified it
// is bound to this peer: bound_peer equals peer_ip, both read without an
// IPv4-mapped "::ffff:" prefix. Anything else is a public reader.
bool sls_verified_internal(const std::string &internal_class, const std::string &bound_peer,
                           const std::string &peer_ip);

// Identifies which player key a player used, without exposing the key. It is
// an unsalted SHA-256, so the service that issued the keys can compute the
// same id and match a player to the key's owner. Player keys are
// high-entropy tokens, so the hash cannot be reversed. 16 hex chars.
std::string sls_player_key_id(const std::string &player_key);
