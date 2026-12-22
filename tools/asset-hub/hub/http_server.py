"""Zero-dependency stdlib HTTP server & REST API for Zhouzhu Asset Hub."""

from __future__ import annotations

import ipaddress
import json
import mimetypes
import re
import socketserver
from http import HTTPStatus
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from typing import Any
from urllib.parse import parse_qs, unquote, urlparse

from .config import DEFAULT_HOST, DEFAULT_PORT, LICENSE_OPTIONS, RECOMMENDED_SOURCES, STAGE_OPTIONS
from .game_bridge import build_sync_plan, discover_slots, sync_to_game
from .storage import AssetHubStore

mimetypes.add_type("model/gltf-binary", ".glb")
mimetypes.add_type("model/gltf+json", ".gltf")
mimetypes.add_type("text/plain; charset=utf-8", ".obj")
mimetypes.add_type("audio/ogg", ".ogg")
mimetypes.add_type("audio/wav", ".wav")
mimetypes.add_type("audio/mpeg", ".mp3")
mimetypes.add_type("audio/flac", ".flac")
mimetypes.add_type("image/webp", ".webp")
mimetypes.add_type("application/javascript; charset=utf-8", ".js")
mimetypes.add_type("text/css; charset=utf-8", ".css")


def parse_multipart(content_type: str, body: bytes) -> tuple[dict[str, list[str]], list[tuple[str, bytes]]]:
    """Pure-Python RFC 7578 multipart/form-data parser (no deprecated cgi module)."""
    match = re.search(r'boundary=(?:"([^"]+)"|([^\s;]+))', content_type, flags=re.IGNORECASE)
    if not match:
        raise ValueError("缺少 multipart boundary")
    boundary = (match.group(1) or match.group(2)).encode("latin-1")
    delimiter = b"--" + boundary
    parts = body.split(delimiter)

    fields: dict[str, list[str]] = {}
    files: list[tuple[str, bytes]] = []

    for part in parts[1:]:
        if part.startswith(b"--"):
            break
        if part.startswith(b"\r\n"):
            part = part[2:]
        if part.endswith(b"\r\n"):
            part = part[:-2]
        sep = part.find(b"\r\n\r\n")
        if sep < 0:
            continue
        raw_headers = part[:sep].decode("utf-8", errors="replace")
        payload = part[sep + 4 :]

        disp_line = ""
        for line in raw_headers.split("\r\n"):
            if line.lower().startswith("content-disposition:"):
                disp_line = line
                break
        if not disp_line:
            continue

        name_m = re.search(r'name="([^"]+)"', disp_line)
        field_name = name_m.group(1) if name_m else ""

        # Support RFC 5987 filename*=UTF-8''... and standard filename="..."
        fname_star = re.search(r"filename\*=(?:UTF-8|utf-8)''([^;\r\n]+)", disp_line)
        fname_plain = re.search(r'filename="([^"]*)"', disp_line)
        if fname_star:
            filename = unquote(fname_star.group(1))
            files.append((filename, payload))
        elif fname_plain:
            filename = fname_plain.group(1)
            if filename:
                files.append((filename, payload))
        elif field_name:
            fields.setdefault(field_name, []).append(payload.decode("utf-8", errors="replace"))

    return fields, files


def validate_network_address(address: str) -> str:
    raw = (address or "").strip()
    try:
        ip = ipaddress.IPv4Address(raw)
    except ValueError as exc:
        raise ValueError(f"局域网监听地址必须是明确的 IPv4 地址（收到: {raw!r}）") from exc
    if ip.is_unspecified or ip.is_loopback or ip.is_multicast:
        raise ValueError(f"不允许使用 0.0.0.0、回环或组播地址作为局域网监听地址（收到: {raw}）")
    return str(ip)


def validate_allow_network(cidr: str) -> ipaddress.IPv4Network:
    raw = (cidr or "").strip()
    try:
        net = ipaddress.IPv4Network(raw, strict=False)
    except ValueError as exc:
        raise ValueError(f"允许网段必须是合法 IPv4 CIDR，例如 10.144.144.0/24（收到: {raw!r}）") from exc
    if net.prefixlen == 0:
        raise ValueError("不允许使用 0.0.0.0/0 对全网开放，请指定具体局域网网段（如 10.144.144.0/24）")
    return net


