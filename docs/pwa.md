# PWA installation

Ravenest ships a web app manifest and a generated icon set on the Pages origin.
Players can install it as a standalone app on Chromium platforms, or add it to
the Home Screen on iOS. Installation is a browser/device preference, not an
account feature.

## What is cached

Nothing is cached by the service worker.

- `client/public/sw.js` is a push worker with a navigation-only fetch handler.
- The fetch handler passes navigations through to the network without caching.
- The worker never intercepts API, image, asset, or WebSocket traffic.
- There is no offline shell and no offline play.

HTTP caching is handled by Cloudflare Pages `_headers`:

- `/manifest.webmanifest` is `no-cache`.
- `/icons/*` is `public, max-age=86400`.
- `/sw.js`, `/index.html`, and `/` are `no-cache`.

## Icon source and generation

The source artwork is:

```text
game/images/ui/pwa_icon_1600x1600.webp
```

It lives under the gitignored content tree. Generated icons are also ignored:

```text
client/public/icons/
```

Generate them locally with:

```bash
python3 tools/generate_pwa_icons.py
```

The generator writes:

- `icon-192.png`
- `icon-512.png`
- `icon-maskable-512.png` (80% safe-zone content)
- `apple-touch-icon.png` (180×180)
- `favicon-32.png`
- `favicon.ico` (16/32/48/64)

It uses Pillow. The same command is run by a Pages-enabled install before the
client build, and again into `client/dist/icons` so `--skip-build` deployments
still publish a complete icon set.

## Shell metadata

- `client/public/manifest.webmanifest` is the committed manifest.
- `client/index.html` links the manifest, favicon, Apple touch icon, theme color,
  and iOS standalone metadata.
- The manifest identity is stable at `/` (`id`, `start_url`, `scope`).
- `display` is `standalone`.
- `background_color` and `theme_color` are `#000000`.

## Install guidance

The client tracks installation in `client/src/lib/pwa.ts`.

- **Hub**: a dismissable card appears only when installation is actionable:
  Chromium has fired `beforeinstallprompt`, or the browser is iOS and the app is
  not already standalone.
- Dismissal is stored permanently in `localStorage` under:

```text
ravenest.pwa.install.dismissed.v1
```

It is per browser profile, not per account. It survives logout, login, and
account switching, and is reset only by clearing site data.
- **Settings**: a permanent install card always shows the current status or
  instructions. It is unaffected by the Hub dismissal.

Chromium uses the native install prompt. iOS has no install-prompt API, so the
guidance is Share → Add to Home Screen. Browsers without a prompt API show their
own Install app / Add to Home Screen instructions.

## Service worker registration

The existing push worker is registered at app startup. Registration does not
request notification permission and does not create a push subscription. The
Hub owns the proactive one-time in-app notification prompt (Enable / Not now)
and the notifications-off utility icon; the actual browser permission request
runs inside the Enable click, and Settings remains the manual Enable/Refresh/
Disable surface. Push preferences are per device.

## Verification

### Local

```bash
python3 tools/generate_pwa_icons.py
python3 tools/check_pwa.py --root client/public --index client/index.html
npm --prefix client run check
npm --prefix client run build
python3 tools/check_pwa.py --root client/dist
bash tools/check_pages_headers.sh client/dist/_headers
```

In Chromium DevTools, use **Application → Manifest** to confirm there are no
manifest or icon errors and that the 192/512/maskable icons are recognized.
Install from the browser menu or the Hub/Settings install action and confirm the
app opens in a standalone window at `/`.

### Production/split origins

Install from the Pages origin. Confirm login, API calls, and images still use
the configured API and asset origins inside the installed app.

### iOS

iOS Home Screen installation and installed-app Web Push are manual checks and
are currently unverified in this development environment.

1. Open the Pages site in Safari.
2. Use Share → Add to Home Screen.
3. Launch the installed app and accept the Hub notification prompt (or use the notifications-off icon; Settings remains available).
4. Send a test notification from Settings.
5. Close the app and confirm the notification is delivered.
6. Tap the notification and confirm it opens the correct route.

iOS/iPadOS 16.4 or later is required for Web Push in a Home Screen web app.

## Regenerating after an art change

1. Replace `game/images/ui/pwa_icon_1600x1600.webp`.
2. Run `python3 tools/generate_pwa_icons.py`.
3. Rebuild and deploy Pages.

Icons are cached for one day. Purge the Pages cache or change the filenames if
the new art must appear immediately.

## Release gate

`tools/install.sh` runs `tools/check_pwa.py` before the Pages sync. A missing or
malformed manifest, icon, or shell link prevents publishing. Missing icon
sources or Pillow also fail the Pages preflight.
