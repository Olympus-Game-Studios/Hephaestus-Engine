# Crunch in Hephaestus

Rich Geldreich's crunch CRN transcoder, vendored in part.

- **Upstream:** https://github.com/BinomialLLC/crunch
- **Revision:** commit `36479bc697be19168daafbf15f47f3c60ccec004`
- **Licence:** public domain (`license.txt`). Listed in the repository's `THIRD_PARTY_NOTICES.md`.

## What it is used for

`engine/Assets/ImageDecode.cpp` (in `HephaestusFoundation`) uses `crn_decomp.h` to transcode a CRN file's
top level to DXT blocks, which it then decodes to RGBA8 with CMP_Core. Game modules reach it through the host API's
`imageDecode`. Nothing in the engine writes CRN.

## What is kept

- `crn_decomp.h`: the transcoder (a single header; `ImageDecode.cpp` includes its implementation).
- `crnlib.h`: the format enums `crn_decomp.h` includes. The compression library itself is left out.
- `license.txt`

## Updating

1. Read the new revision's licence.
2. Copy the same two headers from `inc/`.
3. Update the revision here and in `THIRD_PARTY_NOTICES.md`.
4. Build and run `ImageDecodeTests`.
