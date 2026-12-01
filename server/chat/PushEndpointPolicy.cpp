#include "chat/PushEndpointPolicy.hpp"

#include <curl/curl.h>

#include <arpa/inet.h>
#include <netdb.h>
#include <sys/socket.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

namespace chat {

namespace {

std::string to_lower_ascii(std::string value) {
    for (char& c : value) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return value;
}

std::string strip_ipv6_brackets(const std::string& host) {
    if (host.size() >= 2 && host.front() == '[' && host.back() == ']') {
        return host.substr(1, host.size() - 2);
    }
    return host;
}

std::string normalize_host(std::string host) {
    host = strip_ipv6_brackets(host);
    host = to_lower_ascii(host);
    while (!host.empty() && host.back() == '.') host.pop_back();
    return host;
}

bool looks_like_ipv6_literal(const std::string& host) {
    // The URL parser may return the address without brackets. A colon is enough
    // to route to inet_pton; hostnames cannot contain ':'.
    return host.find(':') != std::string::npos;
}

bool ipv4_in_range(uint32_t address, uint32_t network, int prefix) {
    if (prefix <= 0) return true;
    if (prefix >= 32) return address == network;
    const uint32_t mask = 0xFFFFFFFFu << (32 - prefix);
    return (address & mask) == (network & mask);
}

bool ipv4_is_public(const in_addr& address) {
    const uint32_t value = ntohl(address.s_addr);
    // Unspecified, private, loopback, link-local, shared, documentation,
    // benchmarking, multicast, reserved, and broadcast.
    static const struct {
        uint32_t network;
        int prefix;
    } blocked[] = {
        {0x00000000u, 8},   // 0.0.0.0/8
        {0x0A000000u, 8},   // 10.0.0.0/8
        {0x64400000u, 10},  // 100.64.0.0/10
        {0x7F000000u, 8},   // 127.0.0.0/8
        {0xA9FE0000u, 16},  // 169.254.0.0/16
        {0xAC100000u, 12},  // 172.16.0.0/12
        {0xC0000000u, 24},  // 192.0.0.0/24
        {0xC0000200u, 24},  // 192.0.2.0/24
        {0xC0A80000u, 16},  // 192.168.0.0/16
        {0xC6120000u, 15},  // 198.18.0.0/15
        {0xC6336400u, 24},  // 198.51.100.0/24
        {0xCB007100u, 24},  // 203.0.113.0/24
        {0xE0000000u, 4},   // 224.0.0.0/4
        {0xF0000000u, 4},   // 240.0.0.0/4
    };
    for (const auto& range : blocked) {
        if (ipv4_in_range(value, range.network, range.prefix)) return false;
    }
    return true;
}

bool ipv6_is_public(const in6_addr& address) {
    if (IN6_IS_ADDR_UNSPECIFIED(&address) || IN6_IS_ADDR_LOOPBACK(&address) ||
        IN6_IS_ADDR_MULTICAST(&address) || IN6_IS_ADDR_LINKLOCAL(&address) ||
        IN6_IS_ADDR_SITELOCAL(&address)) {
        return false;
    }

    // fc00::/7 unique-local.
    if ((address.s6_addr[0] & 0xFE) == 0xFC) return false;
    // 2001:db8::/32 documentation.
    if (address.s6_addr[0] == 0x20 && address.s6_addr[1] == 0x01 &&
        address.s6_addr[2] == 0x0D && address.s6_addr[3] == 0xB8) {
        return false;
    }
    // 64:ff9b::/96 NAT64 and other well-known translation prefixes are not
    // needed for browser push; reject them rather than risk a private target.
    if (address.s6_addr[0] == 0x00 && address.s6_addr[1] == 0x64 &&
        address.s6_addr[2] == 0xFF && address.s6_addr[3] == 0x9B) {
        return false;
    }

    // IPv4-mapped ::ffff:0:0/96: classify the embedded address.
    bool v4_mapped = true;
    for (int i = 0; i < 10; ++i) {
        if (address.s6_addr[i] != 0) {
            v4_mapped = false;
            break;
        }
    }
    if (v4_mapped && address.s6_addr[10] == 0xFF && address.s6_addr[11] == 0xFF) {
        in_addr embedded{};
        std::memcpy(&embedded.s_addr, address.s6_addr + 12, 4);
        return ipv4_is_public(embedded);
    }
    return true;
}

bool is_ipv4_literal(const std::string& host, in_addr& out) {
    return inet_pton(AF_INET, host.c_str(), &out) == 1;
}

bool is_ipv6_literal(const std::string& host, in6_addr& out) {
    return inet_pton(AF_INET6, host.c_str(), &out) == 1;
}

bool ip_is_public(const std::string& address) {
    in_addr v4{};
    if (inet_pton(AF_INET, address.c_str(), &v4) == 1) return ipv4_is_public(v4);
    in6_addr v6{};
    if (inet_pton(AF_INET6, address.c_str(), &v6) == 1) return ipv6_is_public(v6);
    return false;
}

std::string host_for_url(const std::string& host) {
    if (looks_like_ipv6_literal(host)) return "[" + host + "]";
    return host;
}

std::string make_audience(const std::string& scheme, const std::string& host, int port) {
    const bool default_port = (scheme == "https" && port == 443) ||
                              (scheme == "http" && port == 80);
    std::string value = scheme + "://" + host_for_url(host);
    if (!default_port) value += ":" + std::to_string(port);
    return value;
}

std::string make_canonical_endpoint(const std::string& scheme,
                                    const std::string& host, int port,
                                    const std::string& path,
                                    const std::string& query, bool has_query) {
    std::string value = make_audience(scheme, host, port) + path;
    if (has_query) value += "?" + query;
    return value;
}

bool matches_domain_suffix(const std::string& host, const std::string& pattern) {
    if (pattern.empty()) return false;
    if (pattern.size() > 2 && pattern[0] == '*' && pattern[1] == '.') {
        const std::string base = pattern.substr(2);
        if (host == base) return true;
        if (host.size() <= base.size()) return false;
        const std::size_t offset = host.size() - base.size();
        return host.compare(offset, base.size(), base) == 0 &&
               host[offset - 1] == '.';
    }
    return host == pattern;
}

int64_t now_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
}

bool read_url_part(CURLU* url, CURLUPart part, std::string& out) {
    char* value = nullptr;
    const CURLUcode code = curl_url_get(url, part, &value, 0);
    if (code != CURLUE_OK || value == nullptr) return false;
    out = value;
    curl_free(value);
    return true;
}

}  // namespace

