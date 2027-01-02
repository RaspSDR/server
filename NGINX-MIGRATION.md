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

This phase leaves Mongoose and the current HTTP listener unchanged.

## Phase 2: remove dynamic HTML responses

- Render the index, admin, and manufacturing HTML from their templates when the
  server starts and after relevant configuration changes.
- Write rendered files atomically to a runtime web-root directory.
- Move JavaScript version registration out of response rewriting, or generate a
  static version manifest.
- Proxy only the remaining dynamic endpoints until nginx can serve their static
  equivalents.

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

## Phase 4: replace the WebSocket backend

- Evaluate IXWebSocket first: it is a C++ HTTP/WebSocket server with binary send,
  buffered-amount reporting, URI/header callbacks, and client address callbacks,
  and it does not require Boost.
- Keep libwebsockets as the C/event-loop alternative and wslay as a framing-only
  option. WebSocket++ is less attractive here because of its Boost dependency.
- Introduce a small connection adapter for the receiver's existing routing,
  authentication, buffering, and close handling; do not rewrite DSP code as part
  of the protocol migration.
- Pin and audit the chosen library version for ARMv7 Alpine/musl before removing
  Mongoose sources or link flags.

## Validation gates

- Run the JavaScript package/asset checks and native browser regression.
- Cross-build and test the ARM/musl target; do not treat an x86 build as release
  validation.
- On a Zynq-7010 receiver, measure nginx RSS/CPU and audio/Waterfall latency with
  multiple clients before cutover. Resolve receiver SSH host-key verification out
  of band before further device access.
