# extension-path

> [!IMPORTANT]
> **Cryptography: what this extension uses, and where**
>
> - **[Cryptography](contract/cryptography.md)**: every algorithm, protocol, key and certificate.
> - **[Cryptographic bill of materials (CBOM)](contract/cbom.cdx.json)**: the same facts in machine-readable form (CycloneDX 1.6).

Operating-system path tools for Silica, as an extension a project adds with `silica install path`:

- **`path`**: pure path-string manipulation: `join`, `join_all`, `basename`, `dirname`,
  `extension`, `stem`, `with_extension`, `is_absolute`, `components`, `normalize`.
- **`path_fs`** + **`dangerous_path_fs`**: the file system: list a directory, read a file's or
  directory's metadata (kind, permissions, size, owner and group, times to the nanosecond, device
  and inode, link target), with the same error names on every system,
  check that a path exists or can be written to, resolve the real path, read a link, and get the current directory,
  the home directory and user/group names, whether standard output is a terminal (and its
  width), and the local time zone's offset from UTC at given times.

Silica has no built-in for reading directories or file metadata yet, so the file-system half
goes through a small C wrapper (`src/dangerous_exposure_source/path/silica_path.c`) run by an
FFI worker actor. Everything else is Silica. [`SPEC.md`](SPEC.md) is the full specification:
the worker protocol, every function, the taint rules and the anti-patterns.

## Use it

```bash
silica install path                     # into ./ext/path/, C wrapper included
```

The `silica` CLI finds the C wrapper in `ext/path/` and builds it with your program, so there is
nothing else to set up (SPEC.md §1.4.2 has what to do with an older CLI).

```silica
use path;
path@normalize("/srv/app/../logs/./today/")   // "/srv/logs/today"
```

For the file system, spawn the worker once, ask with `path_fs@request`, and re-create each
`(:path_reply, raw)` in the handler that receives it before decoding it with `path_fs`
(SPEC.md §3, §5.3, §8.2). [`examples/ls`](examples/ls) is a complete `ls -l` built this way.

## What is in this repository

| Path | What it is |
|------|------------|
| [`silica.bom`](silica.bom) | The bill of materials: name, version, compilers and targets, exported modules, and what goes into the release |
| [`SPEC.md`](SPEC.md) | The specification. It ships in the release, so users and their AI agents can read how to use every export |
| [`contract/`](contract) | What cryptography the extension uses: the CBOM (`cbom.cdx.json`) and its readable view (`cryptography.md`). Both ship in the release |
| [`src/`](src) | The modules, the C wrapper and its sidecar under `dangerous_exposure_source/path/`, and the tests (`*_test.silica`, kept out of the release) |
| [`examples/ls`](examples/ls) | `ls -l` in Silica, using the extension through `ext/`, the way its users will |
| [`tools/package.sh`](tools/package.sh) | Builds the release zip from `silica.bom` |
| [`tools/check_cbom.py`](tools/check_cbom.py) | Checks that the CBOM is well formed and agrees with the source |
| [`.github/workflows/release.yml`](.github/workflows/release.yml) | Tests each pull request on every platform, and releases each merge into `main` |

## Develop

```bash
silica test src                  # path_test, path_fs_test (pure), dangerous_path_fs_test (real worker)
tools/package.sh                 # dist/path.zip, as the release builds it
python3 -I tools/check_cbom.py   # the CBOM is well formed and agrees with the source

cd examples/ls                   # try the zip the way a user would
silica install ../../dist/path.zip
silica run . -- -a /usr/bin      # exits 2 (:ok) when the folder was listed
```

A test sits next to the module it tests, so the build finds that module as a sibling file. The
`silica` CLI builds `libsilica_path.a` from the C file on the first build, with the target's C
compiler. The compiler prints warning W4001 for each FFI binding; that is expected.

## Release

Every merge into `main` is released by the [Build and release](.github/workflows/release.yml)
workflow, as `vX.Y.Z`. `main` only accepts pull requests, and the same workflow lints and tests
each one on every platform, so a merge is not tested again: it is packaged and released.

- **`path.zip`**: the modules of `src/` (keeping their paths, without tests), the C
  wrapper and its sidecar, `SPEC.md`, `silica.bom` and the CBOM with the release version written in,
  `contract/cryptography.md`, and the files in `[release].include`. `silica install path`
  downloads it into a project's `ext/<name>/`, without the `extension-` prefix (`ext/path/`).
- **`SPEC.md`**, on its own.

Each release bumps the patch number of the newest tag. To start a new minor or major version,
raise `version` in `silica.bom`; the next release takes it.

Before packaging, `tools/package.sh` checks that every module in `[modules].exports` exists and
is mentioned in `SPEC.md`, so a release never ships a module its users cannot read about. It also
refuses to package without `contract/cbom.cdx.json` and `contract/cryptography.md`.

## License

Apache License 2.0. See [LICENSE](LICENSE).
