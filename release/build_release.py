#!/usr/bin/env python3
"""
ZanPS 统一跨端发布打包入口（收拢至 zan-lang/scripts/zan_release_pipeline.py）。

用法：
  python3 release/build_release.py --list
  python3 release/build_release.py --profile local-dev --bundle-app --codesign -
  python3 release/build_release.py --profile local-dev --target win-x64 --archive-zip
  python3 release/build_release.py --profile example-private --pack-update --version 1.0.1
"""

import os
import pathlib
import sys

APP_REPO = pathlib.Path(__file__).resolve().parents[1]
SDK_DIR = pathlib.Path(os.environ.get("ZAN_SDK", str(APP_REPO.parent / "zan-lang")))
sys.path.insert(0, str(SDK_DIR / "scripts"))

from zan_release_pipeline import AppReleaseSpec, run_profile_release_cli  # noqa: E402

SPEC = AppReleaseSpec(
    app_key="ps",
    default_title="Zan Photo Studio",
    default_exec="ZanPS",
    default_bundle_id="com.zan.ps",
    app_repo=APP_REPO,
    embeds=("src/ZanPS.html=ZanPS.html",),
    source_dirs=("src",),
)

if __name__ == "__main__":
    sys.dont_write_bytecode = True
    sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
    from verify_compliance import ensure_compliant  # noqa: E402

    ensure_compliant(APP_REPO, quiet=True)
    raise SystemExit(run_profile_release_cli(SPEC))
