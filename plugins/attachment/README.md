# writ.attachment

Content-addressed local store for image attachments (`writ.core.Attachments`). Part of
[writ](../../README.md).

## Image attachments

Following the DeepSeek Harness split between a message and the bytes it references, a message or
tool result carries only a `writ.core.ImageRef` (digest, media type, byte count, pixel size, file
name, and the original size when the store downscaled it); the bytes live in this plugin's store
and providers resolve them per request. The session log therefore stays small and never holds
base64:

- `LocalAttachments(root)` implements `writ.core.Attachments`: `save_image(bytes, name)` probes
  the header (`writ.core.probe_image`), enforces the limits below, digests the bytes with BLAKE3
  (`std.hash.blake3`, hex) and writes `<root>/<digest[0..2]>/<digest>` once;
  `image_bytes(ref)` reads the object back and verifies the digest (`NotFound`/`Corrupt` on a
  missing or tampered object).
- Default root: `WRIT_ATTACHMENTS_DIR`, else `$XDG_CACHE_HOME/writ/attachments`, else
  `$HOME/.cache/writ/attachments`.
- Accepted formats: PNG, JPEG, GIF, WebP. The media type and `width`/`height` come from the file
  header (PNG IHDR, JPEG SOF, GIF screen descriptor, WebP VP8/VP8L/VP8X), not from the extension.
- Limits (`core/attachment.blood`): 5 MB per image, 8000 px per side, 24 Mpx decoded size, 8
  images per message. Messages name the remedy (`Downscale the image and read the smaller copy`).
- `png_bytes_for_kitty(root, ref)` returns PNG bytes for a Kitty graphics transmission: the
  stored object itself for a PNG, else a PNG conversion cached under `<root>/derived/` made with
  `sips` (macOS) or `magick` (ImageMagick). With neither converter installed it returns `.None`
  and the TUI falls back to a text caption.
- `NoAttachments` (core) is the default layer: compositions without an attachment store refuse
  image reads with `Unavailable`.
- Objects are content-addressed and immutable, so a resumed or branched session shares them and
  nothing is garbage-collected automatically.
