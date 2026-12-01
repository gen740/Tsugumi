// The listener's relay of one job's binary cache file requests to its host.
#pragma once

#include "tsugumi/rpc/peer_tls.hh"

namespace tsugumi::workerd {

// Forwards the invocation's CacheFile requests from `channel` over the host's
// connection, with the bytes each upload or download carries, until the
// channel closes or `stopping_fd` becomes readable.
auto relay_cache_files(int channel, int stopping_fd, peer_tls::Stream& tls)
    -> void;

}  // namespace tsugumi::workerd
