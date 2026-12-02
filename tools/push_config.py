#!/usr/bin/env python3
"""Shared Web Push VAPID config validation helpers.

The server loads ``game/config/push.json`` at startup and on SIGHUP.  This
module is the single validation path used by the config linter, the generator,
and the deploy-time checker so all readers agree on what "configured" means.

The VAPID private key is a deployment secret.  It is stored in the gitignored
``game/`` content tree and must never be printed by tooling or logs.
"""

from __future__ import annotations

import base64
import hashlib
import json
import shlex
from dataclasses import dataclass, field
from pathlib import Path
from typing import Any, Final

PUBLIC_KEY_BYTES: Final[int] = 65
PRIVATE_KEY_BYTES: Final[int] = 32
DEFAULT_SUB: Final[str] = "mailto:admin@example.com"
DEFAULT_TTL: Final[int] = 2419200

# Standard browser push-service domains. These are rate-limit exemptions, not an
# admission allowlist; unknown public HTTPS endpoints remain usable.
DEFAULT_STANDARD_PUSH_DOMAINS: Final[tuple[str, ...]] = (
    "fcm.googleapis.com",
    "android.googleapis.com",
    "jmt17.google.com",
    "updates.push.services.mozilla.com",
    "push.services.mozilla.com",
    "updates-autopush.stage.mozaws.net",
    "updates-autopush.dev.mozaws.net",
    "*.notify.windows.com",
    "*.push.apple.com",
)


class PushConfigError(Exception):
    """Raised when push.json cannot be read or parsed."""


@dataclass
class PushConfigValidation:
    """Result of validating one push.json document."""

    errors: list[str] = field(default_factory=list)
    warnings: list[str] = field(default_factory=list)
    key_id: str = ""
    public_fingerprint: str = ""

    @property
    def ok(self) -> bool:
        """True when no validation errors were recorded."""
        return not self.errors


def load_push_config(path: Path) -> dict[str, Any]:
    """Read and parse push.json.

    Args:
        path: Path to the push config.

    Returns:
        The parsed top-level JSON object.

    Raises:
        PushConfigError: The file is missing, unreadable, invalid JSON, or not
            a JSON object.
    """
    try:
        content = path.read_text(encoding="utf-8")
    except OSError as error:
        raise PushConfigError(f"cannot read {path}: {error}") from error

    try:
        data = json.loads(content)
    except json.JSONDecodeError as error:
        raise PushConfigError(
            f"{path}: invalid JSON at line {error.lineno}, column {error.colno}: {error.msg}"
        ) from error

    if not isinstance(data, dict):
        raise PushConfigError(f"{path}: expected a JSON object")

    return data


def decode_base64url(value: str) -> bytes:
    """Decode an unpadded base64url string.

    Args:
        value: Base64url text, with or without padding.

    Returns:
        The decoded bytes.

    Raises:
        ValueError: The value is empty or is not valid base64url.
    """
    normalized = value.strip()
    if not normalized:
        raise ValueError("value is empty")
    padded = normalized + ("=" * (-len(normalized) % 4))
    try:
        return base64.b64decode(padded, altchars=b"-_", validate=True)
    except (ValueError, TypeError) as error:
        raise ValueError("value is not valid base64url") from error


def public_key_fingerprint(public_key: bytes) -> str:
    """Return a short stable fingerprint for deploy-log comparison.

    Args:
        public_key: Decoded VAPID public key bytes.

    Returns:
        The first 16 hex characters of the SHA-256 digest.
    """
    return hashlib.sha256(public_key).hexdigest()[:16]


def _is_int(value: Any) -> bool:
    """Return True for a JSON integer (never a boolean)."""
    return isinstance(value, int) and not isinstance(value, bool)


def _is_number(value: Any) -> bool:
    """Return True for a JSON number (never a boolean)."""
    return isinstance(value, (int, float)) and not isinstance(value, bool)


def is_valid_domain_pattern(value: Any) -> bool:
    """Validate a lowercase host or leading-wildcard suffix pattern.

    Args:
        value: Candidate config value.

    Returns:
        True when the value is a hostname pattern suitable for matching an
        endpoint host. Wildcards are only allowed as a leading ``*.``.
    """
    if not isinstance(value, str) or not value:
        return False
    value = value.lower().rstrip(".")
    base = value[2:] if value.startswith("*.") else value
    if not base or base.startswith(".") or base.endswith(".") or ".." in base:
        return False
    for label in base.split("."):
        if not label or len(label) > 63:
            return False
        if label[0] == "-" or label[-1] == "-":
            return False
        for character in label:
            if not (character.isalnum() or character == "-"):
                return False
    return True


