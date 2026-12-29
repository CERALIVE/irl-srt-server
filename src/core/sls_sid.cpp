#include "sls_sid.hpp"

#include <arpa/inet.h>
#include <cstring>
#include <srt/access_control.h>
#include <vector>

#include "SLSLog.hpp"
#include "common.hpp"
#include "util.hpp"

using std::string;

std::map<std::string, std::string> sls_parse_streamid(const char *sid)
{
    static const char stdhdr[] = "#!::";
    std::map<std::string, std::string> ret;
    if (!sid)
        return ret;

    if (strlen(sid) > 4 && memcmp(sid, stdhdr, 4) == 0)
    {
        std::vector<string> items;
        sls_split_string(sid + 4, ",", items);
        for (auto &i : items)
        {
            std::vector<string> kv;
            sls_split_string(i, "=", kv);
            if (kv.size() == 2)
                ret[sls_trim(kv.at(0))] = sls_trim(kv.at(1));
        }
    }
    else
    {
        std::vector<string> items;
        sls_split_string(sid, "/", items);
        if (items.size() >= 3)
        {
            ret["h"] = sls_trim(items.at(0));
            ret["sls_app"] = sls_trim(items.at(1));
            ret["r"] = sls_trim(items.at(2));
        }
    }
    return ret;
}

int sls_split_listener_streamid(const char *sid, char *domain, char *app, char *stream)
{
    char sid_copy[1024] = {0};
    strlcpy(sid_copy, sid ? sid : "", sizeof(sid_copy));
    memset(domain, 0, URL_MAX_LEN);
    memset(app, 0, URL_MAX_LEN);
    memset(stream, 0, URL_MAX_LEN);
    int part_count = 0;
    char *saveptr = nullptr;
    char *token = strtok_r(sid_copy, "/", &saveptr);
    if (token)
    {
        strlcpy(domain, token, URL_MAX_LEN);
        part_count++;
        token = strtok_r(nullptr, "/", &saveptr);
        if (token)
        {
            strlcpy(app, token, URL_MAX_LEN);
            part_count++;
            token = strtok_r(nullptr, "/", &saveptr);
            if (token)
            {
                strlcpy(stream, token, URL_MAX_LEN);
                part_count++;
            }
        }
    }

    const std::string trimmed_domain = sls_trim(domain);
    const std::string trimmed_app = sls_trim(app);
    const std::string trimmed_stream = sls_trim(stream);
    strlcpy(domain, trimmed_domain.c_str(), URL_MAX_LEN);
    strlcpy(app, trimmed_app.c_str(), URL_MAX_LEN);
    strlcpy(stream, trimmed_stream.c_str(), URL_MAX_LEN);
    return part_count;
}

std::string sls_canonical_sid_key(const std::string &streamid)
{
    if (streamid.empty())
        return streamid;
    std::map<std::string, std::string> kv = sls_parse_streamid(streamid.c_str());
    auto h = kv.find("h");
    auto a = kv.find("sls_app");
    auto r = kv.find("r");
    if (h == kv.end() || a == kv.end() || r == kv.end())
        return streamid;
    return h->second + "/" + a->second + "/" + r->second;
}

bool sls_validate_sid_format(const char *sid)
{
    if (!sid || sid[0] == '\0')
        return false;

    std::map<std::string, std::string> kv = sls_parse_streamid(sid);
    auto h = kv.find("h");
    auto a = kv.find("sls_app");
    auto r = kv.find("r");
    if (h == kv.end() || a == kv.end() || r == kv.end())
        return false;

    return sls_is_safe_name(h->second.c_str()) && sls_is_safe_name(a->second.c_str()) &&
           sls_is_safe_name(r->second.c_str());
}

static std::string numeric_peer(const sockaddr *peer, char (&ip)[INET6_ADDRSTRLEN])
{
    if (peer && peer->sa_family == AF_INET)
    {
        const auto *v4 = reinterpret_cast<const sockaddr_in *>(peer);
        if (inet_ntop(AF_INET, &v4->sin_addr, ip, sizeof(ip)))
            return fmt::format("{}:{}", ip, ntohs(v4->sin_port));
    }
    else if (peer && peer->sa_family == AF_INET6)
    {
        const auto *v6 = reinterpret_cast<const sockaddr_in6 *>(peer);
        if (inet_ntop(AF_INET6, &v6->sin6_addr, ip, sizeof(ip)))
            return fmt::format("[{}]:{}", ip, ntohs(v6->sin6_port));
    }
    return "unknown";
}

static int check_streamid(SRTSOCKET ns, const sockaddr *peer, const char *streamid)
{
    if (sls_validate_sid_format(streamid))
        return 0;

    srt_setrejectreason(ns, SRT_REJX_BAD_REQUEST);
    char ip[INET6_ADDRSTRLEN] = "unknown";
    const auto address = numeric_peer(peer, ip);
    SLS_MALFORMED_ID_LOG(ip, warn, "[listener] Malformed stream ID | peer={}", address);
    return -1;
}

int sls_publisher_listen_callback(void *, SRTSOCKET ns, int, const sockaddr *peer, const char *streamid)
{
    return check_streamid(ns, peer, streamid);
}

int sls_player_listen_callback(void *, SRTSOCKET ns, int, const sockaddr *peer, const char *streamid)
{
    return check_streamid(ns, peer, streamid);
}
