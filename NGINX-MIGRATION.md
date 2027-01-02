# nginx and WebSocket migration plan

The receiver is not cut over by this document or by the first packaging change.
The aim is to reduce the custom HTTP server without weakening receiver
authorization or making the offline apk boot install unresolved.

## Phase 1: package the complete web root

- Generate `build/htdoc` with the minified HTML/CSS/JS assets and the separate
  graphics/font asset lists.
- Install that tree in the `web888-server` apk as `/usr/share/web888`.
- Keep runtime configuration, credentials, and samples out of the package.
- Verify the generated tree and package paths with `tests/test_package_paths.js`.

The package phase is complete. Mongoose and its HTTP listener have been removed;
the receiver backend is the small `web/transport` implementation.

## Phase 2: remove dynamic HTML responses

- Render every embedded HTML template when the server starts and after
  relevant configuration changes.
- Write rendered files atomically to a runtime web-root directory.
- Generate the JavaScript version manifest from the embedded asset table instead
  of appending version registrations to each JavaScript response.
- Proxy only the remaining dynamic endpoints until nginx can serve their static
  equivalents.

Implemented in this phase:

- `WEB_ROOT_DIR` names the packaged template tree and `RENDERED_WEBROOT` names
  the writable rendered tree.
- Rendered HTML is preferred by the existing listener. Request-time `%[...]`
  substitution is no longer performed; an unresolved template returns 404
  instead of exposing template placeholders. HTML without parameters remains a
  static file.
- The index and admin templates contain a `JS_VERSION` placeholder filled
  during `reload_index_params()`.

## Phase 3: nginx front end and authorization

- Serve the packaged static tree from nginx and proxy WebSocket upgrades and
  dynamic AJAX endpoints to a loopback-only backend.
- Use nginx IP/rate limits and, where appropriate, `auth_request` for HTTP and
  WebSocket handshakes.
- Preserve backend per-frame authorization. nginx cannot authorize frames after
  a WebSocket upgrade.
- Make client-IP propagation trusted and explicit; audit local-network,
  blacklist, duplicate-connection, and rate-limit decisions behind the proxy.
- Add an apkovl OpenRC service and configuration, offline apk dependencies, and
  update-path support before enabling nginx.

The `packaging/nginx/web888.conf` template is installed by the apk and rendered
by the `web888-nginx` OpenRC service. The backend `/_web888_auth` endpoint
returns 204 for an allowed client and the existing blacklist path returns 403.
It does not replace WebSocket-frame or AJAX authkey authorization; those checks
remain in the receiver backend after the upgrade.

Forwarded client addresses are accepted only from loopback peers, must be
numeric IP addresses, and are overwritten by nginx with `$remote_addr`. The
local-only AJAX and admin-IP checks use that validated effective client address
instead of treating the proxy's loopback peer as the browser's address only when
nginx also supplies `X-Web888-Proxy: nginx`; other proxy behavior remains
unchanged.

## Backend and TLS status

- The backend listens on loopback in production (`8074` by default), while
  nginx listens on the configured public port (`8073` by default).
- The native harness keeps a direct listener for its browser tests; set
  `WEBSDR_BACKEND_PORT` and run the rendered nginx configuration to test the
  proxied path.
- TLS is deliberately disabled in this change. SSL certificates and listeners
  can be added to nginx later without restoring Mongoose or backend SSL code.

## Validation gates

- Run the JavaScript package/asset checks and native browser regression.
- Cross-build and test the ARM/musl target; do not treat an x86 build as release
  validation.
- On a Zynq-7010 receiver, measure nginx RSS/CPU and audio/Waterfall latency with
  multiple clients before cutover. Resolve receiver SSH host-key verification out
  of band before further device access.