std::string push_endpoint_error_name(push_endpoint_error error) {
    switch (error) {
        case push_endpoint_error::none: return "none";
        case push_endpoint_error::empty: return "empty";
        case push_endpoint_error::too_long: return "too_long";
        case push_endpoint_error::invalid_url: return "invalid_url";
        case push_endpoint_error::scheme_not_allowed: return "scheme_not_allowed";
        case push_endpoint_error::port_not_allowed: return "port_not_allowed";
        case push_endpoint_error::userinfo_not_allowed: return "userinfo_not_allowed";
        case push_endpoint_error::fragment_not_allowed: return "fragment_not_allowed";
        case push_endpoint_error::missing_path: return "missing_path";
        case push_endpoint_error::ip_literal_not_allowed: return "ip_literal_not_allowed";
        case push_endpoint_error::private_address: return "private_address";
        case push_endpoint_error::dns_failure: return "dns_failure";
    }
    return "unknown";
}

std::vector<std::string> default_standard_push_domains() {
    return {
        "fcm.googleapis.com",
        "android.googleapis.com",
        "jmt17.google.com",
        "updates.push.services.mozilla.com",
        "push.services.mozilla.com",
        "updates-autopush.stage.mozaws.net",
        "updates-autopush.dev.mozaws.net",
        "*.notify.windows.com",
        "*.push.apple.com",
    };
}

push_endpoint_policy::push_endpoint_policy() {
    config_.standard_push_domains = default_standard_push_domains();
}

