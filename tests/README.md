# Native dual-stack publisher audit [PARTIAL]

`test_dualstack_publisher.cpp` exercises the actual `CSLSListener` over native
SRT sockets, with the real config parser, ACL matcher, peer normalization,
publisher map and handoff list. It covers exact IPv6 allow/deny, wildcard
allow/deny, mapped IPv4 allow/deny, and family isolation in both directions.
The transport handshake succeeds and attempts publisher data before the
application ACL runs. Denials must create zero publisher/handoff entries;
a transport handshake failure cannot count as application authorization denial.

The test owns its listener through the existing `start()` handoff lifecycle,
registers socket readiness before connecting, uses an ephemeral local port,
and cleans up its config, sockets, roles and configuration tree. It creates
no namespaces, containers, provider resources or traffic generators.

With the Dockerfile/CI's exact CERALIVE libsrt pin installed:

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug -DSLS_BUILD_TESTS=ON
cmake --build build -j2
ctest --test-dir build --output-on-failure -R '^dualstack_publisher$'
```

The normal `ctest --test-dir build --output-on-failure` gate includes this
audit. Keep the existing parser and IPv4 cases. No server source change or
new image/release is implied.

These are source/runtime observations, not qualification of a signed SLS
artifact or of a full receiver-to-SLS media bond. The integrated lab still
needs attributable IPv4, IPv6, mixed, surviving-member and family-change
legs with at least 60 fresh decoded frames each, plus independent admission
negatives with zero unauthorized fresh decoded frames. Key revocation,
suspension, central-admission outage and control-listener certificate/source
denials require their actual native boundaries; ACL denial is not a substitute.
Real phone applications, device start paths and carriers remain unverified
unless exercised. Keep the AAAA gate closed during collector preparation.