def is_notification_asset_path(value: Any) -> bool:
    """Return True for a safe icon/badge URL or root-relative image path."""
    if not isinstance(value, str) or not value:
        return False
    if ".." in value or "?" in value or "#" in value:
        return False
    if value.startswith("/images/"):
        path = value
    elif value.startswith("https://"):
        path = value.split("?", 1)[0].split("#", 1)[0]
    else:
        return False
    lowered = path.lower()
    return lowered.endswith((".png", ".jpg", ".jpeg", ".webp", ".avif"))


def validate_push_notification(
    data: Any, result: PushConfigValidation, require_keys: bool
) -> None:
    """Validate the optional notification icon/badge block."""
    notification = data.get("notification") if isinstance(data, dict) else None
    if notification is None:
        message = "'notification.icon' and 'notification.badge' are required"
        if require_keys:
            result.errors.append(message)
        else:
            result.warnings.append(message)
        return
    if not isinstance(notification, dict):
        result.errors.append("'notification' must be an object")
        return
    allowed = {"icon", "badge"}
    for key in notification:
        if key not in allowed:
            result.errors.append(f"notification.{key} is not a recognized setting")
    for key in ("icon", "badge"):
        value = notification.get(key)
        if value is None or not is_notification_asset_path(value):
            result.errors.append(
                f"notification.{key} must be a root-relative /images/ path "
                "or an https:// image URL"
            )


