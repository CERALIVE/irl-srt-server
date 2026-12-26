
/**
 * The MIT License (MIT)
 *
 * Copyright (c) 2019-2020 Edward.Wu
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy of
 * this software and associated documentation files (the "Software"), to deal in
 * the Software without restriction, including without limitation the rights to
 * use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies of
 * the Software, and to permit persons to whom the Software is furnished to do so,
 * subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in all
 * copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY, FITNESS
 * FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR
 * COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER
 * IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN
 * CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
 */

#pragma once

#include <atomic>
#include <vector>
#include <memory>

#include "SLSRole.hpp"
#include "SLSRoleList.hpp"
#include "SLSMapPublisher.hpp"

/**
 * sls_conf_app_t
 */
SLS_CONF_DYNAMIC_DECLARE_BEGIN(app)
char app_player[STR_MAX_LEN];
char app_publisher[STR_MAX_LEN];
int publisher_exit_delay;
int max_input_bitrate_kbps;
int max_input_bitrate_violation_timeout;
int max_input_bitrate_spike_tolerance;
int max_players_per_stream;
sls_ip_acl_t ip_actions;
int push_destination_max;
// Allow flags: default false (memset 0) means deny, which is the safe default.
// Operators must explicitly opt in to push to private/self addresses.
bool push_destination_allow_internal;
bool push_destination_allow_self;
char push_destination_allow_schemes[STR_MAX_LEN];
int push_destination_max_url_len;
// Read in-band SMPTE timecode (H.264 pic_timing / HEVC time_code SEI) out of
// publishers on this app and surface it in /stats. Off by default: it is
// per-frame work that only pays off for encoders that actually emit timecode.
bool timecode_sei;
SLS_CONF_DYNAMIC_DECLARE_END

/**
 * app cmd declare
 */
SLS_CONF_CMD_DYNAMIC_DECLARE_BEGIN(app)
SLS_SET_CONF(app, string, app_player, "live", 1, STR_MAX_LEN - 1),
    SLS_SET_CONF(app, string, app_publisher, "uplive", 1, STR_MAX_LEN - 1),
    SLS_SET_CONF(app, int, publisher_exit_delay, "delay exit time, unit second.", 1, 300),
    SLS_SET_CONF(app, int, max_input_bitrate_kbps, "Maximum input bitrate in kbps (0=unlimited)", 0, 1000000),
    SLS_SET_CONF(app, int, max_input_bitrate_violation_timeout,
                 "Timeout in seconds before disconnecting violating streams", 1, 300),
    SLS_SET_CONF(app, int, max_input_bitrate_spike_tolerance,
                 "Spike tolerance as percentage above limit before violation starts (e.g. 120 = 1.2x)", 100, 500),
    SLS_SET_CONF(app, int, max_players_per_stream, "maximum number of players per stream", -1, 10000),
    SLS_SET_CONF2(app, ipset, ip_actions, allow, "allow address(es) to play/publish a stream", 1, 256),
    SLS_SET_CONF2(app, ipset, ip_actions, deny, "deny address(es) from playing/publishing a stream", 1, 256),
    SLS_SET_CONF(app, int, push_destination_max, "max push destinations per stream from webhook (0=disabled)", 0, 16),
    SLS_SET_CONF(app, bool, push_destination_allow_internal,
                 "allow push destinations resolving to loopback/RFC1918/link-local/ULA (default: deny)", 0, 0),
    SLS_SET_CONF(app, bool, push_destination_allow_self,
                 "allow push destinations resolving to this server's bind addresses (default: deny)", 0, 0),
    SLS_SET_CONF(app, string, push_destination_allow_schemes,
                 "whitespace-separated allowed URI schemes for push destinations (default: srt)", 0, STR_MAX_LEN - 1),
    SLS_SET_CONF(app, int, push_destination_max_url_len, "maximum length of a push destination URL (0=default 1024)", 0,
                 4096),
    SLS_SET_CONF(app, bool, timecode_sei,
                 "read in-band SMPTE timecode from video SEI and report it in /stats (default: off)", 0, 0),
    SLS_CONF_CMD_DYNAMIC_DECLARE_END

    /**
     * CSLSPublisher
     */
    class CSLSPusherManager;
