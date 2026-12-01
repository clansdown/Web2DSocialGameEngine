#pragma once
// Web Push endpoint admission policy. Web Push has no endpoint registry or
// attestation, so this class enforces the only reliable boundary available to a
// multi-tenant server: public HTTPS egress with DNS pinning. A configurable
// standard-domain list is used by the dispatcher for rate-limit exemption only;
// every endpoint, including a standard one, still passes the SSRF checks here.
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace chat {

enum class push_endpoint_error {
    none,
    empty,
    too_long,
    invalid_url,
    scheme_not_allowed,
    port_not_allowed,
    userinfo_not_allowed,
    fragment_not_allowed,
    missing_path,
    ip_literal_not_allowed,
    private_address,
    dns_failure
};

std::string push_endpoint_error_name(push_endpoint_error error);

struct push_endpoint_info {
    std::string endpoint;
    std::string scheme;
    std::string host;
    std::string domain;
    int port = 443;
    std::string resolved_ip;
    std::string audience;
    bool test_endpoint = false;
    bool standard_domain = false;
};

struct push_endpoint_policy_config {
    std::vector<std::string> standard_push_domains;
    bool allow_insecure_test_endpoints = false;
    std::size_t endpoint_max_length = 4096;
};

// Returns the built-in standard browser push domains. These are rate-limit
// exemptions, not an admission allowlist.
std::vector<std::string> default_standard_push_domains();

class push_endpoint_policy {
public:
    push_endpoint_policy();

    void configure(push_endpoint_policy_config config);
    push_endpoint_policy_config config() const;

    // Parses, resolves, and classifies an endpoint. Returns nullopt and sets
    // `error` when the endpoint is malformed or unsafe. A DNS failure is
    // temporary; every other error is permanent for that endpoint string.
    std::optional<push_endpoint_info> validate(const std::string& endpoint,
                                               push_endpoint_error& error) const;

    bool is_standard_domain(const std::string& host) const;

    // Exposed for the focused policy test. `ip` must be a literal address.
    static bool is_public_ip_literal(const std::string& ip);

private:
    struct dns_cache_entry {
        std::string resolved_ip;
        push_endpoint_error error = push_endpoint_error::none;
        int64_t expires_at_ms = 0;
    };

    mutable std::mutex mutex_;
    mutable std::mutex dns_mutex_;
    mutable std::unordered_map<std::string, dns_cache_entry> dns_cache_;
    push_endpoint_policy_config config_;
};

}  // namespace chat
