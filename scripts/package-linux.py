#!/usr/bin/env python3
"""Package a native Linux build as an unpack-and-run bundle or a pacman package."""
import os
from pathlib import Path
import re
import shutil
import subprocess
from tempfile import TemporaryDirectory


def checked_output(*args):
    return subprocess.check_output(args, text=True).strip()


def expected_verify_drivers(build_dir):
    cache_path = Path(build_dir) / "CMakeCache.txt"
    tokens = ["sqlite:native", "jdbc"]
    if cache_path.is_file():
        cache_text = cache_path.read_text(encoding="utf-8", errors="ignore")
        def cache_on(name):
            return bool(re.search(rf"^{re.escape(name)}:(?:BOOL|INTERNAL)=(?:ON|TRUE|1)$", cache_text, re.MULTILINE))
        if cache_on("QUESAIL_SSH_ENABLED"):
            tokens.append("ssh")
        if cache_on("QUESAIL_MYSQL_ENABLED"):
            tokens.append("mysql:native")
        if cache_on("QUESAIL_POSTGRES_ENABLED"):
            tokens.append("postgresql:native")
        if cache_on("QUESAIL_WITH_ORACLE"):
            tokens.append("oracle:native")
    return ",".join(tokens)


def strip_binary(path: Path) -> None:
    strip_exe = shutil.which("strip")
    if not strip_exe or not path.is_file():
        return
    res = subprocess.run([strip_exe, "--strip-unneeded", str(path)], check=False)
    if res.returncode != 0:
        subprocess.run([strip_exe, "--strip-debug", str(path)], check=False)


def linked_libraries(binary):
    for line in checked_output("ldd", binary).splitlines():
        if "=> not found" in line:
            raise SystemExit(f"{binary.name}: {line.strip()}")
        match = re.search(r"(?:=>\s+|^\s*)(/[^ ]+)\s+\(", line)
        if match:
            yield Path(match[1])


