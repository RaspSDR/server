# nginx front end

`web888.conf` is installed under `/usr/share/web888-nginx` and rendered by the
`web888-nginx` OpenRC service. It expects the backend on `127.0.0.1:8074` and
the public listener on `8073` by default. The packaged tree is the source for
static assets and HTML templates; rendered index and admin files are read from
`/tmp/kiwi.data/webroot`.

The frontend provides:

- Bind the backend to loopback. `check_if_forwarded()` now accepts forwarding
  headers only from loopback peers and validates numeric client addresses;
  nginx overwrites both forwarding headers with `$remote_addr` rather than
  appending to a client-supplied chain. It also sets `X-Web888-Proxy: nginx`;
  authorization uses the forwarded address only for that marked nginx path.
- Keep the backend on its dedicated loopback listener in production and in the
  native harness. The harness uses that direct listener for its browser tests.
- The apk declares the nginx dependency and carries the template, renderer,
  and complete web root. The OpenRC service and update path are in the apkovl;
  the apk package does not own `/etc` paths.
- Keep backend WebSocket-frame and AJAX authkey checks. nginx `auth_request`
  can gate HTTP requests and WebSocket handshakes, but cannot authorize frames
  after an upgrade.
- Run `nginx -t`, exercise every route through the proxy, and measure ARM RSS
  and CPU with multiple clients before cutover. This template is HTTP-only;
  TLS termination can be enabled in nginx later.
