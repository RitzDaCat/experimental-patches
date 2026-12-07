import hashlib
import shutil
import unittest
import pytest

import support

pytestmark = pytest.mark.feature("package-versioning", 37)


ROOT = support.ROOT


class PackageVersioningTest(support.TestCase):
    def values(self):
        script = """
            source PKGBUILD
            printf '%s\n' "$pkgver-$pkgrel" "$_kwin_latency_revision"
        """
        output = support.run(
            ["bash", "-c", script],
            cwd=ROOT,
            check=True,
            capture_output=True,
        ).stdout.splitlines()
        return output[0], output[1]

    def future_versions(self, version):
        # The base is a CachyOS rebuild (6.8.4-1.1) or, when CachyOS carries
        # none, the Arch package (6.8.4-1); a later release of either wins.
        pkgver, pkgrel = version.split("-", 1)
        distro, _, local = pkgrel.partition(".")
        major, minor, patch = (int(part) for part in pkgver.split("."))
        rebuild = f"{pkgver}-{distro}.{int(local) + 1}" if local else f"{pkgver}-{distro}.1"
        suffix = ".1" if local else ""
        return (
            rebuild,
            f"{pkgver}-{int(distro) + 1}{suffix}",
            f"{major}.{minor}.{patch + 1}-1{suffix}",
            f"{major}.{minor + 1}.0-1{suffix}",
        )

    def test_source_revision_is_not_pacman_pkgrel(self):
        version, revision = self.values()
        self.assertRegex(version, r"^\d+\.\d+\.\d+-\d+(\.\d+)?$")
        self.assertGreater(int(revision), 0)
        self.assertNotIn(revision, version)

    @unittest.skipUnless(shutil.which("bsdtar"), "bsdtar is required to inspect the package")
    def test_promoted_revision_matches_source_and_candidate_package(self):
        _, source_revision = self.values()
        release = support.release_fields(ROOT)
        package = ROOT / "artifacts" / "packages" / release["CANDIDATE_PACKAGE"]
        if not package.is_file():
            # Built packages are deliberately not committed, so a fresh clone or
            # a CI checkout has nothing to inspect. The source-side assertion
            # below still runs; only the package pairing is unprovable here.
            self.assertGreaterEqual(int(source_revision), int(release["PROJECT_REVISION"]))
            self.skipTest(f"candidate package not built: {package.name}")
        metadata = support.run(
            ["bsdtar", "-xOf", package, ".PKGINFO"],
            cwd=ROOT,
            check=True,
            capture_output=True,
        ).stdout
        package_revision = next(
            line.split("=", 2)[2]
            for line in metadata.splitlines()
            if line.startswith("xdata = kwin-latency-revision=")
        )
        # The promoted revision must describe the package that is actually
        # installable; that pairing is what went stale before.
        self.assertEqual(release["PROJECT_REVISION"], package_revision)
        # PKGBUILD may stage a later revision than the promoted one, but it must
        # never fall behind it, or the source stops reproducing the package.
        self.assertGreaterEqual(int(source_revision), int(release["PROJECT_REVISION"]))

    @unittest.skipUnless(shutil.which("vercmp"), "vercmp is provided by pacman")
    def test_future_repository_releases_supersede_candidate(self):
        version, _ = self.values()
        for future in self.future_versions(version):
            result = support.run(
                ["vercmp", version, future],
                check=True,
                capture_output=True,
            )
            self.assertLess(int(result.stdout), 0, future)

    # An edit to a packaging file without its PKGBUILD sum makes makepkg
    # refuse every build, and CI's makepkg --nobuild is the first to see it.
    def test_every_local_source_matches_its_pinned_sum(self):
        script = """
            startdir=$PWD
            source PKGBUILD
            for index in "${!source[@]}"; do
                [[ ${source[index]} == file://* ]] || continue
                path=${source[index]#file://$startdir/}
                printf '%s %s\\n' "$path" "${sha256sums[index]}"
            done
        """
        output = support.run(["bash", "-c", script], cwd=ROOT, check=True, capture_output=True).stdout
        mismatched = []
        for line in output.splitlines():
            path, pinned = line.split()
            if hashlib.sha256((ROOT / path).read_bytes()).hexdigest() != pinned:
                mismatched.append(path)
        self.assertEqual(mismatched, [])

    def test_pkgbuild_supports_arch_pkgrel_override_and_strict_fuzz_zero(self):
        script = """
            KWIN_LATENCY_PKGREL=1
            source PKGBUILD
            printf '%s\n%s\n' "$pkgver-$pkgrel" "${arch[*]}"
        """
        output = support.run(
            ["bash", "-c", script],
            cwd=ROOT,
            check=True,
            capture_output=True,
        ).stdout.splitlines()
        self.assertEqual(output[0], "6.8.4-1")
        for arch_name in ("x86_64", "x86_64_v3", "x86_64_v4"):
            self.assertIn(arch_name, output[1].split())
        pkgbuild = (ROOT / "PKGBUILD").read_text()
        self.assertIn("--fuzz=0", pkgbuild)
        self.assertNotIn("KWIN_LATENCY_BAKED_KERNEL_RELEASE", pkgbuild)

