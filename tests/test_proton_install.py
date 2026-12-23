# SPDX-License-Identifier: GPL-2.0-only
"""Install and remove small fake Proton packages in disposable Steam folders."""
import hashlib
import json
import os
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

INSTALL = Path(__file__).resolve().parents[1] / "proton/install.sh"
NAME = "proton-cachyos-exp-1.0-r1"
FAKE_CURL = """#!/usr/bin/env bash
while [ $# -gt 0 ]; do
	case $1 in -o) out=$2; shift 2 ;; https://*) url=$1; shift ;; *) shift ;; esac
done
if [ -n "${out:-}" ]; then cp "$RELEASE/${url##*/}" "$out"; else cat "$RELEASE/releases.json"; fi
"""


class ProtonInstallTests(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory(prefix="proton-install-test-", dir="/tmp")
        self.addCleanup(temporary.cleanup)
        self.root = Path(temporary.name)
        self.home = self.root / "home dir"
        self.steam = self.home / ".local/share/Steam"
        self.tools = self.steam / "compatibilitytools.d"
        (self.steam / "steamapps").mkdir(parents=True)
        self.release = self.root / "release"
        self.release.mkdir()
        fake = self.root / "bin/curl"
        fake.parent.mkdir()
        fake.write_text(FAKE_CURL)
        fake.chmod(0o755)

    def package(self, name=NAME, content="one", files=("proton", "compatibilitytool.vdf", "toolmanifest.vdf")):
        tree = self.root / f"tree-{content}" / name
        tree.mkdir(parents=True)
        for file in files:
            (tree / file).write_text(content)
        package = self.release / f"{name}.tar.xz"
        subprocess.run(["tar", "-cJf", package, "-C", tree.parent, name], check=True)
        digest = hashlib.sha512(package.read_bytes()).hexdigest()
        (self.release / f"{name}.sha512sum").write_text(f"{digest}  {package.name}\n")
        return package

    def publish(self, *names):
        base = "https://github.com/o/r/releases/download/t"
        assets = [{"browser_download_url": f"{base}/{n}{end}"} for n in names for end in (".sha512sum", ".tar.xz")]
        (self.release / "releases.json").write_text(json.dumps([{"assets": assets}], indent=2))

    def run_script(self, *args, expected=0):
        env = {"HOME": str(self.home), "PATH": f"{self.root}/bin:{os.environ['PATH']}", "RELEASE": str(self.release)}
        result = subprocess.run([str(INSTALL), *map(str, args)], env=env, capture_output=True, text=True, timeout=20)
        self.assertEqual(result.returncode, expected, result.stdout + result.stderr)
        if self.tools.exists():
            self.assertEqual(list(self.tools.glob(".*")), [], "staging folder left behind")
        return result.stdout + result.stderr

    def test_file_install_list_and_uninstall_keep_other_builds(self):
        other = self.tools / "GE-Proton"
        other.mkdir(parents=True)
        self.run_script("install", "--file", self.package())
        self.assertEqual((self.tools / NAME / "proton").read_text(), "one")
        self.assertEqual(self.run_script("list").strip(), NAME)
        self.run_script("uninstall")
        self.assertEqual(list(self.tools.iterdir()), [other])

    def test_download_picks_newest_or_named_release(self):
        old = "proton-cachyos-exp-0.9-r1"
        self.package()
        self.package(old, "old")
        self.publish(NAME, old)
        self.run_script("install")
        self.run_script("install", old)
        self.assertEqual(self.run_script("list").split(), [old, NAME])
        self.assertIn("more than one", self.run_script("uninstall", expected=1))
        self.assertIn("no release", self.run_script("install", "proton-cachyos-exp-2", expected=1))

    def test_no_release_yet_is_explained(self):
        (self.release / "releases.json").write_text("[]")
        self.assertIn("no packaged build", self.run_script("install", expected=1))

    def test_damaged_package_is_refused(self):
        package = self.package()
        package.write_bytes(package.read_bytes() + b"x")
        self.publish(NAME)
        self.assertIn("checksum mismatch", self.run_script("install", expected=1))
        self.assertFalse((self.tools / NAME).exists())

    def test_foreign_folders_and_paths_are_left_alone(self):
        foreign = self.tools / NAME
        foreign.mkdir(parents=True)
        (foreign / "keep").write_text("mine")
        self.run_script("install", "--reinstall", "--file", self.package(), expected=1)
        self.run_script("uninstall", NAME, expected=1)
        self.run_script("uninstall", "../steamapps", expected=1)
        self.assertEqual((foreign / "keep").read_text(), "mine")
        self.assertTrue((self.steam / "steamapps").is_dir())

    def test_reinstall_replaces_only_when_asked_and_not_in_use(self):
        self.run_script("install", "--file", self.package())
        newer = self.package(content="two")
        self.assertIn("already installed", self.run_script("install", "--file", newer))
        self.assertEqual((self.tools / NAME / "proton").read_text(), "one")
        game = subprocess.Popen([sys.executable, "-c", "input()", f"{self.tools / NAME}/files/bin/wineserver"], stdin=subprocess.PIPE)
        try:
            self.assertIn("close it first", self.run_script("uninstall", expected=1))
            self.assertIn("close it first", self.run_script("install", "--reinstall", "--file", newer, expected=1))
        finally:
            game.communicate(b"\n", timeout=5)
        self.run_script("install", "--reinstall", "--file", newer)
        self.assertEqual((self.tools / NAME / "proton").read_text(), "two")

    def test_package_that_is_not_proton_is_refused(self):
        self.assertIn("not a Proton package", self.run_script("install", "--file", self.package(files=("proton",)), expected=1))

    def test_flatpak_steam(self):
        flatpak = self.home / ".var/app/com.valvesoftware.Steam/data/Steam"
        self.run_script("install", "--flatpak", "--file", self.package(), expected=1)
        (flatpak / "steamapps").mkdir(parents=True)
        self.run_script("install", "--flatpak", "--file", self.release / f"{NAME}.tar.xz")
        self.assertTrue((flatpak / "compatibilitytools.d" / NAME / "proton").is_file())
        self.assertFalse(self.tools.exists())

    def test_printed_remove_command_works_for_another_steam_folder(self):
        other = self.root / "other steam"
        (other / "steamapps").mkdir(parents=True)
        output = self.run_script("install", "--steam-dir", other, "--file", self.package())
        hint = output.split("To remove it: ")[1].strip()
        subprocess.run(hint, shell=True, check=True, capture_output=True, env={**os.environ, "HOME": str(self.home)})
        self.assertEqual(list((other / "compatibilitytools.d").iterdir()), [])


if __name__ == "__main__":
    unittest.main()
