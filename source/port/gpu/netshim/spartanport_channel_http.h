// SPDX-License-Identifier: GPL-2.0-or-later
// spartanport: web requests to our server carry the account's token, so they check its key as signing in does.
#pragma once
#include <httplib.h>
#include "spartanport_channel.h"

namespace SpartanNet {
// url: the address client was made with. Any other https address keeps the usual check.
inline void CheckServerKey(httplib::Client& client, const std::string& url) {
    if (!IsSecureWebServer(url)) return;
    client.enable_server_certificate_verification(false); // the lines below always decide
    client.set_session_verifier([url](httplib::tls::session_t session) {
        return HasServerKey(url, static_cast<ssl_st*>(session)) ? httplib::SSLVerifierResponse::CertificateAccepted
                                                           : httplib::SSLVerifierResponse::CertificateRejected;
    });
}
} // namespace SpartanNet
