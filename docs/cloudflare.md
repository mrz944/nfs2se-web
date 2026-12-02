# Public hosting at nfs2se.xyz

Cloudflare terminates HTTPS and forwards requests through `cloudflared` to the local server
on its port (set in `~/.config/nfs-classics-web/<checkout>.env`). The tunnel carries the page, the WebAssembly
build, the lobby and the `/net` WebSocket relay. The game files come from R2 (`docs/r2.md`,
`web/game-source.json`).

## Files

| | |
|---|---|
| Tunnel | a locally managed tunnel; its name and UUID are in `build/cloudflare/` |
| Config / credentials | `build/cloudflare/config.yml`, `build/cloudflare/credentials.json` (git-ignored, keep them) |
| cloudflared | `build/bin/cloudflared`, official release 2026.10.7 (own copy, git-ignored) for setup; the tunnels run `~/.local/bin/cloudflared` |
| Login for nfs2se.xyz | `build/cloudflare/home/.cloudflared/cert.pem`, made by the DNS step below |

## DNS (one time)

Either log in for the nfs2se.xyz zone and let cloudflared add the record:

```sh
CF=build/bin/cloudflared
HOME=$PWD/build/cloudflare/home $CF tunnel login          # pick nfs2se.xyz in the browser
$CF tunnel --origincert build/cloudflare/home/.cloudflared/cert.pem route dns <tunnel> nfs2se.xyz
```

or in the dashboard: nfs2se.xyz → DNS → add `CNAME @ → <tunnel UUID>.cfargotunnel.com`,
proxied (replace an existing apex A/AAAA/CNAME record if there is one).

## Run

The server and the tunnel run as systemd user services, with the other games' sites and the
staging sites: `deploy/systemd/README.md` (ports, commands, a new host). In short:

```sh
systemctl --user restart nfs-classics-web@nfs2-webgl          # after ./build-web.sh or server changes
journalctl --user -u nfs-classics-web@nfs2-webgl -f           # its output
```

Players' browser storage belongs to the domain: the first visit downloads the game (466 MB gzip)
once.

## Checks

```sh
curl -sI https://nfs2se.xyz/ | grep -i cross-origin       # COOP same-origin, COEP require-corp
curl -s -o /dev/null -w '%{http_code}\n' https://nfs2se.xyz/dist/nfs2se.wasm
```

Then open the page and make sure the lobby shows "online" (the `/net` WebSocket) before testing
multiplayer.
