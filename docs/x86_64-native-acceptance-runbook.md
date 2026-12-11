# Native x86_64 hosted-XNU acceptance records (v1.4)

This record captures one **physical Linux x86_64 machine** and one acceptance run. Create a separate record for each physical Intel and AMD machine; do not combine vendors or machines into one record. The campaign ID may link the pair. x86_64 stays experimental and fail-closed until the native route is implemented and accepted.

- Schema: [x86_64-native-acceptance-record-v1.schema.json](x86_64-native-acceptance-record-v1.schema.json)
- Copy this template once per machine: [x86_64-native-acceptance-record-v1.template.json](x86_64-native-acceptance-record-v1.template.json) (schema version 1.4).

Validate a record with the repository command below. It uses Draft 2020-12
with JSON Schema format checking enabled, including `date-time` assertions.
The default command checks structure and declared formats. Independent review
establishes physicality and confirms the recorded events.

The validator requires a `jsonschema` version that exports
`Draft202012Validator` (the package must support Draft 2020-12). Debian or
Ubuntu's `python3-jsonschema` package works when it provides that API; Ubuntu
22.04 ships version 3.2.0, which is too old. The command distinguishes an
absent package from an installed version that lacks Draft 2020-12 support.

On a system with a compatible package, run:

```sh
python3 scripts/x86_64/validate_native_acceptance_record.py \
  /path/to/private-evidence-bundle/native-acceptance-record.json
```

For an older distribution package, use a virtual environment so the validator
does not replace system Python packages. Install `python3-venv` if needed, then
install a compatible `jsonschema` release in a separate environment:

```sh
python3 -m venv "$HOME/.local/share/venvs/lixnu-native-record"
"$HOME/.local/share/venvs/lixnu-native-record/bin/python" -m pip install \
  'jsonschema>=4.18,<5'
"$HOME/.local/share/venvs/lixnu-native-record/bin/python" \
  scripts/x86_64/validate_native_acceptance_record.py \
  /path/to/private-evidence-bundle/native-acceptance-record.json
```

The schema also requires UTC timestamps ending in `Z`. Keep the record and
evidence bundle outside the repository. The fallback `date-time` checker
accepts RFC 3339 numeric offsets where the schema permits them; fields named
`captured_at_utc` have a separate schema rule requiring `Z`. The fallback
recognizes positive leap seconds announced through `2016-12-31`; update its
date table if a later leap second is announced. It rejects `:60` on other
dates or outside the UTC day-end instant.

## Evidence handling

Keep OS images, firmware, Apple artifacts, secrets, and raw machine-unique identifiers out of Git and public logs. Store evidence in an access-controlled bundle outside the source tree. The JSON record should contain only pseudonymous machine aliases, evidence URIs or bundle-relative paths, and SHA-256 values. Hash every profile, log, build manifest, source/artifact reference, and independent confirmation before attaching it. The host-integrity collector writes only to this private bundle, but its kernel log and capture errors may include device details; keep raw output access-controlled and never commit it.

On a Linux review host, give the validator the evidence bundle directory to
check its local file references and SHA-256 values after schema validation.

```sh
BUNDLE=/path/to/private-evidence-bundle
python3 scripts/x86_64/validate_native_acceptance_record.py \
  --evidence-root "$BUNDLE" "$BUNDLE/native-acceptance-record.json"
```

Use relative paths to regular files under `BUNDLE`. File names can contain
colons, as in `boot:serial.log`. Use `./` to disambiguate a local path that
starts like a URI. Write external references in `scheme://host/...` form.
The checker rejects absolute paths, parent traversal, symlinks, directory
suffixes, and local references with missing files or missing or mismatched
digests. It checks evidence entries, direct profile and floor-record
references, and local artifact references. For a local `source_uri`, use the
source archive that was hashed for `source_tree_sha256`. The result counts
matching local references and external URIs that require manual review. A
match for a manifest covers its bytes. Review the manifest entries and
referenced artifacts as part of the independent evidence review.