def _stage_portable_tree(build_dir: Path, app: Path, run_smoke: bool = True) -> str:
    qmake = Path((build_dir / "qt-qmake-path.txt").read_text().strip())
    qt_version = checked_output(qmake, "-query", "QT_VERSION")
    qt_plugins = Path(checked_output(qmake, "-query", "QT_INSTALL_PLUGINS"))
    qt_translations = Path(checked_output(qmake, "-query", "QT_INSTALL_TRANSLATIONS"))
    xcb = qt_plugins / "platforms/libqxcb.so"
    if not xcb.is_file():
        raise SystemExit(f"Linux Qt package needs the XCB platform plugin: {xcb}")
    for name in ("bin", "lib", "plugins/platforms", "translations"):
        (app / name).mkdir(parents=True, exist_ok=True)
    source_root = Path(__file__).resolve().parents[1]
    for name in ("LICENSE", "NOTICE"):
        shutil.copy2(source_root / name, app / name)
    shutil.copy2(source_root / "resources/branding/quesail-256.png", app / "quesail.png")
    executable = build_dir / "quesail"
    shutil.copy2(executable, app / "bin/quesail")
    strip_binary(app / "bin/quesail")
    cli = build_dir / "quesail-cli"
    shutil.copy2(cli, app / "bin/quesail-cli")
    strip_binary(app / "bin/quesail-cli")
    jdbc = build_dir / "jdbc"
    if "QUESAIL_WITH_JDBC:BOOL=ON" in (build_dir / "CMakeCache.txt").read_text():
        target = app / "lib/quesail/jdbc"
        target.mkdir(parents=True, exist_ok=True)
        shutil.copy2(jdbc / "quesail-jdbc-bridge.jar", target)
    libraries = set(linked_libraries(executable)) | set(linked_libraries(cli))
    driver_host = build_dir / "quesail-driver-host"
    if driver_host.is_file():
        shutil.copy2(driver_host, app / "bin/quesail-driver-host")
        strip_binary(app / "bin/quesail-driver-host")
        libraries.update(linked_libraries(driver_host))
    driver_plugins_src = build_dir / "plugins/drivers"
    if driver_plugins_src.is_dir():
        driver_plugins_dst = app / "lib/quesail/plugins/drivers"
        driver_plugins_dst.mkdir(parents=True, exist_ok=True)
        shutil.copytree(driver_plugins_src, driver_plugins_dst, dirs_exist_ok=True)
        for plugin in sorted(driver_plugins_dst.glob("*.so")):
            strip_binary(plugin)
            libraries.update(linked_libraries(plugin))
    for name in ("libqxcb.so", "libqoffscreen.so", "libqwayland-egl.so", "libqwayland-generic.so", "libqwayland.so"):
        plugin = qt_plugins / "platforms" / name
        if plugin.is_file():
            shutil.copy2(plugin, app / "plugins/platforms")
            libraries.update(linked_libraries(plugin))
    allowed_imageformats = {"libqico.so", "libqjpeg.so", "libqsvg.so", "libqgif.so"}
    for category in ("imageformats", "iconengines", "tls", "xcbglintegrations", "wayland-graphics-integration-client", "platforminputcontexts"):
        directory = qt_plugins / category
        if directory.is_dir():
            (app / "plugins" / category).mkdir(parents=True, exist_ok=True)
            for plugin in directory.glob("*.so"):
                if category == "imageformats" and plugin.name not in allowed_imageformats:
                    continue
                shutil.copy2(plugin, app / "plugins" / category)
                libraries.update(linked_libraries(plugin))
    if (qt_translations / "qtbase_zh_CN.qm").exists():
        shutil.copy2(qt_translations / "qtbase_zh_CN.qm", app / "translations")
    i18n_dir = build_dir / "i18n"
    if i18n_dir.is_dir():
        (app / "share/quesail").mkdir(parents=True, exist_ok=True)
        shutil.copytree(i18n_dir, app / "share/quesail/i18n", dirs_exist_ok=True)
    fonts_dir = build_dir / "fonts"
    if not fonts_dir.is_dir():
        fonts_dir = source_root / "resources/fonts"
    if fonts_dir.is_dir():
        (app / "share/quesail/fonts").mkdir(parents=True, exist_ok=True)
        for name in ("Inter-Regular.ttf", "Inter-SemiBold.ttf", "LXGWNeoXiHei.ttf", "OFL-NOTICES.txt"):
            src_font = fonts_dir / name
            if src_font.is_file():
                shutil.copy2(src_font, app / "share/quesail/fonts" / name)
    (app / "share/applications").mkdir(parents=True, exist_ok=True)
    shutil.copy2(source_root / "packaging/linux/quesail.desktop", app / "share/applications/quesail.desktop")
    (app / "share/mime/packages").mkdir(parents=True, exist_ok=True)
    shutil.copy2(source_root / "packaging/linux/quesail-mime.xml", app / "share/mime/packages/quesail.xml")
    for library in libraries:
        # The portable archive uses the distribution's system loader and glibc.
        if not re.match(r"^(?:ld-linux|ld64|lib(?:c|m|mvec|dl|pthread|rt|resolv|util|anl|nss_[^.]*)\.so)", library.name):
            dest = app / "lib" / library.name
            shutil.copy2(library, dest)
            if library.name.startswith("libquesail"):
                strip_binary(dest)
    (app / "bin/qt.conf").write_text("[Paths]\nPrefix=..\n")
    is_qt5 = qt_version.startswith("5.")
    if is_qt5:
        plugin_export = 'export QT_PLUGIN_PATH="$root/plugins${QT_PLUGIN_PATH:+:$QT_PLUGIN_PATH}"\n'
    else:
        plugin_export = (
            'qt_plugins="$root/plugins"\n'
            'for sys_plugins in /usr/lib/x86_64-linux-gnu/qt6/plugins /usr/lib/aarch64-linux-gnu/qt6/plugins /usr/lib64/qt6/plugins /usr/lib/qt6/plugins; do\n'
            '    [ -d "$sys_plugins" ] && qt_plugins="$qt_plugins:$sys_plugins"\n'
            'done\n'
            'export QT_PLUGIN_PATH="$qt_plugins${QT_PLUGIN_PATH:+:$QT_PLUGIN_PATH}"\n'
        )
    for name, binary in (("Quesail", "quesail"), ("quesail-cli", "quesail-cli")):
        launcher = app / name
        launcher.write_text(
            '#!/bin/sh\n'
            'root=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)\n'
            'export LD_LIBRARY_PATH="$root/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"\n'
            f'{plugin_export}'
            f'exec "$root/bin/{binary}" "$@"\n'
        )
        launcher.chmod(0o755)
        if run_smoke:
            offscreen_env = dict(os.environ, QT_QPA_PLATFORM="offscreen")
            subprocess.run([launcher, "--version"], env=offscreen_env, check=True)
            if binary == "quesail":
                subprocess.run([launcher, "--verify-app-icon"], env=offscreen_env, check=True)
                subprocess.run([launcher, "--verify-drivers", expected_verify_drivers(build_dir)], env=offscreen_env, check=True)
    return qt_version


