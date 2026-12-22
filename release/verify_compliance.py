#!/usr/bin/env python3
"""Pre-release commercial legal, privacy, open-source attribution & secret-leak gate for ZanPS."""

import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import sys

sys.dont_write_bytecode = True

APP_NAME = 'ZanPS'
REPO_DEPTH = 1
SOURCE_DIRS = ('src',)
REQUIRE_KEYCHAIN = True

LEGAL_DOCS = ("LICENSE", "EULA.md", "PRIVACY.md", "THIRD_PARTY_NOTICES.md")
PLACEHOLDER_TOKENS = ("TODO:", "TBD:", "FIXME:", "<INSERT", "[INSERT", "{{", "XXX_PLACEHOLDER")
SKIP_REPO_DIRS = {
    ".git", "build", ".build", "dist", "publish", "release", "_scratch",
    "node_modules", "__pycache__", ".pytest_cache", ".idea", ".vscode",
    "artifacts", "logs", "tmp", "temp",
}
FORBIDDEN_EXTS = {".pfx", ".p12", ".jks", ".keystore", ".key", ".db", ".sqlite", ".sqlite3"}
FORBIDDEN_FILENAMES = {
    "kc_vault", "kc_vault.bin", "zan_crash.log", "boot_state.ini",
    "window_placement.ini", "consent.json", ".env", ".env.production",
    "id_rsa", "id_ed25519",
}
TEXT_SCAN_EXTS = {".pem", ".crt", ".cer", ".cfg", ".ini", ".json", ".env", ".txt", ".conf", ".yaml", ".yml"}
PRIVATE_KEY_RE = re.compile("-----BEGIN " + r"[A-Z0-9 ]*PRIVATE KEY-----")
COPYLEFT_DECL_RE = re.compile(
    r"(?:License\s*:\s*(?:A?GPL|SSPL)|SPDX-License-Identifier\s*:\s*(?:A?GPL|SSPL)"
    r"|GNU\s+(?:Affero\s+)?General\s+Public\s+License|Server\s+Side\s+Public\s+License"
    r"|\b(?:AGPL-3\.0|GPL-2\.0|GPL-3\.0|SSPL-1\.0)\b)",
    re.IGNORECASE,
)
DIAGNOSTICS_MARKERS = ("CrashGuard", "Zan.Diagnostics", "CrashTelemetry", "StartRecovery")


class ComplianceError(RuntimeError):
    """Raised when pre-release compliance verification fails."""


def _default_repo() -> Path:
    return Path(__file__).resolve().parents[REPO_DEPTH]


def _sha256_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def _verify_legal_docs(repo_root: Path) -> dict:
    digests = {}
    for name in LEGAL_DOCS:
        p = repo_root / name
        if p.is_symlink():
            raise ComplianceError(f"Legal document must not be a symlink: {p}")
        if not p.is_file():
            raise ComplianceError(f"Missing required legal document: {p}")
        raw = p.read_bytes()
        if len(raw) < 256:
            raise ComplianceError(f"Legal document too short ({len(raw)} bytes): {p}")
        try:
            text = raw.decode("utf-8")
        except UnicodeDecodeError as exc:
            raise ComplianceError(f"Legal document is not valid UTF-8 ({p}): {exc}") from exc
        for tok in PLACEHOLDER_TOKENS:
            if tok in text:
                raise ComplianceError(f"Unresolved template placeholder {tok!r} in {p}")
        if name in ("LICENSE", "EULA.md") and "Anthropic" not in text:
            raise ComplianceError(f"{name} is missing mandatory Anthropic restriction clause: {p}")
        if name == "PRIVACY.md" and not any(k in text for k in ("隐私", "Privacy", "本地", "本机")):
            raise ComplianceError(f"PRIVACY.md is missing local-first / privacy disclosure section: {p}")
        if name == "THIRD_PARTY_NOTICES.md":
            if "MIT" not in text:
                raise ComplianceError(f"THIRD_PARTY_NOTICES.md must document permissive MIT attribution: {p}")
            m = COPYLEFT_DECL_RE.search(text)
            if m:
                raise ComplianceError(
                    f"Copyleft license declaration ({m.group(0)!r}) blocked in THIRD_PARTY_NOTICES.md"
                )
        digests[name] = _sha256_bytes(raw)
    return digests


def _scan_tree_for_leaks(base_dir: Path, *, is_stage: bool) -> int:
    scanned = 0
    for root, dirs, files in os.walk(base_dir, followlinks=False):
        if not is_stage:
            dirs[:] = [d for d in dirs if d not in SKIP_REPO_DIRS]
        root_path = Path(root)
        for fname in files:
            fpath = root_path / fname
            rel = fpath.relative_to(base_dir).as_posix()
            lower_name = fname.lower()
            ext = fpath.suffix.lower()
            if fpath.is_symlink():
                continue
            scanned += 1
            if lower_name in FORBIDDEN_FILENAMES or ext in FORBIDDEN_EXTS:
                raise ComplianceError(
                    f"Forbidden runtime/database/certificate file in {'stage' if is_stage else 'repo'}: {rel}"
                )
            if ext in TEXT_SCAN_EXTS and fpath.stat().st_size <= 2 * 1024 * 1024:
                snippet = fpath.read_text(encoding="utf-8", errors="ignore")
                if PRIVATE_KEY_RE.search(snippet):
                    raise ComplianceError(
                        f"Private key PEM material detected in {'stage' if is_stage else 'repo'}: {rel}"
                    )
    return scanned


