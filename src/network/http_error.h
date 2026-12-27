// Turns libSceHttp result codes into a cause. Platform independent.
#pragma once

#include <cstdint>
#include <string>

namespace network {

enum class Cause { None, Dns, Connection, Timeout, Certificate, Tls, Other };

// `error` is the failing call's result; `ssl_error` and `ssl_detail` come from
// sceHttpsGetSslError and are 0 when unknown.
Cause classify(int error, int ssl_error, uint32_t ssl_detail);
const char* cause_text(Cause cause);
// What a failed request means for whoever wants to watch, or "" when there is nothing plain to say.
std::string plain_reason(int status, Cause cause);
// Names of the certificate checks that failed, or "" when `detail` is 0.
std::string certificate_detail(uint32_t detail);

}  // namespace network
