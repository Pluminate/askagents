#!/usr/bin/env python3
"""Universal UI verification capture & geometry audit script for Pluminate Pro AI Harness.

Supports:
  - android : Captures screen via `adb exec-out screencap -p` + UI hierarchy via `uiautomator dump`
              and runs deterministic overlap, clipping, padding, and touch-target checks.
  - ios     : Captures booted iOS Simulator via `xcrun simctl io booted screenshot`.
  - desktop : Captures running macOS app window via `screencapture -x -l <wid>`.
  - web     : Captures a localhost URL via headless Chrome/Chromium.
  - auto    : Auto-detects target from project files and connected devices.

Outputs a single JSON object to stdout:
  {
    "ok": true|false,
    "target": "android|ios|desktop|web",
    "screenshot": "/abs/path/to/screenshot.png",
    "hierarchy": "/abs/path/to/ui_tree.xml",
    "geometryIssues": ["..."],
    "error": ""
  }
"""

import argparse
import json
import os
import re
import shutil
import socket
import subprocess
import sys
import xml.etree.ElementTree as ET
from pathlib import Path


def run_cmd(cmd, timeout=15, capture_binary=False):
    try:
        p = subprocess.run(
            cmd,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            timeout=timeout,
            text=not capture_binary,
        )
        return p.returncode, p.stdout, p.stderr
    except Exception as exc:
        return -1, b"" if capture_binary else "", str(exc)


def has_adb_device():
    if not shutil.which("adb"):
        return False
    code, out, _ = run_cmd(["adb", "devices"], timeout=5)
    if code != 0:
        return False
    for line in out.splitlines()[1:]:
        parts = line.strip().split()
        if len(parts) >= 2 and parts[1] == "device":
            return True
    return False


def has_ios_sim():
    if not shutil.which("xcrun"):
        return False
    code, out, _ = run_cmd(["xcrun", "simctl", "list", "devices", "booted"], timeout=5)
    return code == 0 and "Booted" in out


def read_rust_package_name(project_dir: Path):
    for cargo in (project_dir / "src-tauri" / "Cargo.toml", project_dir / "Cargo.toml"):
        if not cargo.exists():
            continue
        try:
            text = cargo.read_text(encoding="utf-8", errors="ignore")
            m = re.search(r'^\s*name\s*=\s*"([^"]+)"', text, re.MULTILINE)
            if m:
                return m.group(1).strip()
        except Exception:
            pass
    return ""


def find_listening_local_url(ports=(8080, 3000, 1420, 5173)):
    for port in ports:
        try:
            with socket.create_connection(("127.0.0.1", port), timeout=0.25):
                return f"http://127.0.0.1:{port}"
        except OSError:
            continue
    return ""


def has_desktop_marker(project_dir: Path):
    """True for native desktop projects (including one-level monorepos)."""
    markers = (
        "CMakeLists.txt", "CMakePresets.json", "meson.build",
        "src-tauri/Cargo.toml", "Cargo.toml",
    )
    if any((project_dir / marker).exists() for marker in markers):
        return True
    if any(project_dir.glob("*.pro")) or any(project_dir.glob("*.xcodeproj")):
        return True
    try:
        return any(
            child.is_dir()
            and (child / "CMakeLists.txt").exists()
            for child in project_dir.iterdir()
            if not child.name.startswith(".")
        )
    except OSError:
        return False


def detect_target(project_dir: Path, url: str):
    if url:
        return "web"
    is_android = (
        (project_dir / "app" / "src" / "main" / "AndroidManifest.xml").exists()
        or (project_dir / "android" / "app" / "src" / "main" / "AndroidManifest.xml").exists()
        or (project_dir / "build.gradle").exists()
        or (project_dir / "build.gradle.kts").exists()
        or (project_dir / "settings.gradle").exists()
        or (project_dir / "settings.gradle.kts").exists()
        or (project_dir / "android" / "build.gradle").exists()
        or (project_dir / "android" / "build.gradle.kts").exists()
        or (project_dir / "android" / "settings.gradle").exists()
        or (project_dir / "android" / "settings.gradle.kts").exists()
    )
    if is_android and has_adb_device():
        return "android"
    if (project_dir / "ios").exists() and has_ios_sim():
        return "ios"
    if has_desktop_marker(project_dir):
        return "desktop"
    if (project_dir / "Cargo.toml").exists() or (project_dir / "src-tauri" / "Cargo.toml").exists():
        # Rust web apps (Leptos/Yew/Dioxus Web/Axum/Actix) if a local server is listening
        if not (project_dir / "src-tauri" / "Cargo.toml").exists():
            local_url = find_listening_local_url()
            if local_url:
                return "web"
        return "desktop"
    # Never infer Android from a connected emulator alone: a stray emulator on
    # the machine must not hijack a desktop project's auto-detection.
    return "desktop"