class AssetHubServer(ThreadingHTTPServer):
    daemon_threads = True
    allow_reuse_address = True

    def server_bind(self) -> None:
        # Avoid slow Windows reverse-DNS socket.getfqdn() on virtual LAN/VPN IPs
        socketserver.TCPServer.server_bind(self)
        host, port = self.server_address[:2]
        self.server_name = str(host)
        self.server_port = int(port)

    def __init__(
        self,
        server_address: tuple[str, int],
        store: AssetHubStore,
        public_dir: Path,
        project_root: Path,
        *,
        allowed_network: ipaddress.IPv4Network | None = None,
        allowed_hostnames: set[str] | None = None,
    ) -> None:
        super().__init__(server_address, AssetHubRequestHandler)
        self.store = store
        self.public_dir = public_dir.resolve()
        self.project_root = project_root.resolve()
        self.allowed_network = allowed_network or ipaddress.IPv4Network("127.0.0.0/8")
        actual_host, actual_port = self.server_address[0], self.server_address[1]
        base_hosts = set(allowed_hostnames or {actual_host})
        if actual_host == "127.0.0.1":
            base_hosts.add("localhost")
        self.allowed_hosts: set[str] = set()
        for h in base_hosts:
            hl = h.lower()
            self.allowed_hosts.add(hl)
            self.allowed_hosts.add(f"{hl}:{actual_port}")


