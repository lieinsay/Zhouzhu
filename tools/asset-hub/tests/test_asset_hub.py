"""Automated tests for Zhouzhu Asset Hub (storage, PBR/ZIP import, bindings, HTTP API, game sync)."""

from __future__ import annotations

import io
import json
import struct
import sys
import tempfile
import threading
import unittest
import urllib.error
import urllib.request
import wave
import zipfile
from pathlib import Path

HUB_ROOT = Path(__file__).resolve().parent.parent
if str(HUB_ROOT) not in sys.path:
    sys.path.insert(0, str(HUB_ROOT))

from hub.http_server import create_server, create_servers, parse_multipart, validate_allow_network, validate_network_address
from hub.storage import AssetHubStore


def make_tiny_png() -> bytes:
    """Valid 1x1 RGBA PNG bytes."""
    import zlib

    def chunk(tag: bytes, data: bytes) -> bytes:
        crc = zlib.crc32(tag + data) & 0xFFFFFFFF
        return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", crc)

    ihdr = struct.pack(">IIBBBBB", 1, 1, 8, 6, 0, 0, 0)
    raw = zlib.compress(b"\x00\x20\x80\x60\xff")
    return b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", ihdr) + chunk(b"IDAT", raw) + chunk(b"IEND", b"")


def make_tiny_wav(duration_sec: float = 0.25, rate: int = 22050) -> bytes:
    buf = io.BytesIO()
    with wave.open(buf, "wb") as wf:
        wf.setnchannels(1)
        wf.setsampwidth(2)
        wf.setframerate(rate)
        nframes = int(duration_sec * rate)
        wf.writeframes(b"\x00\x00" * nframes)
    return buf.getvalue()


def make_tiny_glb() -> bytes:
    gltf = json.dumps({"asset": {"version": "2.0"}}).encode("utf-8")
    while len(gltf) % 4 != 0:
        gltf += b" "
    bin_chunk = b"\x00\x00\x00\x00"
    total = 12 + 8 + len(gltf) + 8 + len(bin_chunk)
    return (
        struct.pack("<III", 0x46546C67, 2, total)
        + struct.pack("<II", len(gltf), 0x4E4F534A)
        + gltf
        + struct.pack("<II", len(bin_chunk), 0x004E4942)
        + bin_chunk
    )


def make_pbr_zip() -> bytes:
    png = make_tiny_png()
    buf = io.BytesIO()
    with zipfile.ZipFile(buf, "w") as zf:
        zf.writestr("Wood049_1K/Wood049_1K_Color.png", png)
        zf.writestr("Wood049_1K/Wood049_1K_NormalGL.png", png)
        zf.writestr("Wood049_1K/Wood049_1K_Roughness.png", png)
        zf.writestr("Wood049_1K/Wood049_1K_AmbientOcclusion.png", png)
        zf.writestr("__MACOSX/._junk.png", png)
        zf.writestr("../evil.png", png)
    return buf.getvalue()


def encode_multipart(fields: dict[str, str], files: list[tuple[str, bytes]]) -> tuple[str, bytes]:
    boundary = "----ZhouzhuHubBoundary7f3a"
    chunks: list[bytes] = []
    for k, v in fields.items():
        chunks.append(
            f'--{boundary}\r\nContent-Disposition: form-data; name="{k}"\r\n\r\n{v}\r\n'.encode("utf-8")
        )
    for fname, raw in files:
        chunks.append(
            f'--{boundary}\r\nContent-Disposition: form-data; name="files"; filename="{fname}"\r\n'
            f"Content-Type: application/octet-stream\r\n\r\n".encode("utf-8")
            + raw
            + b"\r\n"
        )
    chunks.append(f"--{boundary}--\r\n".encode("utf-8"))
    return f"multipart/form-data; boundary={boundary}", b"".join(chunks)