void push_endpoint_policy::configure(push_endpoint_policy_config config) {
    std::lock_guard<std::mutex> lock(mutex_);
    config_ = std::move(config);
    if (config_.standard_push_domains.empty()) {
        config_.standard_push_domains = default_standard_push_domains();
    }
    for (std::string& pattern : config_.standard_push_domains) {
        pattern = to_lower_ascii(pattern);
        while (!pattern.empty() && pattern.back() == '.') pattern.pop_back();
    }
    std::sort(config_.standard_push_domains.begin(), config_.standard_push_domains.end());
    config_.standard_push_domains.erase(
        std::unique(config_.standard_push_domains.begin(), config_.standard_push_domains.end()),
        config_.standard_push_domains.end());
}

push_endpoint_policy_config push_endpoint_policy::config() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return config_;
}

bool push_endpoint_policy::is_standard_domain(const std::string& host) const {
    const std::string normalized = normalize_host(host);
    std::lock_guard<std::mutex> lock(mutex_);
    for (const auto& pattern : config_.standard_push_domains) {
        if (matches_domain_suffix(normalized, pattern)) return true;
    }
    return false;
}

bool push_endpoint_policy::is_public_ip_literal(const std::string& ip) {
    const std::string normalized = normalize_host(ip);
    return ip_is_public(normalized);
}

