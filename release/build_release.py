#!/usr/bin/env python3
"""
ZanPS 商业化 / 私有化发布打包脚本（四端统一配置格式）。

用法：
  python3 release/build_release.py --list
  python3 release/build_release.py --profile local-dev --bundle-app
  python3 release/build_release.py --config /path/to/profile.json --bundle-app
  python3 release/build_release.py               # 交互选择 release/profiles/ 下的配置
"""

import argparse
import json
import os
import pathlib
import plistlib
import shutil
import subprocess
import sys
import tempfile

APP_KEY = 'ps'
DEFAULT_TITLE = 'Zan Photo Studio'
DEFAULT_EXEC = 'ZanPS'
DEFAULT_BUNDLE_ID = 'com.zan.ps'
HTML_EMBED = 'src/ZanPS.html=ZanPS.html'

RELEASE_DIR = pathlib.Path(__file__).resolve().parent
APP_REPO = RELEASE_DIR.parent
PROFILES_DIR = RELEASE_DIR / "profiles"
WORKSPACE_ROOT = APP_REPO.parent

ZANC_BIN = pathlib.Path(os.environ.get("ZANC_BIN", str(WORKSPACE_ROOT / "zan-lang" / "build" / "zanc")))
STDLIB_DIR = pathlib.Path(os.environ.get("ZAN_STDLIB_DIR", str(WORKSPACE_ROOT / "zan-lang" / "stdlib")))
PACKAGES_DIR = pathlib.Path(os.environ.get("ZAN_PACKAGES_DIR", str(WORKSPACE_ROOT / "zan-packages-split")))
LLVM_LIB_DIR = pathlib.Path(os.environ.get("ZAN_LLVM_LIB_DIR", str(pathlib.Path.home() / ".homebrew" / "opt" / "llvm" / "lib")))


def discover_profiles():
    items = []
    if PROFILES_DIR.is_dir():
        for entry in sorted(PROFILES_DIR.iterdir()):
            if entry.is_dir() and (entry / "profile.json").is_file():
                items.append((entry.name, entry / "profile.json"))
    return items


def choose_profile():
    items = discover_profiles()
    if not items:
        print(f"未在 {PROFILES_DIR} 找到任何 profile.json", file=sys.stderr)
        sys.exit(1)
    print(f"{DEFAULT_EXEC} 可用发布配置：")
    for idx, (name, p) in enumerate(items, 1):
        try:
            d = json.loads(p.read_text(encoding="utf-8"))
            app_d = (d.get("apps") or {}).get(APP_KEY) or {}
            title = app_d.get("appTitle") or d.get("appTitle") or DEFAULT_TITLE
            srv = d.get("accountServerUrl") or "-"
            print(f"  [{idx}] {name}  (标题: {title}, 授权服务: {srv})")
        except Exception:
            print(f"  [{idx}] {name}")
    raw = input("请输入编号或配置文件路径: ").strip()
    if raw.isdigit():
        i = int(raw) - 1
        if 0 <= i < len(items):
            return items[i][1]
    p = pathlib.Path(raw).expanduser()
    if p.is_dir() and (p / "profile.json").is_file():
        return p / "profile.json"
    if p.is_file():
        return p
    print(f"无效选择或路径不存在: {raw}", file=sys.stderr)
    sys.exit(1)


def resolve_profile_path(args):
    if args.config:
        p = pathlib.Path(args.config).expanduser().resolve()
        if p.is_dir() and (p / "profile.json").is_file():
            return p / "profile.json"
        if not p.is_file():
            print(f"配置文件不存在: {p}", file=sys.stderr)
            sys.exit(1)
        return p
    if args.profile:
        p = PROFILES_DIR / args.profile / "profile.json"
        if not p.is_file():
            print(f"未找到 profile '{args.profile}': {p}", file=sys.stderr)
            sys.exit(1)
        return p
    return choose_profile()


def resolve_rel(base_dir: pathlib.Path, val: str):
    if not val:
        return None
    p = pathlib.Path(val).expanduser()
    return p if p.is_absolute() else (base_dir / p).resolve()