BOUNDS_RE = re.compile(r"\[(-?\d+),(-?\d+)\]\[(-?\d+),(-?\d+)\]")


def audit_android_hierarchy(xml_text: str):
    """Run deterministic UI checks on Android uiautomator XML for overlaps, clipping, and cramped padding."""
    issues = []
    if not xml_text.strip():
        return issues
    try:
        root = ET.fromstring(xml_text)
    except ET.ParseError:
        return issues

    def parse_bounds(bstr):
        m = BOUNDS_RE.match(bstr or "")
        if not m:
            return None
        return tuple(int(g) for g in m.groups())

    # Estimate screen bounds from root node
    screen_w, screen_h = 0, 0
    for node in root.iter("node"):
        b = parse_bounds(node.attrib.get("bounds", ""))
        if b:
            screen_w = max(screen_w, b[2])
            screen_h = max(screen_h, b[3])

    for parent in root.iter():
        children = []
        for ch in list(parent):
            if ch.tag != "node":
                continue
            b = parse_bounds(ch.attrib.get("bounds", ""))
            if not b:
                continue
            x1, y1, x2, y2 = b
            w, h = x2 - x1, y2 - y1
            if w <= 0 or h <= 0:
                continue
            label = (
                ch.attrib.get("text")
                or ch.attrib.get("content-desc")
                or ch.attrib.get("resource-id", "").split("/")[-1]
                or ch.attrib.get("class", "").split(".")[-1]
            )
            clickable = ch.attrib.get("clickable") == "true"

            # Off-screen / clipped check
            if x1 < 0 or y1 < 0 or (screen_w > 0 and x2 > screen_w + 2) or (screen_h > 0 and y2 > screen_h + 2):
                issues.append(f"Clipped/off-screen element '{label}' bounds=[{x1},{y1}][{x2},{y2}] (screen {screen_w}x{screen_h})")

            # Tiny touch target check (< 36px on clickable controls)
            if clickable and (w < 36 or h < 36):
                issues.append(f"Small touch target '{label}' ({w}x{h}px, recommend >= 48dp)")

            children.append((label, x1, y1, x2, y2, clickable, bool(ch.attrib.get("text"))))

        # Pairwise sibling overlap check (for text/clickable siblings)
        for i in range(len(children)):
            l1, ax1, ay1, ax2, ay2, c1, t1 = children[i]
            if not (c1 or t1):
                continue
            a1 = (ax2 - ax1) * (ay2 - ay1)
            for j in range(i + 1, len(children)):
                l2, bx1, by1, bx2, by2, c2, t2 = children[j]
                if not (c2 or t2):
                    continue
                ox = max(0, min(ax2, bx2) - max(ax1, bx1))
                oy = max(0, min(ay2, by2) - max(ay1, by1))
                inter = ox * oy
                if inter <= 0:
                    continue
                a2 = (bx2 - bx1) * (by2 - by1)
                ratio = inter / max(1, min(a1, a2))
                if ratio > 0.20:
                    issues.append(
                        f"Overlapping siblings '{l1}' and '{l2}' ({int(ratio * 100)}% overlap)"
                    )

    # Deduplicate and cap
    seen = set()
    unique = []
    for it in issues:
        if it not in seen:
            seen.add(it)
            unique.append(it)
        if len(unique) >= 15:
            break
    return unique


def capture_android(out_dir: Path, stem: str):
    if not has_adb_device():
        return {"ok": False, "target": "android", "error": "No connected Android device/emulator found via adb."}

    shot_path = out_dir / f"{stem}.png"
    code, raw, err = run_cmd(["adb", "exec-out", "screencap", "-p"], timeout=15, capture_binary=True)
    if code != 0 or not raw:
        return {"ok": False, "target": "android", "error": f"adb screencap failed: {err}"}
    shot_path.write_bytes(raw)

    # Dump UI hierarchy for deterministic layout/overlap/padding audit
    xml_path = out_dir / f"{stem}.xml"
    issues = []
    run_cmd(["adb", "shell", "uiautomator", "dump", "/sdcard/pluminate_ui.xml"], timeout=10)
    c2, xml_out, _ = run_cmd(["adb", "exec-out", "cat", "/sdcard/pluminate_ui.xml"], timeout=10)
    if c2 == 0 and "<hierarchy" in xml_out:
        xml_path.write_text(xml_out, encoding="utf-8")
        issues = audit_android_hierarchy(xml_out)
    else:
        xml_path = None

    return {
        "ok": True,
        "target": "android",
        "screenshot": str(shot_path),
        "hierarchy": str(xml_path) if xml_path else "",
        "geometryIssues": issues,
        "error": "",
    }