std::optional<push_endpoint_info> push_endpoint_policy::validate(
    const std::string& endpoint, push_endpoint_error& error) const {
    error = push_endpoint_error::none;

    const push_endpoint_policy_config policy = config();
    if (endpoint.empty()) {
        error = push_endpoint_error::empty;
        return std::nullopt;
    }
    if (endpoint.size() > policy.endpoint_max_length) {
        error = push_endpoint_error::too_long;
        return std::nullopt;
    }
    if (endpoint.find('#') != std::string::npos) {
        error = push_endpoint_error::fragment_not_allowed;
        return std::nullopt;
    }

    CURLU* url = curl_url();
    if (!url) {
        error = push_endpoint_error::invalid_url;
        return std::nullopt;
    }
    const CURLUcode set_code = curl_url_set(url, CURLUPART_URL, endpoint.c_str(), 0);
    if (set_code != CURLUE_OK) {
        curl_url_cleanup(url);
        error = push_endpoint_error::invalid_url;
        return std::nullopt;
    }

    push_endpoint_info info;
    info.endpoint = endpoint;
    std::string scheme;
    std::string host;
    std::string port_text;
    std::string user;
    std::string password;
    std::string path;
    std::string query;

    const bool has_scheme = read_url_part(url, CURLUPART_SCHEME, scheme);
    const bool has_host = read_url_part(url, CURLUPART_HOST, host);
    const bool has_port = read_url_part(url, CURLUPART_PORT, port_text);
    const bool has_user = read_url_part(url, CURLUPART_USER, user);
    const bool has_password = read_url_part(url, CURLUPART_PASSWORD, password);
    const bool has_path = read_url_part(url, CURLUPART_PATH, path);
    const bool has_query = read_url_part(url, CURLUPART_QUERY, query);
    curl_url_cleanup(url);

    if (!has_scheme || !has_host || host.empty()) {
        error = push_endpoint_error::invalid_url;
        return std::nullopt;
    }
    if (has_user || has_password) {
        error = push_endpoint_error::userinfo_not_allowed;
        return std::nullopt;
    }
    if (!has_path || path.empty()) {
        error = push_endpoint_error::missing_path;
        return std::nullopt;
    }

    scheme = to_lower_ascii(scheme);
    host = normalize_host(host);
    info.scheme = scheme;
    info.host = host;
    info.domain = host;

    int port = 0;
    if (has_port && !port_text.empty()) {
        try {
            port = std::stoi(port_text);
        } catch (...) {
            error = push_endpoint_error::port_not_allowed;
            return std::nullopt;
        }
    } else {
        port = (scheme == "http") ? 80 : 443;
    }
    if (port <= 0 || port > 65535) {
        error = push_endpoint_error::port_not_allowed;
        return std::nullopt;
    }
    info.port = port;

    in_addr v4{};
    in6_addr v6{};
    const bool is_v4 = is_ipv4_literal(host, v4);
    const bool is_v6 = is_ipv6_literal(host, v6);
    const bool is_literal = is_v4 || is_v6;

    if (policy.allow_insecure_test_endpoints && scheme == "http" &&
        ((is_v4 && ntohl(v4.s_addr) == 0x7F000001u) ||
         (is_v6 && IN6_IS_ADDR_LOOPBACK(&v6)))) {
        info.test_endpoint = true;
        info.resolved_ip = is_v4 ? "127.0.0.1" : "::1";
        info.audience = make_audience(scheme, host, port);
        info.endpoint = make_canonical_endpoint(scheme, host, port, path, query,
                                                has_query);
        info.standard_domain = false;
        return info;
    }

    if (scheme != "https") {
        error = push_endpoint_error::scheme_not_allowed;
        return std::nullopt;
    }
    if (port != 443) {
        error = push_endpoint_error::port_not_allowed;
        return std::nullopt;
    }
    if (is_literal) {
        error = push_endpoint_error::ip_literal_not_allowed;
        return std::nullopt;
    }

    const int64_t now = now_ms();
    std::string cached_address;
    {
        std::lock_guard<std::mutex> lock(dns_mutex_);
        const auto cached = dns_cache_.find(host);
        if (cached != dns_cache_.end() && cached->second.expires_at_ms >= now) {
            if (cached->second.error != push_endpoint_error::none) {
                error = cached->second.error;
                return std::nullopt;
            }
            cached_address = cached->second.resolved_ip;
        }
    }

    auto cache_resolution = [&](const std::string& address,
                                push_endpoint_error resolution_error) {
        std::lock_guard<std::mutex> lock(dns_mutex_);
        if (dns_cache_.size() >= 4096) dns_cache_.clear();
        const int64_t ttl_ms =
            resolution_error == push_endpoint_error::none ? 60000 : 5000;
        dns_cache_[host] = dns_cache_entry{
            address,
            resolution_error,
            now + ttl_ms,
        };
    };

    std::string chosen_address = cached_address;
    bool saw_address = false;
    bool saw_public = !cached_address.empty();
    if (cached_address.empty()) {
        addrinfo hints{};
        hints.ai_family = AF_UNSPEC;
        hints.ai_socktype = SOCK_STREAM;
        addrinfo* result = nullptr;
        const int resolve_code = getaddrinfo(host.c_str(), "443", &hints, &result);
        if (resolve_code != 0 || result == nullptr) {
            if (result) freeaddrinfo(result);
            error = push_endpoint_error::dns_failure;
            cache_resolution("", error);
            return std::nullopt;
        }

        for (addrinfo* current = result; current != nullptr; current = current->ai_next) {
            if (current->ai_family == AF_INET) {
                saw_address = true;
                const auto* address =
                    reinterpret_cast<const sockaddr_in*>(current->ai_addr);
                // A dual-stack answer may contain a private record alongside a
                // public one. Use the public address and pin it; the private
                // entry is never selected.
                if (!ipv4_is_public(address->sin_addr)) continue;
                if (!saw_public) {
                    char buffer[INET_ADDRSTRLEN]{};
                    if (inet_ntop(AF_INET, &address->sin_addr, buffer,
                                  sizeof(buffer))) {
                        chosen_address = buffer;
                    }
                }
                saw_public = true;
            } else if (current->ai_family == AF_INET6) {
                saw_address = true;
                const auto* address =
                    reinterpret_cast<const sockaddr_in6*>(current->ai_addr);
                if (!ipv6_is_public(address->sin6_addr)) continue;
                if (!saw_public) {
                    char buffer[INET6_ADDRSTRLEN]{};
                    if (inet_ntop(AF_INET6, &address->sin6_addr, buffer,
                                  sizeof(buffer))) {
                        chosen_address = buffer;
                    }
                }
                saw_public = true;
            }
        }
        freeaddrinfo(result);

        if (!saw_public || chosen_address.empty()) {
            error = saw_address ? push_endpoint_error::private_address
                                : push_endpoint_error::dns_failure;
            cache_resolution("", error);
            return std::nullopt;
        }
        cache_resolution(chosen_address, push_endpoint_error::none);
    }

    info.resolved_ip = chosen_address;
    info.audience = make_audience(scheme, host, port);
    info.endpoint = make_canonical_endpoint(scheme, host, port, path, query,
                                            has_query);
    info.standard_domain = is_standard_domain(host);
    return info;
}

}  // namespace chat