A status stays `pending` until its required evidence exists and its SHA-256 reference is recorded. The schema rejects non-pending stage/profile/review results without evidence. An overall run `pass` additionally requires a non-empty machine alias/model/family/model-number/stepping/microcode; measured socket/core/thread/logical-CPU topology; external physical confirmation and independent review; both timestamped host profiles and recorded CPU assignment, including per-worker affinity evidence plus an independent cross-check that worker affinities match selected CPUs and the per-CPU feature profile; complete Linux distribution, running release/build, source/header/config, compiler, Kbuild, and page-size provenance with matching config and hashed build evidence; named and hashed FKI, XNU-module, and machine-layer artifacts with manifests; measured installed RAM, before/boot `MemTotal` and `MemAvailable`, firmware reservations, FKI carve-out ownership, and XNU-managed memory, each with evidence; the owner-supplied verified Tahoe 26.7.3 (25G342) XNU/KDK pair; and all five acceptance stages passing with evidence. A hash proves byte identity only; it does not prove that a host is physical or that a claimed event occurred.

The exact XNU/KDK pair for Tahoe 26.7.3 (25G342) must be supplied by the owner and verified with source, kernel artifact, and KDK identities and SHA-256 references. The source audit for this work found public Apple OSS through 26.5 and no public pair for 26.7.3/25G342. Do not substitute `xnu-12377.121.6` / XNU 26.5 with KDK 25F71. Leave `tahoe_xnu.pair_provenance.status` pending until an owner-supplied exact pair and matching evidence are attached; a mismatch or missing artifact cannot be recorded as accepted.

## Prepare one record per machine