class AssetHubTests(unittest.TestCase):
    def setUp(self) -> None:
        self.tmp = tempfile.TemporaryDirectory()
        self.root = Path(self.tmp.name)
        self.project_root = self.root / "project"
        self.hub_root = self.root / "hub"
        self.public_dir = HUB_ROOT / "public"

        # Seed realistic mock game/art/ files
        art_dir = self.project_root / "game" / "art"
        (art_dir / "materials" / "wood").mkdir(parents=True)
        (art_dir / "models" / "actors").mkdir(parents=True)
        (art_dir / "materials" / "wood" / "v1.png").write_bytes(make_tiny_png())
        (art_dir / "models" / "actors" / "hero.glb").write_bytes(make_tiny_glb())

        (art_dir / "scene-slots.json").write_text(
            json.dumps({"materials": {"wood": {"name": "木材", "tileMetres": 0.5}}, "characters": {}}),
            encoding="utf-8",
        )
        (art_dir / "model-slots.json").write_text(
            json.dumps({"slots": {"actor.young_male": {"name": "青年男性", "heightMetres": 1.78}}}),
            encoding="utf-8",
        )
        (art_dir / "bindings.json").write_text(
            json.dumps(
                {
                    "schemaVersion": 1,
                    "bindings": {
                        "material.wood": {
                            "version": "v1",
                            "path": "res://art/materials/wood/v1.png",
                            "surface": {"tileMetres": 0.5, "channels": ["baseColor"]},
                        }
                    },
                }
            ),
            encoding="utf-8",
        )
        (art_dir / "model-bindings.json").write_text(
            json.dumps(
                {
                    "schemaVersion": 1,
                    "bindings": {
                        "actor.young_male": {
                            "version": "v1",
                            "path": "res://art/models/actors/hero.glb",
                            "scale": 1.0,
                            "animations": ["idle", "walk"],
                            "gripPose": {"Thumb": [0, 0, 0, 1]},
                        }
                    },
                }
            ),
            encoding="utf-8",
        )

        self.store = AssetHubStore(self.hub_root, self.project_root)

    def tearDown(self) -> None:
        self.tmp.cleanup()

    def test_multipart_utf8_filename_parsing(self) -> None:
        ctype, body = encode_multipart({"license": "cc0"}, [("溪流_近景.wav", b"RIFFtest")])
        fields, files = parse_multipart(ctype, body)
        self.assertEqual(fields["license"], ["cc0"])
        self.assertEqual(files, [("溪流_近景.wav", b"RIFFtest")])

    def test_zip_pbr_import_and_path_traversal_guard(self) -> None:
        created = self.store.import_files(
            [("Wood049_1K.zip", make_pbr_zip())],
            license_id="cc0",
            author="ambientCG",
        )
        self.assertEqual(len(created), 1)
        mat = created[0]
        self.assertEqual(mat["type"], "material")
        self.assertEqual(set(mat["files"].keys()), {"albedo", "normal", "roughness", "ao"})
        self.assertFalse((self.hub_root / "evil.png").exists())

    def test_model_and_blend_pairing_plus_attach(self) -> None:
        created = self.store.import_files(
            [("waterwheel.glb", make_tiny_glb()), ("waterwheel.blend", b"BLENDER")],
            license_id="original",
        )
        self.assertEqual(len(created), 1)
        mdl = created[0]
        self.assertEqual(mdl["type"], "model")
        self.assertEqual(len(mdl["sourceFiles"]), 1)
        self.assertEqual(mdl["sourceFiles"][0]["name"], "waterwheel.blend")

        # Attach another source file
        updated = self.store.attach_file_to_asset(mdl["id"], "waterwheel_v2.blend", b"BLENDER2")
        self.assertEqual(len(updated["sourceFiles"]), 2)

    def test_audio_variants_history_trash_and_game_sync(self) -> None:
        a1 = self.store.import_files(
            [("step_water_1.wav", make_tiny_wav(0.25))],
            license_id="cc_by",
            author="FreesoundUser",
            source_url="https://freesound.org/s/1",
        )[0]
        a2 = self.store.import_files(
            [("step_water_2.wav", make_tiny_wav(0.30))],
            license_id="placeholder_only",
        )[0]
        self.assertAlmostEqual(a1["meta"]["durationSec"], 0.25, places=2)

        # Bind + append multi-variant audio
        self.store.bind_slot("audio.sfx.footstep_water", [a1["id"]], slot_type="audio")
        b2 = self.store.bind_slot("audio.sfx.footstep_water", [a2["id"]], slot_type="audio", append=True)
        self.assertEqual(b2["assetIds"], [a1["id"], a2["id"]])

        # Restore previous 1-variant history
        hist = self.store.snapshot()["history"]["audio.sfx.footstep_water"]
        self.assertEqual(len(hist), 1)
        restored = self.store.restore_slot_history("audio.sfx.footstep_water", hist[0]["id"], slot_type="audio")
        self.assertEqual(restored["assetIds"], [a1["id"]])

        # Re-bind both and run HTTP server tests + Sync to Game
        self.store.bind_slot("audio.sfx.footstep_water", [a1["id"], a2["id"]], slot_type="audio")
        mat = self.store.import_files([("Wood049.zip", make_pbr_zip())], license_id="cc0")[0]
        self.store.bind_slot("material.wood", [mat["id"]], slot_type="material", params={"tileMetres": 2.0})
        mdl = self.store.import_files([("hero_new.glb", make_tiny_glb())], license_id="cc0", author="Quaternius")[0]
        self.store.bind_slot("actor.young_male", [mdl["id"]], slot_type="model", params={"scale": 1.05})

        server = create_server(host="127.0.0.1", port=0, hub_root=self.hub_root, project_root=self.project_root)
        # Share public dir explicitly
        server.public_dir = self.public_dir
        port = server.server_address[1]
        thread = threading.Thread(target=server.serve_forever, daemon=True)
        thread.start()
        try:
            base = f"http://127.0.0.1:{port}"
            with urllib.request.urlopen(f"{base}/") as r:
                self.assertEqual(r.status, 200)
                self.assertIn("舟渚资产台", r.read().decode("utf-8"))

            with urllib.request.urlopen(f"{base}/api/bootstrap") as r:
                boot = json.loads(r.read().decode("utf-8"))
                self.assertGreaterEqual(len(boot["slots"]), 18)

            # Audio HTTP Range streaming test
            req = urllib.request.Request(f"{base}/media/{a1['file']}", headers={"Range": "bytes=0-15"})
            with urllib.request.urlopen(req) as r:
                self.assertEqual(r.status, 206)
                self.assertEqual(len(r.read()), 16)

            # Sync preview copyright check
            with urllib.request.urlopen(f"{base}/api/sync/preview") as r:
                plan = json.loads(r.read().decode("utf-8"))
                self.assertEqual(plan["totalBoundSlots"], 3)
                self.assertEqual(len(plan["unsafeItems"]), 1)  # a2 is placeholder_only
                self.assertGreaterEqual(len(plan["creditItems"]), 1)  # a1 is cc_by

            # Execute sync INCLUDING legacy safe update
            sync_req = urllib.request.Request(
                f"{base}/api/sync",
                data=json.dumps({"writeLegacyArt": True}).encode("utf-8"),
                headers={"Content-Type": "application/json"},
                method="POST",
            )
            with urllib.request.urlopen(sync_req) as r:
                res = json.loads(r.read().decode("utf-8"))
                self.assertEqual(res["summary"]["exportedSlots"], 3)

            # Verify unified manifest + CREDITS.md
            manifest = json.loads((self.project_root / "game" / "assets" / "manifest.json").read_text(encoding="utf-8"))
            self.assertIn("audio.sfx.footstep_water", manifest["slots"])
            self.assertEqual(len(manifest["slots"]["audio.sfx.footstep_water"]["variants"]), 2)
            self.assertIn("normal", manifest["slots"]["material.wood"]["maps"])
            credits_text = (self.project_root / "game" / "assets" / "CREDITS.md").read_text(encoding="utf-8")
            self.assertIn("FreesoundUser", credits_text)

            # Verify legacy model-bindings preserved gripPose & animations and created backup!
            legacy_models = json.loads(
                (self.project_root / "game" / "art" / "model-bindings.json").read_text(encoding="utf-8")
            )
            hero = legacy_models["bindings"]["actor.young_male"]
            self.assertEqual(hero["animations"], ["idle", "walk"])
            self.assertEqual(hero["gripPose"], {"Thumb": [0, 0, 0, 1]})
            self.assertTrue(hero["path"].startswith("res://art/models/hub/actor.young_male/"))
            self.assertTrue(any((self.hub_root / "workspace" / "backups").glob("model-bindings.*.json")))
        finally:
            server.shutdown()
            server.server_close()
            thread.join(timeout=2)

    def test_http_upload_bind_custom_slot_and_trash_roundtrip(self) -> None:
        server = create_server(host="127.0.0.1", port=0, hub_root=self.hub_root, project_root=self.project_root)
        server.public_dir = self.public_dir
        port = server.server_address[1]
        thread = threading.Thread(target=server.serve_forever, daemon=True)
        thread.start()
        try:
            base = f"http://127.0.0.1:{port}"
            # 1. Create custom slot
            req_slot = urllib.request.Request(
                f"{base}/api/slots",
                data=json.dumps({"id": "audio.sfx.waterwheel", "name": "水车木轴", "type": "audio", "group": "水工"}).encode("utf-8"),
                headers={"Content-Type": "application/json"},
                method="POST",
            )
            with urllib.request.urlopen(req_slot) as r:
                self.assertEqual(r.status, 201)

            # 2. Multipart upload + direct bind to custom slot with UTF-8 filename
            ctype, body = encode_multipart(
                {"license": "cc0", "author": "Freesound", "bindSlotId": "audio.sfx.waterwheel"},
                [("水车吱呀.wav", make_tiny_wav(0.4))],
            )
            req_up = urllib.request.Request(
                f"{base}/api/assets/upload",
                data=body,
                headers={"Content-Type": ctype},
                method="POST",
            )
            with urllib.request.urlopen(req_up) as r:
                self.assertEqual(r.status, 201)
                up_res = json.loads(r.read().decode("utf-8"))
                aid = up_res["created"][0]["id"]
                slot = next(s for s in up_res["bootstrap"]["slots"] if s["id"] == "audio.sfx.waterwheel")
                self.assertEqual([a["id"] for a in slot["boundAssets"]], [aid])

            # 3. PATCH asset metadata + PATCH slot params
            req_patch = urllib.request.Request(
                f"{base}/api/assets/{aid}",
                data=json.dumps({"name": "木水车循环音", "tags": ["水车", "木头"]}).encode("utf-8"),
                headers={"Content-Type": "application/json"},
                method="PATCH",
            )
            with urllib.request.urlopen(req_patch) as r:
                self.assertEqual(json.loads(r.read().decode("utf-8"))["asset"]["name"], "木水车循环音")

            req_params = urllib.request.Request(
                f"{base}/api/slots/audio.sfx.waterwheel/params",
                data=json.dumps({"params": {"volumeDb": -8.5, "loop": True}}).encode("utf-8"),
                headers={"Content-Type": "application/json"},
                method="PATCH",
            )
            with urllib.request.urlopen(req_params) as r:
                p = json.loads(r.read().decode("utf-8"))["binding"]["params"]
                self.assertEqual(p["volumeDb"], -8.5)
                self.assertTrue(p["loop"])

            # 4. Trash asset detaches cleanly, restore brings it back to library
            with urllib.request.urlopen(urllib.request.Request(f"{base}/api/assets/{aid}/trash", method="POST")) as r:
                boot = json.loads(r.read().decode("utf-8"))["bootstrap"]
                slot = next(s for s in boot["slots"] if s["id"] == "audio.sfx.waterwheel")
                self.assertEqual(slot["status"], "empty")

            with urllib.request.urlopen(urllib.request.Request(f"{base}/api/assets/{aid}/restore", method="POST")) as r:
                self.assertFalse(json.loads(r.read().decode("utf-8"))["asset"]["trashed"])

            # 5. Delete custom slot
            with urllib.request.urlopen(urllib.request.Request(f"{base}/api/slots/audio.sfx.waterwheel", method="DELETE")) as r:
                boot = json.loads(r.read().decode("utf-8"))["bootstrap"]
                self.assertFalse(any(s["id"] == "audio.sfx.waterwheel" for s in boot["slots"]))
        finally:
            server.shutdown()
            server.server_close()
            thread.join(timeout=2)

    def test_lan_dual_listener_and_access_control(self) -> None:
        """Verify validation, dual-listener shared store, CIDR restriction, Host & Origin guards."""
        with self.assertRaises(ValueError):
            validate_network_address("0.0.0.0")
        with self.assertRaises(ValueError):
            validate_network_address("127.0.0.1")
        with self.assertRaises(ValueError):
            validate_allow_network("0.0.0.0/0")
        with self.assertRaises(ValueError):
            create_servers(network_address="10.144.144.3", allow_network="192.168.1.0/24", hub_root=self.hub_root, project_root=self.project_root)

        # Test dual listener on real 10.144.144.3 if present, otherwise verify CIDR rejection via loopback
        import ipaddress
        server_strict = create_server(
            host="127.0.0.1",
            port=0,
            hub_root=self.hub_root,
            project_root=self.project_root,
            allowed_network=ipaddress.IPv4Network("10.144.144.0/24"),
        )
        server_strict.public_dir = self.public_dir
        port_s = server_strict.server_address[1]
        t_s = threading.Thread(target=server_strict.serve_forever, daemon=True)
        t_s.start()
        try:
            # 127.0.0.1 client is NOT inside 10.144.144.0/24 -> must receive 403
            with self.assertRaises(urllib.error.HTTPError) as ctx:
                urllib.request.urlopen(f"http://127.0.0.1:{port_s}/api/bootstrap")
            self.assertEqual(ctx.exception.code, 403)
        finally:
            server_strict.shutdown()
            server_strict.server_close()
            t_s.join(timeout=2)

        # Cross-origin write rejection check on normal server
        server_ok = create_server(host="127.0.0.1", port=0, hub_root=self.hub_root, project_root=self.project_root)
        server_ok.public_dir = self.public_dir
        port_ok = server_ok.server_address[1]
        t_ok = threading.Thread(target=server_ok.serve_forever, daemon=True)
        t_ok.start()
        try:
            bad_origin = urllib.request.Request(
                f"http://127.0.0.1:{port_ok}/api/slots",
                data=json.dumps({"name": "x", "type": "audio"}).encode("utf-8"),
                headers={"Content-Type": "application/json", "Origin": "http://evil.example"},
                method="POST",
            )
            with self.assertRaises(urllib.error.HTTPError) as ctx:
                urllib.request.urlopen(bad_origin)
            self.assertEqual(ctx.exception.code, 403)
        finally:
            server_ok.shutdown()
            server_ok.server_close()
            t_ok.join(timeout=2)

        # Live dual-listener check binding actual EasyTier IP 10.144.144.3 when available on host
        try:
            servers = create_servers(
                host="127.0.0.1",
                port=0,
                network_address="10.144.144.3",
                allow_network="10.144.144.0/24",
                hub_root=self.hub_root,
                project_root=self.project_root,
            )
        except OSError:
            return

        for s in servers:
            s.public_dir = self.public_dir
        threads = [threading.Thread(target=s.serve_forever, daemon=True) for s in servers]
        for t in threads:
            t.start()
        try:
            opener = urllib.request.build_opener(urllib.request.ProxyHandler({}))
            p_local = servers[0].server_address[1]
            p_lan = servers[1].server_address[1]
            # Write via LAN listener, verify visible on loopback listener (shared store!)
            req = urllib.request.Request(
                f"http://10.144.144.3:{p_lan}/api/slots",
                data=json.dumps({"id": "audio.sfx.lan_ping", "name": "局域网测试", "type": "audio"}).encode("utf-8"),
                headers={"Content-Type": "application/json", "Origin": f"http://10.144.144.3:{p_lan}"},
                method="POST",
            )
            with opener.open(req) as r:
                self.assertEqual(r.status, 201)
            with opener.open(f"http://127.0.0.1:{p_local}/api/slots") as r:
                slot_ids = {s["id"] for s in json.loads(r.read().decode("utf-8"))["slots"]}
                self.assertIn("audio.sfx.lan_ping", slot_ids)
        finally:
            for s in servers:
                s.shutdown()
                s.server_close()
            for t in threads:
                t.join(timeout=2)

    def test_real_project_slot_discovery_readonly(self) -> None:
        """Smoke-test real Zhouzhu game/art/ slot discovery without writing anything to game/."""
        real_project = HUB_ROOT.parent.parent
        server = create_server(host="127.0.0.1", port=0, hub_root=self.hub_root, project_root=real_project)
        server.public_dir = self.public_dir
        port = server.server_address[1]
        thread = threading.Thread(target=server.serve_forever, daemon=True)
        thread.start()
        try:
            base = f"http://127.0.0.1:{port}"
            with urllib.request.urlopen(f"{base}/api/bootstrap") as r:
                boot = json.loads(r.read().decode("utf-8"))
            slot_ids = {s["id"] for s in boot["slots"]}
            self.assertIn("audio.ambience.stream", slot_ids)
            self.assertIn("material.wood", slot_ids)
            self.assertIn("actor.young_male", slot_ids)
            # Confirm existing game art preview URL actually serves HTTP 200
            wood = next(s for s in boot["slots"] if s["id"] == "material.wood")
            if wood["gameExisting"] and wood["gameExisting"]["exists"]:
                with urllib.request.urlopen(f"{base}{wood['gameExisting']['previewUrl']}") as r:
                    self.assertEqual(r.status, 200)
                    self.assertGreater(len(r.read()), 0)
        finally:
            server.shutdown()
            server.server_close()
            thread.join(timeout=2)


if __name__ == "__main__":
    unittest.main()