def validate_push_delivery(
    data: Any, result: PushConfigValidation, require_keys: bool
) -> None:
    """Validate the optional ``delivery`` block in push.json.

    Args:
        data: Parsed push.json document.
        result: Validation result to append errors/warnings to.
        require_keys: True for the production deploy gate. In that mode an
            insecure test endpoint switch is an error.
    """
    if not isinstance(data, dict) or "delivery" not in data:
        return

    delivery = data["delivery"]
    if not isinstance(delivery, dict):
        result.errors.append("'delivery' must be an object")
        return

    allowed_delivery_keys = {
        "queue_capacity",
        "worker_count",
        "coalesce_high_water",
        "max_event_age_seconds",
        "max_attempts",
        "max_delivery_age_seconds",
        "backoff_seconds",
        "prune_after_seconds",
        "prune_min_failures",
        "tombstone_retention_seconds",
        "domain_health_window_seconds",
        "domain_health_min_samples",
        "domain_health_max_failure_rate",
        "prune_check_interval_seconds",
        "request_timeout_ms",
        "max_deliveries_per_event",
        "max_subscriptions_per_account",
        "endpoint_max_length",
        "standard_push_domains",
        "allow_insecure_test_endpoints",
        "rate_limit",
    }
    for key in delivery:
        if key not in allowed_delivery_keys:
            result.errors.append(f"delivery.{key} is not a recognized setting")

    if "queue_capacity" in delivery and (
        not _is_int(delivery["queue_capacity"]) or delivery["queue_capacity"] < 1
    ):
        result.errors.append("delivery.queue_capacity must be a positive integer")
    if "worker_count" in delivery and (
        not _is_int(delivery["worker_count"])
        or not 1 <= delivery["worker_count"] <= 32
    ):
        result.errors.append("delivery.worker_count must be an integer from 1 to 32")
    if "coalesce_high_water" in delivery and (
        not _is_number(delivery["coalesce_high_water"])
        or not 0 <= float(delivery["coalesce_high_water"]) <= 1
    ):
        result.errors.append("delivery.coalesce_high_water must be a number from 0 to 1")
    if "max_event_age_seconds" in delivery and (
        not _is_int(delivery["max_event_age_seconds"])
        or delivery["max_event_age_seconds"] < 1
    ):
        result.errors.append("delivery.max_event_age_seconds must be a positive integer")
    if "max_attempts" in delivery and (
        not _is_int(delivery["max_attempts"])
        or not 1 <= delivery["max_attempts"] <= 1000
    ):
        result.errors.append("delivery.max_attempts must be an integer from 1 to 1000")
    if "max_delivery_age_seconds" in delivery and (
        not _is_int(delivery["max_delivery_age_seconds"])
        or delivery["max_delivery_age_seconds"] < 60
    ):
        result.errors.append(
            "delivery.max_delivery_age_seconds must be an integer of at least 60"
        )
    for key in ("prune_after_seconds", "prune_min_failures",
                "tombstone_retention_seconds", "domain_health_window_seconds",
                "domain_health_min_samples", "prune_check_interval_seconds"):
        if key in delivery and (
            not _is_int(delivery[key]) or delivery[key] < 1
        ):
            result.errors.append(f"delivery.{key} must be a positive integer")
    if "domain_health_max_failure_rate" in delivery and (
        not _is_number(delivery["domain_health_max_failure_rate"])
        or not 0 <= float(delivery["domain_health_max_failure_rate"]) <= 1
    ):
        result.errors.append(
            "delivery.domain_health_max_failure_rate must be a number from 0 to 1"
        )
    if "backoff_seconds" in delivery:
        backoff = delivery["backoff_seconds"]
        if not isinstance(backoff, list) or not backoff:
            result.errors.append("delivery.backoff_seconds must be a non-empty array")
        else:
            for value in backoff:
                if not _is_int(value) or value < 0:
                    result.errors.append(
                        "delivery.backoff_seconds must contain non-negative integers"
                    )
                    break
    if "request_timeout_ms" in delivery and (
        not _is_int(delivery["request_timeout_ms"])
        or not 100 <= delivery["request_timeout_ms"] <= 60000
    ):
        result.errors.append("delivery.request_timeout_ms must be an integer from 100 to 60000")
    if "max_deliveries_per_event" in delivery and (
        not _is_int(delivery["max_deliveries_per_event"])
        or not 1 <= delivery["max_deliveries_per_event"] <= 10000
    ):
        result.errors.append(
            "delivery.max_deliveries_per_event must be an integer from 1 to 10000"
        )
    if "max_subscriptions_per_account" in delivery and (
        not _is_int(delivery["max_subscriptions_per_account"])
        or not 1 <= delivery["max_subscriptions_per_account"] <= 1000
    ):
        result.errors.append(
            "delivery.max_subscriptions_per_account must be an integer from 1 to 1000"
        )
    if "endpoint_max_length" in delivery and (
        not _is_int(delivery["endpoint_max_length"])
        or not 128 <= delivery["endpoint_max_length"] <= 65536
    ):
        result.errors.append(
            "delivery.endpoint_max_length must be an integer from 128 to 65536"
        )

    if "standard_push_domains" in delivery:
        domains = delivery["standard_push_domains"]
        if not isinstance(domains, list):
            result.errors.append("delivery.standard_push_domains must be an array")
        else:
            seen: set[str] = set()
            for domain in domains:
                if not is_valid_domain_pattern(domain):
                    result.errors.append(
                        "delivery.standard_push_domains contains an invalid domain pattern"
                    )
                    break
                normalized = domain.lower().rstrip(".")
                if normalized in seen:
                    result.errors.append(
                        "delivery.standard_push_domains contains a duplicate"
                    )
                    break
                seen.add(normalized)

    if "allow_insecure_test_endpoints" in delivery:
        value = delivery["allow_insecure_test_endpoints"]
        if not isinstance(value, bool):
            result.errors.append(
                "delivery.allow_insecure_test_endpoints must be a boolean"
            )
        elif value and require_keys:
            result.errors.append(
                "delivery.allow_insecure_test_endpoints must be false for production deploys"
            )

    if "rate_limit" not in delivery:
        return

    rate = delivery["rate_limit"]
    if not isinstance(rate, dict):
        result.errors.append("delivery.rate_limit must be an object")
        return

    allowed_rate_keys = {
        "subscription_global_refill_per_second",
        "subscription_global_burst",
        "subscription_account_refill_per_second",
        "subscription_account_burst",
        "delivery_overall_refill_per_second",
        "delivery_overall_burst",
        "delivery_global_refill_per_second",
        "delivery_global_burst",
        "delivery_account_refill_per_second",
        "delivery_account_burst",
        "retry_after_seconds",
        "max_deferrals",
        "map_capacity",
    }
    for key in rate:
        if key not in allowed_rate_keys:
            result.errors.append(f"delivery.rate_limit.{key} is not a recognized setting")

    refill_fields = (
        "subscription_global_refill_per_second",
        "subscription_account_refill_per_second",
        "delivery_overall_refill_per_second",
        "delivery_global_refill_per_second",
        "delivery_account_refill_per_second",
    )
    burst_fields = (
        "subscription_global_burst",
        "subscription_account_burst",
        "delivery_overall_burst",
        "delivery_global_burst",
        "delivery_account_burst",
    )
    for field_name in refill_fields:
        if field_name in rate and (
            not _is_number(rate[field_name]) or float(rate[field_name]) <= 0
        ):
            result.errors.append(
                f"delivery.rate_limit.{field_name} must be a positive number"
            )
    for field_name in burst_fields:
        if field_name in rate and (
            not _is_number(rate[field_name]) or float(rate[field_name]) < 1
        ):
            result.errors.append(
                f"delivery.rate_limit.{field_name} must be at least 1"
            )

    if "retry_after_seconds" in rate and (
        not _is_int(rate["retry_after_seconds"])
        or not 1 <= rate["retry_after_seconds"] <= 86400
    ):
        result.errors.append(
            "delivery.rate_limit.retry_after_seconds must be an integer from 1 to 86400"
        )
    if "max_deferrals" in rate and (
        not _is_int(rate["max_deferrals"]) or rate["max_deferrals"] < 0
    ):
        result.errors.append(
            "delivery.rate_limit.max_deferrals must be a non-negative integer"
        )
    if "map_capacity" in rate and (
        not _is_int(rate["map_capacity"]) or rate["map_capacity"] < 1
    ):
        result.errors.append(
            "delivery.rate_limit.map_capacity must be a positive integer"
        )