def portable(build_dir, package_dir, label):
    with TemporaryDirectory(prefix="quesail-portable-") as work:
        app = Path(work) / "Quesail"
        _stage_portable_tree(build_dir, app, run_smoke=True)
        subprocess.run(
            ["tar", "-czf", package_dir / f"Quesail-{label}-Portable.tar.gz", "-C", work, "Quesail"],
            env=dict(os.environ, GZIP="-9"),
            check=True,
        )


def portable_deb(build_dir: Path, package_dir: Path, version: str, deb_name: str, min_glibc: str = "2.31") -> None:
    source_root = Path(__file__).resolve().parents[1]
    arch = checked_output("uname", "-m")
    if arch == "x86_64":
        deb_arch = "amd64"
    elif arch == "aarch64":
        deb_arch = "arm64"
    else:
        deb_arch = checked_output("dpkg", "--print-architecture")
    if not deb_name:
        deb_name = f"Quesail-{version}-Linux-glibc{min_glibc.replace('.', '')}-{deb_arch}.deb"
    with TemporaryDirectory(prefix="quesail-portable-deb-") as work:
        root = Path(work) / "pkg"
        app = root / "opt/quesail"
        _stage_portable_tree(build_dir, app, run_smoke=False)
        (root / "usr/bin").mkdir(parents=True, exist_ok=True)
        for cmd, target in (("quesail", "/opt/quesail/Quesail"), ("quesail-cli", "/opt/quesail/quesail-cli")):
            wrapper = root / "usr/bin" / cmd
            wrapper.write_text(f'#!/bin/sh\nexec {target} "$@"\n', encoding="utf-8")
            wrapper.chmod(0o755)
        (root / "usr/share/applications").mkdir(parents=True, exist_ok=True)
        shutil.copy2(source_root / "packaging/linux/quesail.desktop", root / "usr/share/applications/quesail.desktop")
        (root / "usr/share/icons/hicolor/256x256/apps").mkdir(parents=True, exist_ok=True)
        shutil.copy2(source_root / "resources/branding/quesail-256.png", root / "usr/share/icons/hicolor/256x256/apps/quesail.png")
        (root / "usr/share/mime/packages").mkdir(parents=True, exist_ok=True)
        shutil.copy2(source_root / "packaging/linux/quesail-mime.xml", root / "usr/share/mime/packages/quesail.xml")
        (root / "usr/share/doc/quesail").mkdir(parents=True, exist_ok=True)
        shutil.copy2(source_root / "LICENSE", root / "usr/share/doc/quesail/copyright")
        shutil.copy2(source_root / "NOTICE", root / "usr/share/doc/quesail/NOTICE")
        total_bytes = sum(p.stat().st_size for p in root.rglob("*") if p.is_file() and not p.is_symlink())
        installed_kib = max(1, total_bytes // 1024)
        debian_dir = root / "DEBIAN"
        debian_dir.mkdir(parents=True, exist_ok=True)
        (debian_dir / "control").write_text(
            f"Package: quesail\n"
            f"Version: {version}\n"
            f"Section: database\n"
            f"Priority: optional\n"
            f"Architecture: {deb_arch}\n"
            f"Maintainer: Quesail\n"
            f"Installed-Size: {installed_kib}\n"
            f"Depends: libc6 (>= {min_glibc}), libx11-6, libxcb1, libgl1, libfontconfig1\n"
            f"Description: Quesail database workbench (self-contained glibc >= {min_glibc})\n"
            f" Self-contained package compatible with Kylin V10 SP1, Ubuntu 20.04+,\n"
            f" Debian 11+, and other glibc >= {min_glibc} Linux distributions.\n",
            encoding="utf-8",
        )
        hook_script = (
            "#!/bin/sh\n"
            "set -e\n"
            "if command -v update-desktop-database >/dev/null 2>&1; then\n"
            "    update-desktop-database -q /usr/share/applications || true\n"
            "fi\n"
            "if command -v update-mime-database >/dev/null 2>&1; then\n"
            "    update-mime-database /usr/share/mime || true\n"
            "fi\n"
            "if command -v gtk-update-icon-cache >/dev/null 2>&1; then\n"
            "    gtk-update-icon-cache -q -t -f /usr/share/icons/hicolor || true\n"
            "fi\n"
        )
        for hook in ("postinst", "postrm"):
            hook_path = debian_dir / hook
            hook_path.write_text(hook_script, encoding="utf-8")
            hook_path.chmod(0o755)
        package_dir.mkdir(parents=True, exist_ok=True)
        output_deb = package_dir / deb_name
        res = subprocess.run(["dpkg-deb", "--build", "--root-owner-group", str(root), str(output_deb)], check=False)
        if res.returncode != 0:
            subprocess.run(["dpkg-deb", "--build", str(root), str(output_deb)], check=True)
        if checked_output("dpkg-deb", "-f", str(output_deb), "Version") != version:
            raise SystemExit(f"Unexpected deb version in {output_deb}")
        subprocess.run(["dpkg-deb", "-I", str(output_deb)], check=True)


def arch_package(build_dir, package_dir, version):
    arch = checked_output("uname", "-m")
    with TemporaryDirectory(prefix="quesail-arch-") as work:
        stage = Path(work)
        subprocess.run(["cmake", "--install", build_dir, "--strip", "--prefix", stage / "root/usr"], check=True)
        build_resolved = build_dir.resolve()
        depends = set()
        for path in linked_libraries(build_dir / "quesail"):
            resolved = path.resolve()
            try:
                resolved.relative_to(build_resolved)
                continue
            except ValueError:
                pass
            depends.add(checked_output("pacman", "-Qqo", str(resolved)))
        depends = sorted(depends)
        total_size = sum(p.stat().st_size for p in (stage / "root/usr").rglob("*") if p.is_file())
        metadata = [
            "pkgname = quesail", "pkgbase = quesail", f"pkgver = {version}-1",
            "pkgdesc = Database workbench", f"arch = {arch}",
            "packager = Quesail", "license = Apache-2.0", f"size = {total_size}",
        ]
        metadata.extend(f"depend = {package}" for package in depends)
        (stage / "root/.PKGINFO").write_text("\n".join(metadata) + "\n")
        package = package_dir / f"quesail-{version}-1-{arch}.pkg.tar.zst"
        subprocess.run(["bsdtar", "--uid", "0", "--gid", "0", "--zstd", "-cf", package,
                        "-C", stage / "root", ".PKGINFO", "usr"], check=True)
        subprocess.run(["pacman", "-Qip", package], check=True)


if __name__ == "__main__":
    import argparse

    parser = argparse.ArgumentParser()
    parser.add_argument("format", choices=["portable", "arch", "portable-deb"])
    parser.add_argument("build_dir", type=Path)
    parser.add_argument("package_dir", type=Path)
    parser.add_argument("label")
    parser.add_argument("--deb-name", default="")
    parser.add_argument("--min-glibc", default="2.31")
    args = parser.parse_args()
    if args.format == "portable":
        portable(args.build_dir, args.package_dir, args.label)
    elif args.format == "portable-deb":
        portable_deb(args.build_dir, args.package_dir, args.label, args.deb_name, args.min_glibc)
    else:
        arch_package(args.build_dir, args.package_dir, args.label)