def capture_ios(out_dir: Path, stem: str):
    if not has_ios_sim():
        return {"ok": False, "target": "ios", "error": "No booted iOS Simulator found via xcrun simctl."}
    shot_path = out_dir / f"{stem}.png"
    code, _, err = run_cmd(["xcrun", "simctl", "io", "booted", "screenshot", str(shot_path)], timeout=15)
    if code != 0 or not shot_path.exists():
        return {"ok": False, "target": "ios", "error": f"simctl screenshot failed: {err}"}
    return {"ok": True, "target": "ios", "screenshot": str(shot_path), "hierarchy": "", "geometryIssues": [], "error": ""}


def capture_web(out_dir: Path, stem: str, url: str):
    target_url = url or "http://localhost:3000"
    chrome = (
        shutil.which("google-chrome")
        or shutil.which("chromium")
        or ("/Applications/Google Chrome.app/Contents/MacOS/Google Chrome"
            if os.path.exists("/Applications/Google Chrome.app/Contents/MacOS/Google Chrome")
            else None)
    )
    if not chrome:
        return {"ok": False, "target": "web", "error": "Chrome/Chromium not found for headless web capture."}
    shot_path = out_dir / f"{stem}.png"
    code, _, err = run_cmd(
        [chrome, "--headless=new", "--disable-gpu", "--window-size=1280,800", f"--screenshot={shot_path}", target_url],
        timeout=20,
    )
    if code != 0 or not shot_path.exists():
        return {"ok": False, "target": "web", "error": f"Headless Chrome screenshot failed: {err}"}
    return {"ok": True, "target": "web", "screenshot": str(shot_path), "hierarchy": "", "geometryIssues": [], "error": ""}


def capture_desktop(out_dir: Path, stem: str, app_name: str, project_dir: Path):
    """Capture only the window of the app built/run from this project (never the whole desktop)."""
    shot_path = out_dir / f"{stem}.png"
    if sys.platform == "darwin":
        # Match a normal on-screen window whose process executable/bundle lives
        # under the project, or whose owner name matches the project/app name.
        # Pick the largest matching normal window (the main app window), not a
        # dialog, menu, terminal, or the desktop itself.
        swift_code = (
            "import AppKit\n"
            "import CoreGraphics\n"
            "import Foundation\n"
            f"let projectPath = {json.dumps(str(project_dir), ensure_ascii=False)}\n"
            f"let filter = {json.dumps(app_name.lower(), ensure_ascii=False)}\n"
            "let root = URL(fileURLWithPath: projectPath).standardizedFileURL.path\n"
            "let prefix = root.hasSuffix(\"/\") ? root : root + \"/\"\n"
            "var pids = Set<Int32>()\n"
            "for app in NSWorkspace.shared.runningApplications {\n"
            "    var match = false\n"
            "    if let exe = app.executableURL?.standardizedFileURL.path, exe.hasPrefix(prefix) { match = true }\n"
            "    if let bundle = app.bundleURL?.standardizedFileURL.path, bundle.hasPrefix(prefix) { match = true }\n"
            "    if !filter.isEmpty {\n"
            "        let name = (app.localizedName ?? \"\").lowercased()\n"
            "        let exeName = (app.executableURL?.lastPathComponent ?? \"\").lowercased()\n"
            "        if name.contains(filter) || exeName.contains(filter) { match = true }\n"
            "    }\n"
            "    if match { pids.insert(app.processIdentifier) }\n"
            "}\n"
            "let list = CGWindowListCopyWindowInfo([.optionOnScreenOnly, .excludeDesktopElements], kCGNullWindowID) as? [[String: Any]] ?? []\n"
            "var best: (Int, Double, String)? = nil\n"
            "for w in list {\n"
            "    let owner = (w[kCGWindowOwnerName as String] as? String) ?? \"\"\n"
            "    let pidValue = (w[kCGWindowOwnerPID as String] as? Int32) ?? Int32((w[kCGWindowOwnerPID as String] as? Int) ?? -1)\n"
            "    let bounds = (w[kCGWindowBounds as String] as? [String: Any]) ?? [:]\n"
            "    let width = (bounds[\"Width\"] as? Double) ?? 0\n"
            "    let height = (bounds[\"Height\"] as? Double) ?? 0\n"
            "    let layer = (w[kCGWindowLayer as String] as? Int) ?? 0\n"
            "    if layer != 0 || width <= 350 || height <= 200 { continue }\n"
            "    let nameMatch = !filter.isEmpty && owner.lowercased().contains(filter)\n"
            "    guard pids.contains(pidValue) || nameMatch, let wid = w[kCGWindowNumber as String] as? Int else { continue }\n"
            "    let area = width * height\n"
            "    if best == nil || area > best!.1 { best = (wid, area, owner) }\n"
            "}\n"
            'if let b = best { print("\\(b.0)\\t\\(b.2)") }\n'
        )
        code, wid_out, err = run_cmd(["swift", "-e", swift_code], timeout=20)
        parts = wid_out.strip().split("\t", 1)
        wid = parts[0].strip()
        owner = parts[1].strip() if len(parts) > 1 else app_name
        if code == 0 and wid.isdigit():
            c2, _, cap_err = run_cmd(["screencapture", "-x", "-l", wid, str(shot_path)], timeout=10)
            if c2 == 0 and shot_path.exists():
                return {"ok": True, "target": "desktop", "app": owner, "screenshot": str(shot_path),
                        "hierarchy": "", "geometryIssues": [], "error": ""}
            return {"ok": False, "target": "desktop", "app": owner,
                    "error": f"macOS captured window {wid} but saving it failed: {cap_err}"}
        detail = err.strip() or "no matching window"
        return {"ok": False, "target": "desktop", "app": app_name,
                "error": f"No on-screen window found for '{app_name}' (project: {project_dir}): {detail}. "
                         "Launch the app being verified and retry. Full-desktop screenshots are disabled."}
    return {"ok": False, "target": "desktop", "error": f"Desktop capture not implemented for platform {sys.platform}"}