def validate_push_config(data: Any, require_keys: bool) -> PushConfigValidation:
    """Validate a parsed push.json document.

    Args:
        data: Parsed JSON document.
        require_keys: When true, empty selected public/private keys are errors.
            When false they are warnings so a developer can still run the
            normal config linter before generating VAPID keys.

    Returns:
        A populated :class:`PushConfigValidation`.
    """
    result = PushConfigValidation()

    if not isinstance(data, dict):
        result.errors.append("push.json must be a JSON object")
        return result

    vapid = data.get("vapid")
    if not isinstance(vapid, dict):
        result.errors.append("'vapid' must be an object")
        vapid = {}

    current = vapid.get("current")
    keys = vapid.get("keys")
    if not isinstance(current, str) or not current:
        result.errors.append("vapid.current must be a non-empty string")
        current = ""
    result.key_id = current

    if not isinstance(keys, dict) or not keys:
        result.errors.append("vapid.keys must be a non-empty object")
        keys = {}
    elif current and current not in keys:
        result.errors.append("vapid.current must name a key in vapid.keys")

    selected: dict[str, Any] | None = None
    if current and isinstance(keys, dict) and current in keys:
        entry = keys[current]
        if not isinstance(entry, dict):
            result.errors.append(f"vapid.keys.{current} must be an object")
        else:
            selected = entry

    if selected is not None:
        for field_name in ("public", "private"):
            raw_value = selected.get(field_name)
            if not isinstance(raw_value, str):
                result.errors.append(f"vapid.keys.{current}.{field_name} must be a string")
                continue
            if not raw_value.strip():
                message = (
                    f"vapid.keys.{current}.{field_name} is empty; "
                    "run tools/generate_vapid_keys.py"
                )
                if require_keys:
                    result.errors.append(message)
                else:
                    result.warnings.append(message)
                continue
            try:
                decoded = decode_base64url(raw_value)
            except ValueError as error:
                result.errors.append(f"vapid.keys.{current}.{field_name}: {error}")
                continue
            if field_name == "public":
                if len(decoded) != PUBLIC_KEY_BYTES:
                    result.errors.append(
                        f"vapid.keys.{current}.public must decode to "
                        f"{PUBLIC_KEY_BYTES} bytes (got {len(decoded)})"
                    )
                elif decoded[0] != 0x04:
                    result.errors.append(
                        f"vapid.keys.{current}.public must be an uncompressed "
                        "P-256 point (leading 0x04)"
                    )
                else:
                    result.public_fingerprint = public_key_fingerprint(decoded)
            elif len(decoded) != PRIVATE_KEY_BYTES:
                result.errors.append(
                    f"vapid.keys.{current}.private must decode to "
                    f"{PRIVATE_KEY_BYTES} bytes (got {len(decoded)})"
                )

    sub = data.get("sub")
    if not isinstance(sub, str) or not sub:
        result.errors.append("'sub' must be a non-empty string")
    elif not (sub.startswith("mailto:") or sub.startswith("https://")):
        result.errors.append("'sub' must be a mailto: or https:// URI")

    ttl = data.get("default_ttl")
    if not isinstance(ttl, int) or isinstance(ttl, bool) or ttl <= 0:
        result.errors.append("'default_ttl' must be a positive integer")

    validate_push_notification(data, result, require_keys)
    validate_push_delivery(data, result, require_keys)
    return result


def missing_keys_command(path: Path, key_id: str = "prod") -> str:
    """Return a copy-pasteable command that fills the selected VAPID key.

    Args:
        path: push.json path.
        key_id: Keyring id to generate.

    Returns:
        A shell command string.
    """
    return (
        "python3 tools/generate_vapid_keys.py "
        f"--config {shlex.quote(str(path))} "
        f"--key-id {shlex.quote(key_id)} "
        f"--sub {shlex.quote(DEFAULT_SUB)}"
    )
