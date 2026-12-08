"""Exercise the Windows updater probe and repair without a database."""
from hashlib import sha256
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import time
import zipfile

probe, updater = (Path(value).resolve() for value in sys.argv[1:])

with tempfile.TemporaryDirectory() as temp:
    root = Path(temp)
    good_zip = root / "verified update.zip"
    bad_zip = root / "incompatible update.zip"
    for package, candidate in ((good_zip, updater), (bad_zip, probe)):
        with zipfile.ZipFile(package, "w", compression=zipfile.ZIP_DEFLATED) as archive:
            archive.writestr("lis_workbench.exe", b"untouched app")
            archive.write(candidate, "uPdAtEr.eXe")

    subprocess.run([probe, "timeout", root, probe], check=True, timeout=15)
    for mode in ("missing", "corrupt", "legacy", "hash-mismatch", "bad-candidate", "cancelled"):
        app = root / f"工作台 {mode}"
        app.mkdir()
        installed = app / "Updater.exe"
        if mode == "legacy":
            shutil.copyfile(probe, installed)
        elif mode in ("corrupt", "hash-mismatch", "bad-candidate", "cancelled"):
            installed.write_bytes(b"truncated executable")

        package = bad_zip if mode == "bad-candidate" else good_zip
        digest = sha256(package.read_bytes()).hexdigest()
        prior = installed.read_bytes() if installed.exists() else None
        if mode == "hash-mismatch":
            digest = "0" * 64
        diagnostic = {
            "hash-mismatch": "repair_failed verify_zip",
            "bad-candidate": "repair_failed candidate probe_exit code=0x1",
            "cancelled": "create_process",
        }.get(mode, "repair_succeeded")

        subprocess.run([probe, app, package, digest, diagnostic, mode], check=True, timeout=30)
        expected = updater.read_bytes() if diagnostic == "repair_succeeded" else prior
        assert installed.read_bytes() == expected, mode
        assert list(app.iterdir()) == [installed], mode

    app = root / "interrupted update"
    app.mkdir()
    installed = app / "Updater.exe"
    shutil.copyfile(updater, installed)
    (app / "lis_workbench.exe").write_bytes(b"old app")
    (app / "restart-fixture").touch()
    package = root / "LISWorkbench-v2026.12.09-win7-win11.zip"
    with zipfile.ZipFile(package, "w", compression=zipfile.ZIP_DEFLATED) as archive:
        archive.write(probe, "lis_workbench.exe")
        archive.write(probe, "Updater.exe")
    manifest = root / "manifest.json"
    manifest.write_text(json.dumps({
        "appId": "lis-workbench", "version": "v2026.12.09", "channel": "stable",
        "minUpdaterVersion": "1.1.0", "package": {
            "file": package.name, "size": package.stat().st_size,
            "sha256": sha256(package.read_bytes()).hexdigest(),
        },
    }), encoding="utf-8")
    command = [installed, "--app-dir", app, "--package-file", package, "--manifest", manifest]
    log = app / "log" / "updater.log"
    with subprocess.Popen([*command, "--pid", str(os.getpid())], cwd=app) as interrupted:
        try:
            for _ in range(100):
                if log.exists() and b"updater started" in log.read_bytes():
                    break
                time.sleep(0.05)
            else:
                raise AssertionError("updater did not start")
            assert interrupted.poll() is None
        finally:
            interrupted.terminate()
    assert (app / "lis_workbench.exe").read_bytes() == b"old app"
    assert installed.read_bytes() == updater.read_bytes()
    subprocess.run(command, cwd=app, check=True, timeout=30)
    assert b"update completed" in log.read_bytes()
    assert (app / "lis_workbench.exe").read_bytes() == probe.read_bytes()
    assert installed.read_bytes() == updater.read_bytes()
    for _ in range(100):
        if (app / "restarted.txt").exists():
            break
        time.sleep(0.05)
    else:
        raise AssertionError("updated app was not restarted")

    # ShellExecute starts the replacement asynchronously. Wait for Windows to
    # release the image before TemporaryDirectory removes the test installation.
    for _ in range(100):
        try:
            (app / "lis_workbench.exe").unlink()
            break
        except PermissionError:
            time.sleep(0.05)
    else:
        raise AssertionError("restarted test application did not release its executable")
