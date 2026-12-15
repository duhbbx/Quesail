# Quesail 0.60.31 Release Notes

## Unified User Download Matrix & Universal Linux Portable Asset

- **Release Page Download Matrix (`scripts/generate-release-manifest.py` & `.github/workflows/release.yml`)**:
  - Automatically generates a structured multi-platform **Download Matrix** in release descriptions covering **Windows 11 / 10 / 8 / 7 (x64)** (`Setup.exe` + `Portable.zip`), **macOS (Apple Silicon / Intel / Universal)** (`Setup.pkg` + `Portable.zip`), and **Linux (x86_64)** (`Linux-x86_64-Portable.tar.gz` + distro-native `.deb` / `.rpm` / `.pkg.tar.zst` and portable archives) with file sizes and checksum links.
- **Universal Linux Portable Archive (`Quesail-<version>-Linux-x86_64-Portable.tar.gz`)**:
  - Added `Quesail-<version>-Linux-x86_64-Portable.tar.gz` (aliased from the low-glibc Rocky Linux 9 `glibc 2.34` portable build) to `.github/workflows/release.yml` and `.github/workflows/attach-release-assets.yml` with matching SHA-256 and manifest entries so Linux users have one clear unpack-and-run download across distributions.
- **Documentation (`README.md` & `README.zh-CN.md`)**:
  - Added clear English and Simplified Chinese platform selection guides and download matrices covering Windows 7/8/10/11, macOS, and Linux.