1. Copy the template into the private evidence bundle. Set a unique `record_id`, a shared `campaign_id`, the `vendor` (`intel` or `amd`), and a pseudonymous `asset_alias`. Record model, family, model number, stepping, microcode, and socket/core/thread/logical-CPU topology without serial numbers. The template defaults to `intel`; for AMD records, set `machine.vendor` to `amd` and change every upper/lower floor reference, `pair_review.vendor`, and CPU floor measurement to `amd`. Schema v1.4 enforces this vendor match.
2. Obtain an **external confirmation** that this exact machine is physical from someone independent of the run executor. Record the verifier's role, method, and a hash-addressed confirmation artifact with `kind: hardware_confirmation`. Schema v1.4 requires a non-empty method and this evidence kind for a non-pending confirmation. Host-profile collector format v2 preserves the `virtualization_detector` summary and adds structured status, identifier, and exit-code fields for both VM and container probes. A probe status of `not_detected` is based on exit code 1; `error` is a different non-zero exit; `unavailable` means the detector is missing. These results are advisory and do not establish physicality.
3. Capture a host profile before artifact preparation and again at the native boot boundary. Preserve the collector's per-logical-CPU `cpu_record` rows, flags, and topology values. Use the repository collector:
   `sudo tests/x86_64/capture-physical-host-profile.sh before-artifact > <bundle>/host-before.tsv`
   and
   `sudo tests/x86_64/capture-physical-host-profile.sh at-boot > <bundle>/host-at-boot.tsv`.
   This helper is optional; the record schema has no dependency on it. If it is unavailable, attach equivalent raw reports and mark their source.
   For a pre/post shutdown integrity sidecar, choose a fresh path outside the repository whose final directory does not yet exist. The sudo collector creates it as a root-owned directory with mode `0700`, verifies ownership and privacy, then pins it before writing. Use a new path for each attempt; pre-existing bundles must be root-owned and inaccessible by group/other users. The collector requires GNU-compatible `realpath -m`, `stat -c`, `sort -z`, and `mv -T` options; it checks those capabilities and tests the exact `mktemp` template inside the private bundle, removing the probe before capture:
   ```sh
   EVIDENCE=/path/to/new/private-evidence-bundle
   INTEGRITY_BUNDLE="$EVIDENCE/host-integrity"
   HOST_LOG="$EVIDENCE/linux-kernel-continuous.log"
   sudo install -d -o root -g root -m 0700 "$EVIDENCE"
   sudo bash tests/x86_64/capture-physical-host-integrity.sh before "$INTEGRITY_BUNDLE"
   ```
   The collector snapshots kernel identity/config hash, boot-ID hash, validated numeric uptime, taint state, module inventory, kernel log, and basic Linux liveness. It writes `before/`, `after/`, `comparison/`, and a top-level `manifest.sha256` inside `INTEGRITY_BUNDLE`; save the printed hash of that manifest as a private evidence reference. Keep the separate continuous log and its timestamp markers in the parent `EVIDENCE` directory so the `after` sidecar manifest stays immutable after it is hashed. The collector writes only to the supplied bundle, refuses paths inside the repository, and rejects a non-empty bundle for `before` so existing files are never overwritten. Run `before` only once per bundle; if its `capture_status` is not `complete`, do not start the guest and use a fresh path for another attempt. `after` emits `automated_result=fail` for changed kernel/config/boot identity or non-increasing measured uptime, `blocked` for unavailable required captures (including liveness probes), an empty kernel journal, or invalid uptime, and `review_required` for complete captures; `review_required` and a zero exit status are not an acceptance pass.
   In a second root terminal, start a current-boot kernel journal capture after the `before` sidecar and before the hosted-XNU attempt. Keep it running through the attempt and until the `after` sidecar completes:
   ```sh
   EVIDENCE=/path/to/new/private-evidence-bundle
   HOST_LOG="$EVIDENCE/linux-kernel-continuous.log"
   umask 077
   START_UTC=$(date -u +'%Y-%m-%dT%H:%M:%SZ')
   printf '%s\n' "$START_UTC" | sudo tee "$EVIDENCE/linux-kernel-log-start.utc" >/dev/null
   sudo journalctl --kernel --boot --since="$START_UTC" --follow --utc --no-pager --output=short-iso \
     | sudo tee -- "$HOST_LOG" >/dev/null
   ```
   While that command is running, perform one hosted-XNU attempt, preserve its console output separately, and capture the `after` sidecar from another terminal:
   ```sh
   EVIDENCE=/path/to/new/private-evidence-bundle
   INTEGRITY_BUNDLE="$EVIDENCE/host-integrity"
   sudo bash tests/x86_64/capture-physical-host-integrity.sh after "$INTEGRITY_BUNDLE"
   ```
   Only after `after` completes, stop the journal capture with Ctrl-C and record its end time and digest:
   ```sh
   printf '%s\n' "$(date -u +'%Y-%m-%dT%H:%M:%SZ')" | sudo tee "$EVIDENCE/linux-kernel-log-stop.utc" >/dev/null
   sudo chmod 0600 "$HOST_LOG" "$EVIDENCE/linux-kernel-log-start.utc" "$EVIDENCE/linux-kernel-log-stop.utc"
   sudo sha256sum "$HOST_LOG" "$EVIDENCE/linux-kernel-log-start.utc" "$EVIDENCE/linux-kernel-log-stop.utc"
   ```
   Reference `linux-kernel-continuous.log` with `kind: stage_log`; include the source and the recorded UTC coverage interval in its evidence description. If `journalctl` is unavailable, use the distribution's kernel-log follow interface and record the exact source, command, timestamps, and digest. An independent reviewer must still inspect for gaps or loss; no collector marks the stage as passed.
