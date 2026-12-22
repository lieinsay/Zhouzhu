#!/usr/bin/env python3
"""Start the local Zhouzhu Asset Hub web service (2D / PBR Material / 3D Model / Audio)."""

from __future__ import annotations

import argparse
import sys
import threading
import webbrowser
from pathlib import Path

from hub.config import DEFAULT_HOST, DEFAULT_PORT
from hub.http_server import create_servers


def main() -> int:
    parser = argparse.ArgumentParser(description="舟渚资产台：统一管理 2D 图片、PBR 材质、3D 模型与音频资产")
    parser.add_argument("--host", default=DEFAULT_HOST, help=f"本机监听地址（默认 {DEFAULT_HOST}）")
    parser.add_argument("--port", type=int, default=DEFAULT_PORT, help=f"监听端口（默认 {DEFAULT_PORT}）")
    parser.add_argument("--network-address", default=None, help="额外监听的局域网/VPN IPv4（例如 10.144.144.3）")
    parser.add_argument("--allow-network", default=None, help="允许访问的局域网/VPN 网段 CIDR（例如 10.144.144.0/24）")
    parser.add_argument("--open", action="store_true", help="启动后自动在本机默认浏览器打开")
    args = parser.parse_args()

    hub_root = Path(__file__).resolve().parent
    project_root = hub_root.parent.parent

    try:
        servers = create_servers(
            host=args.host,
            port=args.port,
            network_address=args.network_address,
            allow_network=args.allow_network,
            hub_root=hub_root,
            project_root=project_root,
        )
    except (ValueError, OSError) as exc:
        print(f"启动失败：{exc}", file=sys.stderr)
        return 1

    local_url = f"http://{args.host}:{args.port}"
    print(f"舟渚资产台已启动：")
    print(f"  本机访问：{local_url}")
    if len(servers) > 1:
        lan_addr, lan_port = servers[1].server_address[0], servers[1].server_address[1]
        print(f"  局域网访问：http://{lan_addr}:{lan_port}（仅放行 {servers[1].allowed_network}）")
    print(f"  本地素材目录：{servers[0].store.library_dir}")
    print("按 Ctrl+C 停止服务。")

    if args.open:
        webbrowser.open(local_url)

    extra_threads: list[threading.Thread] = []
    for extra in servers[1:]:
        t = threading.Thread(target=extra.serve_forever, daemon=True)
        t.start()
        extra_threads.append(t)

    try:
        servers[0].serve_forever()
    except KeyboardInterrupt:
        print("\n正在关闭舟渚资产台...")
    finally:
        for extra in servers[1:]:
            extra.shutdown()
            extra.server_close()
        for t in extra_threads:
            t.join(timeout=2)
        servers[0].server_close()
    return 0


if __name__ == "__main__":
    sys.exit(main())
