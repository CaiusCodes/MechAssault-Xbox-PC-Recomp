// The certificate authorities a wss:// signalling server's certificate must chain to.
#pragma once

#include <string>

namespace online {

// PEM text of the system's root certificates (Windows' root store, which Wine fills from the Linux
// host's; or the Linux CA bundle) plus the roots Cloudflare's certificates chain to
// (cloudflare_roots.inc), so a PC whose store lacks one still connects. Made once, then reused.
const std::string &TrustedRoots();

} // namespace online