class AssetHubRequestHandler(BaseHTTPRequestHandler):
    server: AssetHubServer

    def log_message(self, format: str, *args: Any) -> None:
        # Keep console quiet during tests or normal usage unless needed
        pass

    def _send_json(self, status: int, payload: Any) -> None:
        raw = json.dumps(payload, ensure_ascii=False).encode("utf-8")
        self.send_response(status)
        self.send_header("Content-Type", "application/json; charset=utf-8")
        self.send_header("Content-Length", str(len(raw)))
        self.send_header("Cache-Control", "no-store")
        self.end_headers()
        self.wfile.write(raw)

    def _send_error_json(self, status: int, message: str) -> None:
        self._send_json(status, {"error": message})

    def _read_body(self, max_bytes: int = 300 * 1024 * 1024) -> bytes:
        length = int(self.headers.get("Content-Length", "0") or "0")
        if length < 0 or length > max_bytes:
            raise ValueError("请求体超过允许大小（最大 300MB）")
        return self.rfile.read(length) if length > 0 else b""

    def _read_json_body(self) -> dict[str, Any]:
        raw = self._read_body(max_bytes=10 * 1024 * 1024)
        if not raw:
            return {}
        data = json.loads(raw.decode("utf-8"))
        if not isinstance(data, dict):
            raise ValueError("JSON 请求体必须是对象")
        return data

    def _serve_file(self, file_path: Path, cache_control: str = "no-cache") -> None:
        if not file_path.exists() or not file_path.is_file():
            self._send_error_json(HTTPStatus.NOT_FOUND, "文件不存在")
            return
        total = file_path.stat().st_size
        ctype, _ = mimetypes.guess_type(str(file_path))
        if not ctype:
            ctype = "application/octet-stream"

        range_header = self.headers.get("Range")
        if range_header and range_header.startswith("bytes="):
            try:
                spec = range_header[6:].split(",")[0].strip()
                start_s, end_s = spec.split("-", 1)
                start = int(start_s) if start_s else 0
                end = int(end_s) if end_s else total - 1
                start = max(0, start)
                end = min(total - 1, end)
                if start > end or start >= total:
                    self.send_response(HTTPStatus.REQUESTED_RANGE_NOT_SATISFIABLE)
                    self.send_header("Content-Range", f"bytes */{total}")
                    self.end_headers()
                    return
                chunk_len = end - start + 1
                self.send_response(HTTPStatus.PARTIAL_CONTENT)
                self.send_header("Content-Type", ctype)
                self.send_header("Accept-Ranges", "bytes")
                self.send_header("Content-Range", f"bytes {start}-{end}/{total}")
                self.send_header("Content-Length", str(chunk_len))
                self.send_header("Cache-Control", cache_control)
                self.end_headers()
                with file_path.open("rb") as fh:
                    fh.seek(start)
                    remaining = chunk_len
                    while remaining > 0:
                        buf = fh.read(min(65536, remaining))
                        if not buf:
                            break
                        self.wfile.write(buf)
                        remaining -= len(buf)
                return
            except Exception:
                pass

        self.send_response(HTTPStatus.OK)
        self.send_header("Content-Type", ctype)
        self.send_header("Accept-Ranges", "bytes")
        self.send_header("Content-Length", str(total))
        self.send_header("Cache-Control", cache_control)
        self.end_headers()
        with file_path.open("rb") as fh:
            while True:
                buf = fh.read(65536)
                if not buf:
                    break
                self.wfile.write(buf)

    def _find_slot_type(self, slot_id: str) -> str:
        slots = discover_slots(self.server.project_root, self.server.store)
        match = next((s for s in slots if s["id"] == slot_id), None)
        if match is None:
            raise KeyError(f"找不到槽位: {slot_id}")
        return match["type"]

    def _build_bootstrap(self) -> dict[str, Any]:
        snap = self.server.store.snapshot()
        slots = discover_slots(self.server.project_root, self.server.store)
        return {
            "assets": snap["assets"],
            "slots": slots,
            "lastSync": snap.get("lastSync"),
            "licenses": LICENSE_OPTIONS,
            "stages": STAGE_OPTIONS,
            "recommendedSources": RECOMMENDED_SOURCES,
            "libraryDir": str(self.server.store.library_dir),
        }

    def _check_access(self, *, mutating: bool = False) -> bool:
        client_ip_str = self.client_address[0]
        try:
            client_ip = ipaddress.IPv4Address(client_ip_str)
        except ValueError:
            self._send_error_json(HTTPStatus.FORBIDDEN, "仅允许已授权的 IPv4 客户端访问")
            return False
        if client_ip not in self.server.allowed_network:
            self._send_error_json(HTTPStatus.FORBIDDEN, f"来源 IP 不在允许网段内: {client_ip}")
            return False

        host_header = (self.headers.get("Host") or "").strip().lower()
        if not host_header or host_header not in self.server.allowed_hosts:
            self._send_error_json(HTTPStatus.FORBIDDEN, f"未授权的 Host 头: {host_header}")
            return False

        if mutating:
            origin = (self.headers.get("Origin") or "").strip().lower()
            if origin and origin != f"http://{host_header}":
                self._send_error_json(HTTPStatus.FORBIDDEN, "跨源写入请求被拒绝")
                return False
        return True

    def do_GET(self) -> None:
        if not self._check_access(mutating=False):
            return
        parsed = urlparse(self.path)
        path = unquote(parsed.path)
        query = parse_qs(parsed.query)

        try:
            if path == "/api/bootstrap":
                self._send_json(HTTPStatus.OK, self._build_bootstrap())
                return

            if path == "/api/assets":
                include_trashed = query.get("trashed", ["0"])[0] in ("1", "true")
                self._send_json(HTTPStatus.OK, {"assets": self.server.store.list_assets(include_trashed)})
                return

            if path == "/api/slots":
                self._send_json(
                    HTTPStatus.OK,
                    {"slots": discover_slots(self.server.project_root, self.server.store)},
                )
                return

            if path == "/api/sync/preview":
                plan = build_sync_plan(self.server.project_root, self.server.store)
                self._send_json(HTTPStatus.OK, plan)
                return

            if path.startswith("/media/"):
                rel = path[len("/media/") :]
                resolved = self.server.store.resolve_library_path(rel)
                if not resolved:
                    self._send_error_json(HTTPStatus.FORBIDDEN, "非法路径")
                    return
                self._serve_file(resolved)
                return

            if path.startswith("/game-media/"):
                rel = path[len("/game-media/") :]
                game_root = (self.server.project_root / "game").resolve()
                candidate = (game_root / rel).resolve()
                try:
                    candidate.relative_to(game_root)
                except ValueError:
                    self._send_error_json(HTTPStatus.FORBIDDEN, "非法路径")
                    return
                self._serve_file(candidate)
                return

            # Static frontend files
            rel_static = "index.html" if path in ("", "/") else path.lstrip("/")
            candidate = (self.server.public_dir / rel_static).resolve()
            try:
                candidate.relative_to(self.server.public_dir)
            except ValueError:
                self._send_error_json(HTTPStatus.FORBIDDEN, "非法路径")
                return
            self._serve_file(candidate)
        except KeyError as exc:
            self._send_error_json(HTTPStatus.NOT_FOUND, str(exc.args[0]))
        except Exception as exc:
            self._send_error_json(HTTPStatus.INTERNAL_SERVER_ERROR, str(exc))

    def do_POST(self) -> None:
        if not self._check_access(mutating=True):
            return
        parsed = urlparse(self.path)
        path = unquote(parsed.path)

        try:
            if path == "/api/assets/upload":
                ctype = self.headers.get("Content-Type", "")
                raw = self._read_body()
                fields, files = parse_multipart(ctype, raw)
                mode = (fields.get("mode", ["auto"])[0] or "auto").strip()
                name = (fields.get("name", [""])[0] or "").strip()
                license_id = (fields.get("license", ["cc0"])[0] or "cc0").strip()
                author = (fields.get("author", [""])[0] or "").strip()
                source_url = (fields.get("sourceUrl", [""])[0] or "").strip()
                stage = (fields.get("stage", ["free_kitbash"])[0] or "free_kitbash").strip()
                notes = (fields.get("notes", [""])[0] or "").strip()
                tags_raw = fields.get("tags", [""])[0]
                tags = [t.strip() for t in re.split(r"[,，\s]+", tags_raw) if t.strip()]

                created = self.server.store.import_files(
                    files,
                    mode=mode,
                    name=name,
                    license_id=license_id,
                    author=author,
                    source_url=source_url,
                    stage=stage,
                    tags=tags,
                    notes=notes,
                )

                # Optional immediate bind to a target slot (when dragging straight onto a slot card!)
                slot_id = (fields.get("bindSlotId", [""])[0] or "").strip()
                append_mode = (fields.get("append", ["0"])[0] or "0") in ("1", "true")
                if slot_id and created:
                    slot_type = self._find_slot_type(slot_id)
                    matching_ids = [
                        a["id"]
                        for a in created
                        if a["type"] == slot_type or (slot_type == "material" and a["type"] == "image")
                    ]
                    if matching_ids:
                        self.server.store.bind_slot(
                            slot_id,
                            matching_ids,
                            slot_type=slot_type,
                            append=append_mode,
                        )

                self._send_json(
                    HTTPStatus.CREATED,
                    {"created": created, "bootstrap": self._build_bootstrap()},
                )
                return

            m_attach = re.fullmatch(r"/api/assets/([^/]+)/attach", path)
            if m_attach:
                asset_id = m_attach.group(1)
                ctype = self.headers.get("Content-Type", "")
                raw = self._read_body()
                fields, files = parse_multipart(ctype, raw)
                if not files:
                    raise ValueError("未提供附挂文件")
                role = (fields.get("role", ["auto"])[0] or "auto").strip()
                updated = None
                for fname, fbytes in files:
                    updated = self.server.store.attach_file_to_asset(asset_id, fname, fbytes, role=role)
                self._send_json(HTTPStatus.OK, {"asset": updated, "bootstrap": self._build_bootstrap()})
                return

            m_trash = re.fullmatch(r"/api/assets/([^/]+)/(trash|restore)", path)
            if m_trash:
                asset_id, action = m_trash.group(1), m_trash.group(2)
                updated = self.server.store.trash_asset(asset_id, trashed=(action == "trash"))
                self._send_json(HTTPStatus.OK, {"asset": updated, "bootstrap": self._build_bootstrap()})
                return

            if path == "/api/slots":
                body = self._read_json_body()
                created = self.server.store.create_custom_slot(
                    slot_id=str(body.get("id", "")),
                    name=str(body.get("name", "")),
                    asset_type=str(body.get("type", "audio")),
                    group=str(body.get("group", "自定义槽位")),
                    description=str(body.get("description", "")),
                    default_params=body.get("defaultParams"),
                )
                self._send_json(HTTPStatus.CREATED, {"slot": created, "bootstrap": self._build_bootstrap()})
                return

            m_bind = re.fullmatch(r"/api/slots/([^/]+)/bind", path)
            if m_bind:
                slot_id = m_bind.group(1)
                body = self._read_json_body()
                slot_type = self._find_slot_type(slot_id)
                asset_ids = body.get("assetIds")
                if asset_ids is None and body.get("assetId"):
                    asset_ids = [body["assetId"]]
                if not isinstance(asset_ids, list):
                    raise ValueError("需要提供 assetIds 列表")
                binding = self.server.store.bind_slot(
                    slot_id,
                    [str(x) for x in asset_ids],
                    slot_type=slot_type,
                    params=body.get("params"),
                    append=bool(body.get("append", False)),
                )
                self._send_json(HTTPStatus.OK, {"binding": binding, "bootstrap": self._build_bootstrap()})
                return

            m_unbind = re.fullmatch(r"/api/slots/([^/]+)/unbind", path)
            if m_unbind:
                slot_id = m_unbind.group(1)
                self.server.store.unbind_slot(slot_id)
                self._send_json(HTTPStatus.OK, {"bootstrap": self._build_bootstrap()})
                return

            m_hist = re.fullmatch(r"/api/slots/([^/]+)/restore-history", path)
            if m_hist:
                slot_id = m_hist.group(1)
                body = self._read_json_body()
                slot_type = self._find_slot_type(slot_id)
                binding = self.server.store.restore_slot_history(
                    slot_id, str(body.get("historyId", "")), slot_type=slot_type
                )
                self._send_json(HTTPStatus.OK, {"binding": binding, "bootstrap": self._build_bootstrap()})
                return

            if path == "/api/sync":
                body = self._read_json_body()
                summary = sync_to_game(
                    self.server.project_root,
                    self.server.store,
                    write_legacy_art=bool(body.get("writeLegacyArt", False)),
                )
                self._send_json(HTTPStatus.OK, {"summary": summary, "bootstrap": self._build_bootstrap()})
                return

            self._send_error_json(HTTPStatus.NOT_FOUND, f"未知接口: {path}")
        except KeyError as exc:
            self._send_error_json(HTTPStatus.NOT_FOUND, str(exc.args[0]))
        except ValueError as exc:
            self._send_error_json(HTTPStatus.BAD_REQUEST, str(exc))
        except Exception as exc:
            self._send_error_json(HTTPStatus.INTERNAL_SERVER_ERROR, str(exc))

    def do_PATCH(self) -> None:
        if not self._check_access(mutating=True):
            return
        parsed = urlparse(self.path)
        path = unquote(parsed.path)
        try:
            m_asset = re.fullmatch(r"/api/assets/([^/]+)", path)
            if m_asset:
                asset_id = m_asset.group(1)
                body = self._read_json_body()
                updated = self.server.store.update_asset(asset_id, body)
                self._send_json(HTTPStatus.OK, {"asset": updated, "bootstrap": self._build_bootstrap()})
                return

            m_slot_params = re.fullmatch(r"/api/slots/([^/]+)/params", path)
            if m_slot_params:
                slot_id = m_slot_params.group(1)
                body = self._read_json_body()
                slot_type = self._find_slot_type(slot_id)
                binding = self.server.store.update_slot_params(slot_id, slot_type, body.get("params", body))
                self._send_json(HTTPStatus.OK, {"binding": binding, "bootstrap": self._build_bootstrap()})
                return

            self._send_error_json(HTTPStatus.NOT_FOUND, f"未知接口: {path}")
        except KeyError as exc:
            self._send_error_json(HTTPStatus.NOT_FOUND, str(exc.args[0]))
        except ValueError as exc:
            self._send_error_json(HTTPStatus.BAD_REQUEST, str(exc))
        except Exception as exc:
            self._send_error_json(HTTPStatus.INTERNAL_SERVER_ERROR, str(exc))

    def do_DELETE(self) -> None:
        if not self._check_access(mutating=True):
            return
        parsed = urlparse(self.path)
        path = unquote(parsed.path)
        try:
            m_asset = re.fullmatch(r"/api/assets/([^/]+)", path)
            if m_asset:
                self.server.store.delete_asset_permanently(m_asset.group(1))
                self._send_json(HTTPStatus.OK, {"bootstrap": self._build_bootstrap()})
                return

            m_slot = re.fullmatch(r"/api/slots/([^/]+)", path)
            if m_slot:
                self.server.store.delete_custom_slot(m_slot.group(1))
                self._send_json(HTTPStatus.OK, {"bootstrap": self._build_bootstrap()})
                return

            self._send_error_json(HTTPStatus.NOT_FOUND, f"未知接口: {path}")
        except KeyError as exc:
            self._send_error_json(HTTPStatus.NOT_FOUND, str(exc.args[0]))
        except Exception as exc:
            self._send_error_json(HTTPStatus.INTERNAL_SERVER_ERROR, str(exc))


