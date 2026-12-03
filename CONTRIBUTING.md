# Contributing

## Branches

- `main` is what users get. Every release is a tag on `main`. It only
  changes through pull requests that pass CI; direct pushes and force
  pushes are blocked.
- `dev` is where work lands. Branch from it, open pull requests against it,
  and merge it into `main` when a release is ready.

## Before opening a pull request

```sh
meson setup build && meson compile -C build && meson test -C build
tests/run-in-container.sh      # full CI suite in an Ubuntu 26.04 container (Docker)
```

The container run builds the release archive, installs and uninstalls it as
root, and runs shellcheck and the PAM tests. It takes about two minutes.

CI also runs a sanitizer build with 200,000 fuzz iterations over every parser
of device and template bytes, and downloads the firmware from ASUS to check
the SHA-256 pins. That last job also runs weekly, so a moved download shows up
before a user hits it.

Anything that changes what is sent to the sensor needs a hardware test, and
the pull request should say what was run on which machine. CI has no sensor.
Never add an erase, key-write or firmware-write path outside `g521d-pair`; CI
checks that none of that code is linked into the fprintd module.

## Commits

[Conventional Commits](https://www.conventionalcommits.org/): `fix(install): ...`,
`feat(pair): ...`. Subject in the imperative, 50 characters or fewer, no full
stop. The body says what changed and why, not how you found it. Pull request
titles follow the same format and CI checks them.

## Releasing

1. On `dev`: bump `version` in `meson.build`, move the `Unreleased` entries in
   `CHANGELOG.md` under the new version, open a pull request to `main`.
2. Merge once CI is green, then do a dry run from `main`:
   ```sh
   gh workflow run release.yml --ref main
   ```
   It runs every release check, builds and install-tests the archive, and
   publishes and deletes a draft release. No tag is created. A real tag
   cannot be moved or deleted, so a failure found here costs nothing, while
   one found after tagging costs a version number.
3. Tag `main` and push the tag:
   ```sh
   git switch main && git pull
   git tag -a v0.2.0 -m v0.2.0 && git push origin v0.2.0
   ```
4. The release workflow checks that the tag is on `main`, matches
   `meson.build` and has a changelog section. It then builds the archive,
   repeats the install test on it, and publishes the release with the
   changelog section as notes.

## Reporting a new laptop

Use the "Device report" issue template. A report that it does not work is as
useful as one that it does.

## Security

Report vulnerabilities privately: Security tab, "Report a vulnerability".
See [docs/security.md](docs/security.md).