def _verify_staged_legal_docs(stage_dir: Path, expected_digests: dict) -> str:
    candidate_dirs = [stage_dir, stage_dir / "Contents" / "Resources"]
    for app_bundle in sorted(stage_dir.glob("*.app")):
        candidate_dirs.append(app_bundle / "Contents" / "Resources")
    for cdir in candidate_dirs:
        if all((cdir / name).exists() for name in LEGAL_DOCS):
            for name in LEGAL_DOCS:
                target = cdir / name
                if target.is_symlink() or not target.is_file():
                    raise ComplianceError(f"Staged legal document invalid or symlink: {target}")
                actual = _sha256_bytes(target.read_bytes())
                if actual != expected_digests[name]:
                    raise ComplianceError(
                        f"Staged legal document digest mismatch for {name}: {actual} != {expected_digests[name]}"
                    )
            return str(cdir)
    raise ComplianceError(f"Staged bundle missing 4 legal docs ({', '.join(LEGAL_DOCS)}) under {stage_dir}")


def _verify_source_markers(repo_root: Path) -> dict:
    has_keychain = False
    has_diagnostics = False
    zan_files = 0
    for rel_dir in SOURCE_DIRS:
        sdir = repo_root / rel_dir
        if not sdir.is_dir():
            continue
        for zf in sdir.rglob("*.zan"):
            zan_files += 1
            txt = zf.read_text(encoding="utf-8", errors="ignore")
            if "Keychain" in txt:
                has_keychain = True
            if any(m in txt for m in DIAGNOSTICS_MARKERS):
                has_diagnostics = True
    if zan_files == 0:
        raise ComplianceError(f"No .zan source files found under {SOURCE_DIRS} in {repo_root}")
    if not has_diagnostics:
        raise ComplianceError(f"{APP_NAME} is missing crash/recovery diagnostics guard marker in {SOURCE_DIRS}")
    if REQUIRE_KEYCHAIN and not has_keychain:
        raise ComplianceError(f"{APP_NAME} is missing Zan.Keychain integration marker in {SOURCE_DIRS}")
    return {
        "zanFileCount": zan_files,
        "keychainVerified": has_keychain,
        "keychainRequired": REQUIRE_KEYCHAIN,
        "diagnosticsVerified": has_diagnostics,
    }


def check_compliance(
    repo_root: Path = None,
    *,
    stage_dir: Path = None,
    require_staged_legal: bool = False,
) -> dict:
    repo = (repo_root or _default_repo()).resolve()
    legal_digests = _verify_legal_docs(repo)
    repo_scanned = _scan_tree_for_leaks(repo, is_stage=False)
    markers = _verify_source_markers(repo)
    stage_info = None
    if stage_dir is not None:
        st = Path(stage_dir).resolve()
        if not st.exists():
            raise ComplianceError(f"Stage directory does not exist: {st}")
        stage_scanned = _scan_tree_for_leaks(st, is_stage=True)
        legal_loc = _verify_staged_legal_docs(st, legal_digests) if require_staged_legal else None
        stage_info = {
            "stageDir": str(st),
            "scannedFiles": stage_scanned,
            "stagedLegalDir": legal_loc,
        }
    return {
        "ok": True,
        "app": APP_NAME,
        "repo": str(repo),
        "legalDocs": legal_digests,
        "repoScannedFiles": repo_scanned,
        "securityMarkers": markers,
        "stage": stage_info,
    }


def ensure_compliant(
    repo_root: Path = None,
    *,
    stage_dir: Path = None,
    require_staged_legal: bool = False,
    quiet: bool = False,
) -> dict:
    try:
        report = check_compliance(
            repo_root,
            stage_dir=stage_dir,
            require_staged_legal=require_staged_legal,
        )
    except ComplianceError as exc:
        raise SystemExit(f"[COMPLIANCE_GATE_FAIL] {APP_NAME}: {exc}") from exc
    if not quiet:
        print(
            f"[COMPLIANCE_OK] {APP_NAME}: 4 legal docs verified, "
            f"{report['repoScannedFiles']} files clean, "
            f"diagnostics={report['securityMarkers']['diagnosticsVerified']}, "
            f"keychain={report['securityMarkers']['keychainVerified']}"
        )
    return report


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--repo", type=Path, default=None, help="Override repository root path")
    ap.add_argument("--stage-dir", type=Path, default=None, help="Optional staged bundle directory to scan")
    ap.add_argument("--require-staged-legal", action="store_true", help="Assert all 4 legal docs exist in stage-dir")
    ap.add_argument("--json", action="store_true", help="Print structured JSON compliance report")
    ap.add_argument("--quiet", action="store_true", help="Suppress human-readable status output on pass")
    args = ap.parse_args(argv)
    report = ensure_compliant(
        args.repo,
        stage_dir=args.stage_dir,
        require_staged_legal=args.require_staged_legal,
        quiet=args.quiet or args.json,
    )
    if args.json:
        print(json.dumps(report, ensure_ascii=False, indent=2))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