def create_server(
    host: str = DEFAULT_HOST,
    port: int = DEFAULT_PORT,
    hub_root: Path | None = None,
    project_root: Path | None = None,
    store: AssetHubStore | None = None,
    allowed_network: ipaddress.IPv4Network | None = None,
) -> AssetHubServer:
    resolved_hub = (hub_root or Path(__file__).resolve().parent.parent).resolve()
    resolved_project = (project_root or resolved_hub.parent.parent).resolve()
    shared_store = store or AssetHubStore(resolved_hub, resolved_project)
    public_dir = resolved_hub / "public"
    return AssetHubServer(
        (host, port),
        shared_store,
        public_dir,
        resolved_project,
        allowed_network=allowed_network,
    )


def create_servers(
    *,
    host: str = DEFAULT_HOST,
    port: int = DEFAULT_PORT,
    network_address: str | None = None,
    allow_network: str | None = None,
    hub_root: Path | None = None,
    project_root: Path | None = None,
) -> list[AssetHubServer]:
    """Create loopback server plus optional LAN/VPN listener sharing the same store."""
    lan_cfg: tuple[str, ipaddress.IPv4Network] | None = None
    if network_address or allow_network:
        if not network_address or not allow_network:
            raise ValueError("启用局域网访问时，必须同时指定 --network-address 与 --allow-network（例如 10.144.144.3 与 10.144.144.0/24）")
        net_ip = validate_network_address(network_address)
        net_cidr = validate_allow_network(allow_network)
        if ipaddress.IPv4Address(net_ip) not in net_cidr:
            raise ValueError(f"监听地址 {net_ip} 不在允许网段 {net_cidr} 内")
        lan_cfg = (net_ip, net_cidr)

    resolved_hub = (hub_root or Path(__file__).resolve().parent.parent).resolve()
    resolved_project = (project_root or resolved_hub.parent.parent).resolve()
    shared_store = AssetHubStore(resolved_hub, resolved_project)
    public_dir = resolved_hub / "public"

    servers: list[AssetHubServer] = [
        AssetHubServer((host, port), shared_store, public_dir, resolved_project)
    ]

    if lan_cfg is not None:
        net_ip, net_cidr = lan_cfg
        try:
            lan_server = AssetHubServer(
                (net_ip, port),
                shared_store,
                public_dir,
                resolved_project,
                allowed_network=net_cidr,
                allowed_hostnames={net_ip},
            )
        except OSError:
            servers[0].server_close()
            raise
        servers.append(lan_server)

    return servers