def main():
    parser = argparse.ArgumentParser(description="Capture & audit app UI for Pluminate Pro AI Harness")
    parser.add_argument("--project", default=".", help="Project root directory")
    parser.add_argument("--target", default="auto", choices=["auto", "android", "ios", "desktop", "web"])
    parser.add_argument("--out-dir", default="", help="Directory to save screenshot & XML")
    parser.add_argument("--stem", default="ui_verify", help="Base filename")
    parser.add_argument("--app", default="", help="Desktop app window name filter (auto-detected if empty)")
    parser.add_argument("--screenshot", default="", help="Use an already-captured app-window screenshot (desktop only)")
    parser.add_argument("--url", default="", help="Web app URL")
    parser.add_argument("--audit-xml", default="", help="Audit an existing Android uiautomator XML file (for testing)")
    args = parser.parse_args()

    if args.audit_xml:
        xml_text = Path(args.audit_xml).read_text(encoding="utf-8")
        print(json.dumps({"ok": True, "target": "android", "geometryIssues": audit_android_hierarchy(xml_text)}))
        return 0

    project_dir = Path(args.project).resolve()
    out_dir = Path(args.out_dir) if args.out_dir else (project_dir / ".pluminate" / "ai" / "verify")
    out_dir.mkdir(parents=True, exist_ok=True)

    rust_pkg = read_rust_package_name(project_dir)
    app_filter = args.app or rust_pkg or project_dir.name
    url = args.url or (find_listening_local_url() if rust_pkg and not (project_dir / "src-tauri").exists() else "")

    if args.screenshot:
        shot = Path(args.screenshot)
        if not shot.exists():
            print(json.dumps({"ok": False, "target": "desktop", "app": app_filter,
                              "error": f"Provided screenshot does not exist: {shot}"}))
            return 1
        print(json.dumps({"ok": True, "target": "desktop", "app": app_filter,
                          "screenshot": str(shot), "hierarchy": "", "geometryIssues": [], "error": ""}))
        return 0

    target = detect_target(project_dir, url) if args.target == "auto" else args.target
    if target == "android":
        res = capture_android(out_dir, args.stem)
    elif target == "ios":
        res = capture_ios(out_dir, args.stem)
    elif target == "web":
        res = capture_web(out_dir, args.stem, url)
    else:
        res = capture_desktop(out_dir, args.stem, app_filter, project_dir)

    print(json.dumps(res))
    return 0 if res.get("ok") else 1


if __name__ == "__main__":
    sys.exit(main())
