#include "network/http_error.h"

namespace network {
namespace {
constexpr uint32_t kNetwork = 0x80431063, kTimeout = 0x80431068, kSsl = 0x80431075;
constexpr uint32_t kCertificate = 0x80435060, kTlsFirst = 0x80435061, kTlsLast = 0x80435063;
// libSceSsl passes its own codes through libSceHttp. Seen on a PS4: 0x8095F00B
// wrong host, 0x8095F00C unknown CA, 0x8095F00D expired.
constexpr uint32_t kSslMask = 0xFFFFFF00, kSslLibrary = 0x8095F000;
constexpr uint32_t kDnsFirst = 0x80436001, kDnsLast = 0x8043600A;

// Bit values as published for the PS Vita's libhttp. 0x04, 0x08 and 0x20 were
// confirmed on a PS4; callers also print the raw number.
constexpr struct { uint32_t bit; const char* name; } kChecks[] = {
    {0x02, "invalid certificate"}, {0x04, "wrong host name"}, {0x08, "expired"},
    {0x10, "not yet valid"},       {0x20, "unknown CA"},
};
}  // namespace

Cause classify(int error, int ssl_error, uint32_t ssl_detail) {
    if (error >= 0) return Cause::None;
    const auto e = static_cast<uint32_t>(error), s = static_cast<uint32_t>(ssl_error);
    if (e >= kDnsFirst && e <= kDnsLast) return Cause::Dns;
    if (e == kTimeout) return Cause::Timeout;
    if (e == kCertificate || s == kCertificate) return Cause::Certificate;
    const bool tls = e == kSsl || (e & kSslMask) == kSslLibrary ||
                      (e >= kTlsFirst && e <= kTlsLast);
    if (tls && !certificate_detail(ssl_detail).empty()) return Cause::Certificate;
    if (tls) return Cause::Tls;
    if (e == kNetwork || (e & 0xFFFFFF00) == 0x80410100) return Cause::Connection;
    return Cause::Other;
}

const char* cause_text(Cause cause) {
    switch (cause) {
        case Cause::None: return "no error";
        case Cause::Dns: return "DNS: host name not resolved";
        case Cause::Connection: return "network: connection failed";
        case Cause::Timeout: return "network: timed out";
        case Cause::Certificate: return "CA: certificate rejected";
        case Cause::Tls: return "TLS: handshake failed";
        case Cause::Other: break;
    }
    return "other error";
}

std::string certificate_detail(uint32_t detail) {
    std::string text;
    for (const auto& check : kChecks)
        if (detail & check.bit) text += (text.empty() ? "" : ", ") + std::string(check.name);
    return text;
}

}  // namespace network
