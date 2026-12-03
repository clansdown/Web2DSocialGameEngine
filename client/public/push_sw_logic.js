/*
 * Pure Web Push notification formatting shared by the service worker and the
 * Node regression test. Keep this file free of browser-only globals.
 */
(function (global) {
  'use strict';

  function number_or_zero(value) {
    const parsed = Number(value);
    return Number.isFinite(parsed) && parsed > 0 ? Math.floor(parsed) : 0;
  }

  function existing_notification_count(notifications) {
    let count = 0;
    if (!Array.isArray(notifications)) return count;
    for (const notification of notifications) {
      if (!notification || !notification.data) continue;
      count = Math.max(count, number_or_zero(notification.data.count));
    }
    return count;
  }

  function replace_count(template, count) {
    if (typeof template !== 'string' || !template) return '';
    return template.replace(/\{count\}/g, String(count));
  }

  function format_body(payload, count) {
    const body = typeof payload.body === 'string' ? payload.body : '';
    if (count <= 1) return body;
    if (payload.preview_enabled !== false) {
      const suffix = replace_count(payload.more_suffix, count - 1);
      if (suffix && body) return body + ' ' + suffix;
      if (suffix) return suffix;
      return body;
    }
    return replace_count(payload.summary, count) || body;
  }

  function notification_data(payload, count, tag) {
    return {
      url: payload.url || '/#/',
      chat_id: payload.chat_id || '',
      message_id: payload.message_id || '',
      message_seq: number_or_zero(payload.message_seq),
      notification_id: payload.notification_id || '',
      notification_kind: payload.notification_kind || '',
      tag: tag || '',
      count
    };
  }

  function build_notification(payload, notifications) {
    const safe_payload = payload && typeof payload === 'object' ? payload : {};
    const single = Boolean(safe_payload.notification_id);
    const count = single ? 1 : existing_notification_count(notifications) + 1;
    const title = safe_payload.title || '';
    const tag = safe_payload.tag || safe_payload.chat_id || undefined;
    return {
      title,
      options: {
        body: single
          ? safe_payload.body || safe_payload.summary || ''
          : format_body(safe_payload, count),
        icon: safe_payload.icon || undefined,
        badge: safe_payload.badge || undefined,
        tag,
        renotify: count > 1 && !single,
        timestamp: number_or_zero(safe_payload.timestamp) || undefined,
        data: notification_data(safe_payload, count, tag)
      },
      count
    };
  }

  global.RavenestPush = {
    existing_notification_count,
    format_body,
    notification_data,
    build_notification
  };
})(typeof globalThis !== 'undefined' ? globalThis : self);