struct SLS_RELAY_INFO;

class CSLSPublisher final : public CSLSRole
{
public:
    CSLSPublisher();
    virtual ~CSLSPublisher() override;

    void set_map_publisher(CSLSMapPublisher *publisher);

    // Listener handler wires these so the publisher can spin up its own
    // CSLSPusherManager once the publish auth webhook returns push URLs.
    void set_role_list(CSLSRoleList *list)
    {
        m_role_list = list;
    }
    void set_listen_port(int port)
    {
        m_listen_port = port;
    }

    virtual int init() override;
    virtual int uninit() override;

    virtual int handler() override;
    // A publisher that connects and then sends nothing never reaches handler(),
    // so a pending server-level authorization would sit unresolved forever.
    // The worker tick advances it regardless of media arrival.
    void on_worker_tick() override;
    // Turns on in-band timecode scanning for this publisher's stream once
    // its ring exists, if the app opted in.
    void on_map_data_set() override;
    // A live external broadcaster is shielded from takeover by a not-yet-proven
    // newcomer; see CSLSRole::is_takeover_protected and the listener handler.
    bool is_takeover_protected() const override
    {
        return true;
    }

    // At the peer's goodbye libsrt still holds the media of the last latency
    // window. The role stays until each packet was read when it is due.
    bool drain_after_goodbye() override;

    // The next three are for the listener, on behalf of a publisher that wants
    // this one's stream. Any thread.
    //
    // Whether this role's connection is over, also when its worker has not
    // noticed yet.
    bool has_peer_left();
    // Gives the stream and its ring to one successor, once this role will not
    // write to the ring again. False until then.
    bool hand_over_stream();
    void cut_drain() override;
    int held_packets() const override
    {
        return m_drain_cut.load(std::memory_order_relaxed) ? 0 : m_held_packets.load(std::memory_order_relaxed);
    }

    // Asks libsrt how much a departed peer left behind. Only for the thread
    // that owns the role.
    int count_held_packets();

private:
    // DRAINING: held media is still being read. DRAINED: the ring stays for a
    // moment for its readers, or for a successor. The owning worker moves the
    // state forward; only the listener sets HANDED_OVER.
    enum class Drain
    {
        LIVE,
        DRAINING,
        DRAINED,
        HANDED_OVER,
        CLOSED
    };
    std::atomic<Drain> m_drain{Drain::LIVE};
    std::atomic<bool> m_drain_cut{false};
    std::atomic<int> m_held_packets{0};
    int64_t m_drain_deadline_ms = 0;
    int64_t m_ring_release_ms = 0;
    void read_held_media();

    // Spawns a CSLSPusherManager carrying the URLs in m_push_urls. Called
    // once per publisher lifetime, lazily after the webhook response.
    void try_spawn_dynamic_pusher();

    CSLSMapPublisher *m_map_publisher;
    CSLSRoleList *m_role_list = nullptr;
    int m_listen_port = 0;
    // Declaration order is no longer load-bearing: the manager holds its own
    // shared_ptr to the SRI, so the config outlives the manager regardless of
    // which member is destroyed first.
    // shared_ptr, not unique_ptr: the worker reconnect queue and this
    // manager's child relays hold weak_ptrs to it, so releasing it here must
    // be observable to them rather than silently invalidating raw pointers.
    std::shared_ptr<CSLSPusherManager> m_dynamic_pusher_manager;
    // shared_ptr: handed to the pusher manager, which keeps it alive for its
    // own lifetime. The manager can briefly outlive this publisher (a worker
    // may be mid-reconnect holding a locked shared_ptr to it), and it derefs
    // m_sri throughout -- a unique_ptr here would free the config underneath it.
    std::shared_ptr<SLS_RELAY_INFO> m_dynamic_pusher_sri;
};