def load_pubkey_pem(profile: dict, base_dir: pathlib.Path) -> str:
    pem = (profile.get("entitlementPublicKeyPem") or "").strip()
    if pem:
        return pem + "\n"
    kf = profile.get("entitlementPublicKeyFile") or ""
    if kf:
        kp = resolve_rel(base_dir, kf)
        if kp and kp.is_file():
            return kp.read_text(encoding="utf-8").strip() + "\n"
        print(f"[WARN] 公钥文件不存在: {kp}", file=sys.stderr)
    return ""


def convert_png_to_icns(png_path: pathlib.Path, out_icns: pathlib.Path):
    with tempfile.TemporaryDirectory(prefix="zan_iconset_") as td:
        iconset = pathlib.Path(td) / "AppIcon.iconset"
        iconset.mkdir()
        for s in [16, 32, 64, 128, 256, 512]:
            subprocess.run(["sips", "-z", str(s), str(s), str(png_path), "--out", str(iconset / f"icon_{s}x{s}.png")],
                           check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
            s2 = s * 2
            subprocess.run(["sips", "-z", str(s2), str(s2), str(png_path), "--out", str(iconset / f"icon_{s}x{s}@2x.png")],
                           check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        subprocess.run(["iconutil", "-c", "icns", str(iconset), "-o", str(out_icns)],
                       check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)


def write_macos_bundle(app_dir: pathlib.Path, app_title: str, exec_name: str, bundle_id: str,
                       icon_icns: pathlib.Path, icon_png: pathlib.Path):
    contents = app_dir / "Contents"
    res_dir = contents / "Resources"
    res_dir.mkdir(parents=True, exist_ok=True)
    icon_name = ""
    if icon_icns and icon_icns.is_file():
        icon_name = f"{exec_name}.icns"
        shutil.copy2(icon_icns, res_dir / icon_name)
    elif icon_png and icon_png.is_file() and sys.platform == "darwin":
        icon_name = f"{exec_name}.icns"
        try:
            convert_png_to_icns(icon_png, res_dir / icon_name)
        except Exception as exc:
            print(f"[WARN] PNG 转 .icns 失败 ({exc})", file=sys.stderr)
            icon_name = ""
    plist_path = contents / "Info.plist"
    if plist_path.is_file():
        with plist_path.open("rb") as f:
            plist = plistlib.load(f)
    else:
        plist = {
            "CFBundleDevelopmentRegion": "zh_CN",
            "CFBundleInfoDictionaryVersion": "6.0",
            "CFBundlePackageType": "APPL",
            "CFBundleShortVersionString": "1.0.0",
            "CFBundleVersion": "1.0.0",
            "LSMinimumSystemVersion": "11.0",
            "NSHighResolutionCapable": True,
            "NSSupportsAutomaticGraphicsSwitching": True,
        }
    plist["CFBundleExecutable"] = exec_name
    plist["CFBundleIdentifier"] = bundle_id
    plist["CFBundleName"] = app_title
    plist["CFBundleDisplayName"] = app_title
    if icon_name:
        plist["CFBundleIconFile"] = icon_name
    with plist_path.open("wb") as f:
        plistlib.dump(plist, f)


def collect_sources_and_roots():
    roots = ["--no-packages", "--search-root", str(STDLIB_DIR)]
    for src_dir in sorted(PACKAGES_DIR.glob("*/src")):
        if src_dir.parent.name == "zan-mvc":
            continue
        roots.extend(["--search-root", str(src_dir)])

    sources = []
    if APP_KEY == "office":
        sources.extend(sorted(str(p) for p in (APP_REPO / "packages").rglob("*.zan")))
        sources.extend(sorted(str(p) for p in (APP_REPO / "app" / "ZanOffice").glob("*.zan")))
    else:
        if APP_KEY == "mind" and (APP_REPO / "packages").is_dir():
            for pkg_src in sorted((APP_REPO / "packages").glob("*/src")):
                roots.extend(["--search-root", str(pkg_src)])
        sources.extend(sorted(str(p) for p in (APP_REPO / "src").rglob("*.zan")))
    return roots, sources


def main():
    parser = argparse.ArgumentParser(description=f"{DEFAULT_EXEC} 商业化/私有化发布打包工具")
    parser.add_argument("--list", action="store_true", help="列出 release/profiles 下所有可用配置")
    parser.add_argument("--profile", help="使用 release/profiles/<name>/profile.json")
    parser.add_argument("--config", help="指定任意路径的 profile.json（同时兼容单应用配置与四端共享配置）")
    parser.add_argument("--out-dir", help="输出目录（默认 build/release/<profileName>）")
    parser.add_argument("--bundle-app", action="store_true", help="打包为 macOS .app（写入标题、BundleID 与图标）")
    parser.add_argument("--dry-run", action="store_true", help="仅预演配置解析结果，不执行编译")
    args = parser.parse_args()

    if args.list:
        for name, p in discover_profiles():
            print(f"{name}\t{p}")
        return

    profile_path = resolve_profile_path(args)
    base_dir = profile_path.parent
    profile = json.loads(profile_path.read_text(encoding="utf-8"))
    # 兼容两种格式：单应用扁平 profile.json，或包含 apps.<key> 的多应用共享 profile.json
    app_cfg = (profile.get("apps") or {}).get(APP_KEY) or profile

    profile_name = profile.get("profileName") or base_dir.name
    app_title = app_cfg.get("appTitle") or DEFAULT_TITLE
    exec_name = app_cfg.get("executableName") or DEFAULT_EXEC
    bundle_id = app_cfg.get("bundleId") or DEFAULT_BUNDLE_ID
    icon_icns = resolve_rel(base_dir, app_cfg.get("iconIcns") or "")
    icon_png = resolve_rel(base_dir, app_cfg.get("iconPng") or "")

    rel_json = {
        "appTitle": app_title,
        "brandName": profile.get("brandName") or "Zan 套件",
        "vendorName": profile.get("vendorName") or "Zan Software",
        "accountServerUrl": profile.get("accountServerUrl") or "",
        "collabServerUrl": profile.get("collabServerUrl") or "",
        "entitlementPublicKeyPem": load_pubkey_pem(profile, base_dir),
        "allowCustomServer": bool(profile.get("allowCustomServer", False)),
        "allowExternalOverride": bool(profile.get("allowExternalOverride", False)),
    }

    out_dir = pathlib.Path(args.out_dir).expanduser().resolve() if args.out_dir else (APP_REPO / "build" / "release" / profile_name)
    out_dir.mkdir(parents=True, exist_ok=True)
    if args.bundle_app:
        app_bundle = out_dir / f"{exec_name}.app"
        out_bin = app_bundle / "Contents" / "MacOS" / exec_name
        out_bin.parent.mkdir(parents=True, exist_ok=True)
    else:
        out_bin = out_dir / exec_name

    roots, sources = collect_sources_and_roots()
    print(f"==> [{APP_KEY}] 配置={profile_path} 标题='{app_title}' 授权='{rel_json['accountServerUrl']}' -> {out_bin}")
    if args.dry_run:
        preview = {k: (v if k != "entitlementPublicKeyPem" else f"<{len(v)} chars>") for k, v in rel_json.items()}
        print(f"    [DRY-RUN] 源文件数={len(sources)}, 内嵌配置={json.dumps(preview, ensure_ascii=False)}")
        return

    with tempfile.NamedTemporaryFile("w", suffix=f"_{APP_KEY}_release.json", delete=False, encoding="utf-8") as tf:
        json.dump(rel_json, tf, ensure_ascii=False, indent=2)
        tf.write("\n")
        tmp_json = pathlib.Path(tf.name)

    try:
        cmd = [str(ZANC_BIN)] + roots
        if HTML_EMBED:
            cmd.extend(["--embed", HTML_EMBED])
        cmd.extend(["--embed", f"{tmp_json}=zan_release.json", "-o", str(out_bin)])
        cmd.extend(sources)

        env = os.environ.copy()
        env["DYLD_LIBRARY_PATH"] = f"{LLVM_LIB_DIR}:{env.get('DYLD_LIBRARY_PATH', '')}".rstrip(":")
        subprocess.run(cmd, cwd=str(APP_REPO), env=env, check=True)

        if args.bundle_app:
            write_macos_bundle(out_dir / f"{exec_name}.app", app_title, exec_name, bundle_id, icon_icns, icon_png)
            print(f"    [OK] 已生成 macOS 应用包: {out_dir / f'{exec_name}.app'}")
        else:
            size_mb = out_bin.stat().st_size / (1024 * 1024)
            print(f"    [OK] 编译完成: {out_bin} ({size_mb:.1f} MB)")
    finally:
        if tmp_json.exists():
            tmp_json.unlink()


if __name__ == "__main__":
    main()