4. Record the exact Linux distribution, running release/build string, kernel source and headers revisions/hashes, running `.config` source/hash, page size, compiler identity/version, Kbuild version, and build manifest. A release string alone does not identify the kernel build used for FKI/XNU.
5. Record the Tahoe target as **26.7.3 (25G342)** and identify the exact XNU source revision/tree plus the user-supplied kernel artifact by SHA-256. Record FKI, XNU module, and machine-layer source commits, artifact hashes, and build manifests. Keep the artifact bytes out of this repository.
6. Record installed RAM with its evidence source; `MemTotal` and `MemAvailable` before preparation and at the native boot boundary; memory-limit boot arguments and firmware reservations; and the FKI carve-out's physical range, size, ownership, and XNU-managed memory. Do not infer installed RAM from Linux-visible memory.

## Record native execution and integrity

Capture the selected logical CPU IDs for XNU and each worker's **effective** affinity from the actual runtime assignment, with hash-addressed logs. A requested affinity or a host-wide CPU feature list is not evidence that the worker ran on that CPU.

Mark these stages separately, with timestamped evidence for each. Schema v1.4 requires at least one `stage_log` evidence reference for each non-pending `preflight`, boot-marker, shutdown, and module-unload stage. The `post_run_linux_host_integrity` stage requires `host_integrity` evidence whenever it is non-pending; a `pass` also requires a separate `stage_log` reference to continuous host-log evidence.

1. `preflight`: artifact/build compatibility and host checks completed before entering XNU.
2. `hosted_xnu_boot_marker`: a marker emitted by the native hosted-XNU path at its furthest verified boot stage. State the exact marker/stage; module build or probe does not count.
3. `guest_initiated_shutdown`: evidence that the hosted macOS/XNU guest initiated shutdown, and the observed request/result.
4. `module_unload`: XNU unloaded before FKI, with both outcomes recorded.
5. `post_run_linux_host_integrity`: Linux remained usable after shutdown; compare pre/post kernel identity and host-state checks, record unexpected kernel messages or failures, and retain the evidence.

For `post_run_linux_host_integrity`, require the `after` sidecar and include two evidence references when marking the stage `pass`: the top-level sidecar `manifest.sha256` with `kind: host_integrity`, and a continuous Linux host log with `kind: stage_log`. The continuous log must cover the interval from before the hosted-XNU attempt through the after capture; record its source and coverage timestamps in the evidence description. An independent reviewer must inspect `kernel-log.diff` and `modules.diff`, confirm stable kernel/boot identity, increasing uptime, and passing liveness probes, then correlate module changes with the `module_unload` stage. Review the continuous log for coverage gaps, truncation, ring-buffer overflow, journal retention gaps, systemd-state or taint changes, and every new kernel-log error; unexplained changes keep the stage from passing. If the host becomes unreachable, mark `fail` only with independent evidence of that event; otherwise leave the stage pending or blocked. The collector never emits `pass`.

The sidecar compares point-in-time snapshots; it does not prove continuous kernel-log coverage or detect transient module changes. The reviewer must confirm the selected log source spans the full before/after interval and check for truncation, ring-buffer overflow, journal retention gaps, or other coverage loss. If log coverage is uncertain, leave the stage `blocked` or `pending` until independent continuous log evidence covers the attempt; missing coverage is not evidence of no errors. The collector also does not prove a hosted-XNU attempt occurred between captures. Correlate bundle timestamps with separate `hosted_xnu_boot_marker`, `guest_initiated_shutdown`, and `module_unload` evidence from the same run; without those artifacts, those stages remain pending even when the sidecar reports `review_required`.

Do not mark the overall record `pass` unless all five stages pass, a separate reviewer verifies the evidence, and external physical confirmation is attached. A failed, blocked, or missing stage is not an acceptance pass. GitHub Actions, QEMU TCG, QEMU/KVM, and other virtualized or emulated runs may validate build/tooling paths, but they cannot satisfy physical acceptance stages, independent physical confirmation, or CPU/RAM/Linux-kernel floor comparisons.

## Establish a resource floor

Keep CPU, RAM, and Linux-kernel floors separate, and establish each independently for Intel and AMD. A run-level pass never establishes a resource floor. The v1.4 schema requires each established assessment to identify:

