"""Exercise ZIP validation and extraction using synthetic local archives."""
from io import BytesIO
from pathlib import Path
from random import Random
import struct
import subprocess
import sys
import tempfile
import zipfile

with tempfile.TemporaryDirectory() as folder:
    root = Path(folder)
    for index, extra in enumerate([None, "../bad.exe", "templates/bad.dll", "ClientConfig.ini",
                                    "UPDATER.EXE", "file.txt", "a/b.exe", "C:bad.exe", "CON.exe", "bad?.exe"]):
        path = root / f"fixture-{index}.zip"
        with zipfile.ZipFile(path, "w", compression=zipfile.ZIP_DEFLATED) as archive:
            archive.writestr("lis_workbench.exe", b"synthetic-app")
            archive.writestr("Updater.exe", b"synthetic-updater")
            if extra:
                archive.writestr(extra, b"bad")
        subprocess.run([sys.argv[1], str(path), "valid" if extra is None else "invalid"], check=True)
    path = root / "not-a-zip.zip"
    path.write_bytes(b"no zip data")
    subprocess.run([sys.argv[1], str(path), "invalid"], check=True)

    # Exercise several input and output buffers and empty entries.
    random = Random(42)
    files = {"lis_workbench.exe": bytes(random.getrandbits(8) for _ in range(256 * 1024)),
             "Updater.exe": b"updater" * 65536, "empty.dll": b""}

    class Unseekable(BytesIO):
        def seek(self, *args):
            raise OSError("nonseekable ZIP output")

    for method, stream in [(zipfile.ZIP_STORED, BytesIO()),
                           (zipfile.ZIP_DEFLATED, BytesIO()),
                           (zipfile.ZIP_DEFLATED, Unseekable())]:
        with zipfile.ZipFile(stream, "w", compression=method) as archive:
            for name, data in files.items():
                archive.writestr(name, data)
        path = root / "archive.zip"
        path.write_bytes(stream.getvalue())
        target = root / f"expanded-{method}-{type(stream).__name__}"
        subprocess.run([sys.argv[1], str(path), "valid", str(target)], check=True)
        assert {p.name: p.read_bytes() for p in target.iterdir()} == files

        # A pre-existing extraction directory must be left untouched.
        subprocess.run([sys.argv[1], str(path), "invalid", str(target)], check=True)
        assert {p.name: p.read_bytes() for p in target.iterdir()} == files

        damaged = bytearray(stream.getvalue())
        central = struct.unpack_from("<I", damaged, len(damaged) - 6)[0]
        second = central + 46 + len("lis_workbench.exe")
        damaged[second + 16] ^= 1  # Break the CRC after a file has been extracted.
        path.write_bytes(damaged)
        failed_target = root / "failed-extraction"
        subprocess.run([sys.argv[1], str(path), "invalid", str(failed_target)], check=True)
        assert not failed_target.exists()

        if method == zipfile.ZIP_DEFLATED:
            damaged = bytearray(stream.getvalue())
            name_size, extra_size = struct.unpack_from("<HH", damaged, 26)
            damaged[30 + name_size + extra_size] |= 0b110  # Reserved DEFLATE block type.
            path.write_bytes(damaged)
            subprocess.run([sys.argv[1], str(path), "invalid", str(failed_target)], check=True)
            assert not failed_target.exists()

    subprocess.run([sys.argv[1], str(root / "fixture-1.zip"), "invalid",
                    str(root / "unsafe-extraction")], check=True)
    assert not (root / "unsafe-extraction").exists()
print("C++ package validation and extraction fixtures passed")
