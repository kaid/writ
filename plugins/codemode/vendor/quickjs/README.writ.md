# Vendored quickjs-ng

- Upstream: https://github.com/quickjs-ng/quickjs
- Tag: v0.19.0 (`433941b99fb1c3b5e7f98b7ebd78727972bcf467ee` style tag lineage; see the copied LICENSE)
- Files copied: quickjs.c, dtoa.c, libregexp.c, libunicode.c and the headers they include.
  `plugins/codemode/writ_codemode.c` is writ's cooperative Code Mode driver; it is not upstream code.

Update by checking out a newer quickjs-ng tag and copying the same core files + LICENSE.

## Prebuilt archive

`plugins/codemode/vendor/lib/libwrit_codemode.a` bundles these C sources plus
`plugins/codemode/writ_codemode.c` (built with `-Oz`, no unwind tables, matching the workspace's
deployment target). Regenerate it with `plugins/codemode/build-vendor-lib.sh` after updating
these files or changing target OS/arch.
