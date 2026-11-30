# Tahoe x86_64 entry artifact evidence

This records static entry metadata from two target-build artifacts. It does not
establish a loader handoff, native boot, or a supported x86_64 profile.

## KDK development kernel

The Intel KDK audit in [PR #331 run 46330490502](https://github.com/Personed/liXNU/actions/runs/46330490502)
at head `6b3628f` verified the signed Apple KDK package for macOS 26.7.3 build `25G342`. The
inspected `kernel.development` was a thin x86_64 `MH_EXECUTE` image with XNU
version `12377.161.15.701.48~2`, size 28,076,512 bytes, and SHA-256
`831681b3cb447f83d6ecf8001f0809a1c3c5130b9d76ac078ce217b1922741aa`.

| Field | Value |
|---|---|
| Declared `LC_UNIXTHREAD` RIP | `0xffffff8000100000` |
| Section | `__HIB,__text` |
| File offset at declared RIP | `0x1332000` |
| File-backed bytes remaining in section | `0x479c` |
| Fingerprinted bytes | 32 |
| SHA-256 of those bytes | `db6dc1f888823eb685f6ec37ccba2b4c01b2df3f83ac7b37c112c4ce10f8116f` |

The KDK report marks the image `not_loaded`, `execution_attempted=false`,
`boot_verified=false`, and `handoff_verified=false`. The digest covers bytes
starting at the declared RIP and stays within the file-backed `__HIB,__text`
section. The bytes themselves are not included in the report.

## OTA BootKC outer entry

The pinned Intel OTA inventory in [PR #320 run 46316715500](https://github.com/Personed/liXNU/actions/runs/46316715500)
at head `727d1fa` reported the outer BootKC fileset's declared thread entry at the same unslid
RIP, `0xffffff8000100000`. Its 32-byte window maps to outer collection offset
`0x126c000`, in `__HIB`, with SHA-256
`2aa0a1a7bdfef21254a3991dbb4394e123496f784af420730968d127fcbb4741`.
The inventory reports the window as complete and keeps `boot_verified=false`.

## Interpretation

The two 32-byte windows have different SHA-256 digests, so they are not
byte-identical. This comparison is between a KDK `DEVELOPMENT` standalone
kernel and an OTA BootKC outer fileset; matching image role, configuration,
and entry protocol have not been established. The digest difference therefore
does not establish a handoff failure or runtime incompatibility. Cross-artifact
handoff remains `not_comparable`, and Intel/AMD native support remains
unvalidated.
