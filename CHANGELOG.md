# Changelog

All notable changes to this project. The format follows
[Keep a Changelog](https://keepachangelog.com/en/1.1.0/) and versions follow
[Semantic Versioning](https://semver.org/).

## [Unreleased]

### Changed
- New matcher: compares whole images instead of SIFT keypoints. On the same
  public fingerprints it recognises the right finger more often (52% instead
  of 31% of the touches) and accepts a wrong one less often (1 in 16,000
  instead of 1 in 1,700). **Enrol your fingers again after updating:** prints
  enrolled with earlier versions no longer match, and the driver logs why.
- Templates hold a contrast-normalised image of each press instead of SIFT
  descriptors.
- OpenCV and a C++ compiler are no longer needed.

## [0.1.2] - 2026-12-25

### Added
- Pull-request CI: sanitizer builds with a fuzz test for every parser of
  device and template bytes, an install/uninstall round trip of the release
  archive in an Ubuntu 26.04 container, PAM generator tests, and a firmware
  extraction check against ASUS's live download.
- CodeQL scanning (security-extended) of the C, Python and workflow code.
- Dependabot version updates for GitHub Actions and the research Python
  environment. Actions are pinned to commit SHAs.
- Releases are built, tested and published by CI from a version tag.
- Manual release dry run: every release check, the build and a draft
  release that is deleted again. Pull requests touching the release inputs
  run the build half.
- `dev` branch, contribution guide, issue and pull-request templates.

### Fixed
- The release workflow checked out the tag without git history (git was not
  yet installed in the container), so its "tag is on main" check could never
  pass.
- A press was often not recognised when the finger slid a few pixels while it
  was read: the driver matched the average of two frames, in which such a slide
  smears the ridges. It now uses one frame.

### Changed
- `install.sh` skips the fprintd reload, with a message, when systemd is not
  running, and `G521D_SKIP_DEVICE=1` installs files without pairing or
  calibrating (used by CI).

## [0.1.1] - 2026-12-02

### Fixed
- `install.sh` reported `libfprint-2-tod1` as missing on every system:
  `ldconfig -p | grep -q` fails under `pipefail` when grep exits early.

## [0.1.0] - 2026-12-02

First public release.

[Unreleased]: https://github.com/Iverik/goodix-521d-linux/compare/v0.1.2...dev
[0.1.2]: https://github.com/Iverik/goodix-521d-linux/compare/v0.1.1...v0.1.2
[0.1.1]: https://github.com/Iverik/goodix-521d-linux/compare/v0.1.0...v0.1.1
[0.1.0]: https://github.com/Iverik/goodix-521d-linux/releases/tag/v0.1.0
