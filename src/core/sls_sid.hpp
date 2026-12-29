#pragma once

#include <map>
#include <string>

#include <srt/srt.h>

// Streamid parsing and handshake-time validation, factored out so the SRT
// listen callback (which runs before srt_accept, with no CSLSSrt instance
// yet) and the post-accept handler share one definition of a well-formed,
// safe publisher streamid.

// Parse an SRT publisher streamid into its key/value components. Handles
// both the "#!::h=..,sls_app=..,r=.." form and the bare "host/app/stream"
// form. Each value is trimmed of surrounding whitespace and newlines so a
// stray paste artifact does not change the resulting map key.
std::map<std::string, std::string> sls_parse_streamid(const char *sid);

// Split the bare domain/app/stream form used by the listener handler into
// URL_MAX_LEN-sized outputs. Returns the number of non-empty parts, capped at
// three, preserving the handler's existing trimming and extra-part behavior.
int sls_split_listener_streamid(const char *sid, char *domain, char *app, char *stream);

// True if the streamid is non-empty, parses, carries h / sls_app / r, and
// all three pass sls_is_safe_name. Mirrors the post-accept checks in
// SLSListenerHandler so the callback and the handler agree on "valid".
bool sls_validate_sid_format(const char *sid);

// Normalize either spelling to h/sls_app/r, preserving unparseable input.
std::string sls_canonical_sid_key(const std::string &streamid);

// Distinct listener identities, same format-only check on libsrt's receive thread.
int sls_publisher_listen_callback(void *opaque, SRTSOCKET ns, int hsversion, const sockaddr *peer,
                                  const char *streamid);
int sls_player_listen_callback(void *opaque, SRTSOCKET ns, int hsversion, const sockaddr *peer, const char *streamid);
