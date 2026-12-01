#include "chat/PushEndpointPolicy.hpp"
#include "chat/PushRateLimiter.hpp"

#include <cstdint>
#include <iostream>
#include <string>

namespace {

int failures = 0;

void check(bool condition, const std::string& message) {
    if (condition) return;
    std::cerr << "push_policy_test: FAIL: " << message << std::endl;
    ++failures;
}

void test_ip_classification() {
    check(chat::push_endpoint_policy::is_public_ip_literal("8.8.8.8"),
          "8.8.8.8 should be public");
    check(!chat::push_endpoint_policy::is_public_ip_literal("10.0.0.1"),
          "10.0.0.1 should be private");
    check(!chat::push_endpoint_policy::is_public_ip_literal("100.64.0.1"),
          "100.64.0.1 should be shared");
    check(!chat::push_endpoint_policy::is_public_ip_literal("127.0.0.1"),
          "127.0.0.1 should be loopback");
    check(!chat::push_endpoint_policy::is_public_ip_literal("169.254.1.1"),
          "169.254.1.1 should be link-local");
    check(!chat::push_endpoint_policy::is_public_ip_literal("172.16.0.1"),
          "172.16.0.1 should be private");
    check(!chat::push_endpoint_policy::is_public_ip_literal("192.168.1.1"),
          "192.168.1.1 should be private");
    check(!chat::push_endpoint_policy::is_public_ip_literal("224.0.0.1"),
          "224.0.0.1 should be multicast");
    check(chat::push_endpoint_policy::is_public_ip_literal("2001:4860:4860::8888"),
          "public IPv6 should be public");
    check(!chat::push_endpoint_policy::is_public_ip_literal("::1"),
          "IPv6 loopback should be private");
    check(!chat::push_endpoint_policy::is_public_ip_literal("fe80::1"),
          "IPv6 link-local should be private");
    check(!chat::push_endpoint_policy::is_public_ip_literal("fc00::1"),
          "IPv6 unique-local should be private");
    check(!chat::push_endpoint_policy::is_public_ip_literal("2001:db8::1"),
          "IPv6 documentation should be private");
    check(!chat::push_endpoint_policy::is_public_ip_literal("::ffff:10.0.0.1"),
          "IPv4-mapped private should be private");
    check(chat::push_endpoint_policy::is_public_ip_literal("::ffff:8.8.8.8"),
          "IPv4-mapped public should be public");
}

void test_domain_matching() {
    chat::push_endpoint_policy policy;
    policy.configure(chat::push_endpoint_policy_config{
        {"fcm.googleapis.com", "*.example.com"},
        false,
        4096,
    });
    check(policy.is_standard_domain("fcm.googleapis.com"),
          "exact standard domain");
    check(policy.is_standard_domain("FCM.GOOGLEAPIS.COM"),
          "standard domain is case-insensitive");
    check(policy.is_standard_domain("a.example.com"), "wildcard subdomain");
    check(policy.is_standard_domain("example.com"), "wildcard base");
    check(!policy.is_standard_domain("evilfcm.googleapis.com"),
          "substring must not match");
    check(!policy.is_standard_domain("a.example.com.evil"),
          "suffix boundary must match");
}

void test_endpoint_validation() {
    chat::push_endpoint_error error = chat::push_endpoint_error::none;

    chat::push_endpoint_policy production;
    production.configure(chat::push_endpoint_policy_config{{}, false, 4096});
    check(!production.validate("http://example.com/push", error).has_value() &&
              error == chat::push_endpoint_error::scheme_not_allowed,
          "production rejects HTTP");
    check(!production.validate("https://127.0.0.1/push", error).has_value() &&
              error == chat::push_endpoint_error::ip_literal_not_allowed,
          "production rejects IP literals");
    check(!production.validate("https://example.com:8443/push", error).has_value() &&
              error == chat::push_endpoint_error::port_not_allowed,
          "production rejects non-443 ports");
    check(!production.validate("https://user:pass@example.com/push", error).has_value() &&
              error == chat::push_endpoint_error::userinfo_not_allowed,
          "production rejects userinfo");
    check(!production.validate("https://example.com/push#fragment", error).has_value() &&
              error == chat::push_endpoint_error::fragment_not_allowed,
          "production rejects fragments");

    chat::push_endpoint_policy testing;
    testing.configure(chat::push_endpoint_policy_config{{}, true, 4096});
    auto local = testing.validate("http://127.0.0.1:12345/push", error);
    check(local.has_value() && local->test_endpoint &&
              local->resolved_ip == "127.0.0.1",
          "test mode accepts loopback HTTP");
    check(!testing.validate("http://example.com/push", error).has_value() &&
              error == chat::push_endpoint_error::scheme_not_allowed,
          "test mode does not accept arbitrary HTTP");
}

void test_rate_limiter() {
    chat::push_rate_limit_config config;
    config.delivery_overall_refill_per_second = 100.0;
    config.delivery_overall_burst = 100.0;
    config.delivery_global_refill_per_second = 10.0;
    config.delivery_global_burst = 10.0;
    config.delivery_account_refill_per_second = 1.0;
    config.delivery_account_burst = 1.0;
    config.map_capacity = 16;

    chat::push_rate_limiter limiter;
    limiter.configure(config);

    int retry_after = 0;
    check(limiter.allow_delivery(1, "example.com", 0, retry_after),
          "first account delivery allowed");
    retry_after = 0;
    check(!limiter.allow_delivery(1, "example.com", 0, retry_after),
          "second account delivery denied");
    check(retry_after >= 1, "denial reports retry-after");
    retry_after = 0;
    check(limiter.allow_delivery(2, "example.com", 0, retry_after),
          "different account has its own bucket");
    retry_after = 0;
    check(limiter.allow_overall_delivery(0, retry_after),
          "overall delivery bucket allows");
}

}  // namespace

int main() {
    test_ip_classification();
    test_domain_matching();
    test_endpoint_validation();
    test_rate_limiter();

    if (failures != 0) {
        std::cerr << "push_policy_test: " << failures << " failure(s)" << std::endl;
        return 1;
    }
    std::cout << "push_policy_test: PASS" << std::endl;
    return 0;
}