- hash-addressed upper and lower physical run records from the same CPU vendor;
- the upper record's complete native-route pass and the lower record's rejection at the expected runtime compatibility/resource gate;
- structured upper/lower measurements for the specific resource dimension;
- a hash-addressed independent review confirming record identity, physical status, matching vendor, that only the declared dimension changed, and that the observed lower gate matches the expected gate.

Schema v1.4 requires the upper and lower record references, pair-review vendor, and any CPU floor measurements to match `machine.vendor`. It also binds non-pending stages to the evidence kinds used to review them, requires both sidecar and continuous-log evidence for a passing Linux-integrity stage, and requires the physical-confirmation method and evidence type. It cannot dereference record URIs or verify their contents. The independent reviewer must compare each record's ID and SHA-256 with the attached records, verify both physical confirmations and the matching vendor, compare all non-varied inputs, confirm that exactly the declared dimension differs, and confirm the expected and observed gate are identical. Record the reviewer's role and attach a hash-addressed comparison report that names both record IDs and hashes.

For CPU measurements, record model, family, model number, stepping, microcode, socket/core/`threads_per_core`/logical-CPU topology, a hash-addressed per-logical-CPU feature matrix, the selected logical CPUs, and effective affinity evidence for every worker. The host-profile evidence must preserve each `cpu_record` and the topology fields emitted by the collector. The independent affinity review must confirm that selected CPU IDs exist in the profile and each worker's effective affinity matches the recorded assignment.

For RAM measurements, record installed bytes, Linux `MemTotal` and `MemAvailable` at native boot, firmware reservations, FKI carve-out size, and XNU-managed memory. For Linux-kernel measurements, record distribution, release/build string, source revision, headers release/hash, running-kernel config hash and match result, page size, compiler, and Kbuild version. Include evidence for each upper and lower measurement.

Do not establish a floor from build failure, crash, hang, unrelated failure, the fail-closed stub's refusal, or any VM/QEMU result. A lower run must reach the declared native runtime gate and include a `stage_log` evidence reference for that rejection; its expected and observed gates must match. The schema rejects a build-failure, crash/hang, or unrelated-failure status as a lower runtime-gate rejection. If any pairing check or measurement is missing, set the assessment to `not_established` or leave it `pending`; do not infer a threshold. If only some measurements are available, keep the assessment `pending` or set it to `not_established` and retain the available structured data in `comparison`: include `resource_dimension` and each available upper/lower measurement. Every included measurement still needs its evidence. An `established` assessment requires both measurements and a confirmed pair review. Do not infer a threshold from partial data.

This template contains no hardware run. It does not enable x86_64 execution or make a support claim.

## Validate the paired Intel/AMD campaign

After creating one record for each physical vendor, check each private bundle
with `--evidence-root` and review its evidence. Then pass both JSON files to
the campaign validator. The argument order does not matter:

    python3 scripts/x86_64/validate_native_acceptance_campaign.py \
      /private-bundle/intel/native-acceptance-record.json \
      /private-bundle/amd/native-acceptance-record.json

The command first runs the schema validator on each record. It then requires
the same non-empty campaign ID, distinct record IDs and machine aliases, one
Intel and one AMD machine, independent physical confirmation and record review,
owner-supplied verified Tahoe 26.7.3 (25G342) source/KDK provenance, all five
acceptance stages marked pass, and established CPU, RAM, and Linux-kernel
floors with confirmed vendor-matched independent pair reviews. Any incomplete
or mismatched condition blocks the campaign.

An exit code of zero means only that the declared fields form a structurally
complete pair for independent review. The command does not dereference evidence
URIs, verify evidence hashes against the referenced bytes, prove that hardware
is physical, or authenticate that an event occurred. The independent reviewer
must still compare the referenced source, run, floor-measurement, and shutdown
artifacts. This check never enables the x86 runtime or approves a support
claim; the runtime remains experimental and fail-closed until source
provenance and both physical acceptance gates are independently accepted.
