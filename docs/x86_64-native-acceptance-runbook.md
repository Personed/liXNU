# Native x86_64 hosted-XNU acceptance records (v1)

This record captures one **physical Linux x86_64 machine** and one acceptance run. Create a separate record for each physical Intel and AMD machine; do not combine vendors or machines into one record. The campaign ID may link the pair. x86_64 stays experimental and fail-closed until the native route is implemented and accepted.

- Schema: [x86_64-native-acceptance-record-v1.schema.json](x86_64-native-acceptance-record-v1.schema.json)
- Copy this template once per machine: [x86_64-native-acceptance-record-v1.template.json](x86_64-native-acceptance-record-v1.template.json)

## Evidence handling

Keep OS images, firmware, Apple artifacts, secrets, and raw machine-unique identifiers out of Git and public logs. Store evidence in an access-controlled bundle outside the source tree. The JSON record should contain only pseudonymous machine aliases, evidence URIs or bundle-relative paths, and SHA-256 values. Hash every profile, log, build manifest, source/artifact reference, and independent confirmation before attaching it.

A status stays `pending` until its required evidence exists and its SHA-256 reference is recorded. The schema rejects non-pending stage/profile/review results without evidence. An overall run `pass` additionally requires a non-empty machine alias/model; external physical confirmation and independent review; both host profiles and recorded CPU assignment; complete Linux distribution, running release/build, source/header/config, compiler, Kbuild, and page-size provenance with matching config and hashed build evidence; named and hashed FKI, XNU-module, and machine-layer artifacts with manifests; measured installed RAM, before/boot `MemTotal` and `MemAvailable`, firmware reservations, FKI carve-out ownership, and XNU-managed memory, each with evidence; the owner-supplied verified Tahoe 26.7.3 (25G342) XNU/KDK pair; and all five acceptance stages passing with evidence. A hash proves byte identity only; it does not prove that a host is physical or that a claimed event occurred.

The exact XNU/KDK pair for Tahoe 26.7.3 (25G342) must be supplied by the owner and verified with source, kernel artifact, and KDK identities and SHA-256 references. The source audit for this work found public Apple OSS through 26.5 and no public pair for 26.7.3/25G342. Do not substitute `xnu-12377.121.6` / XNU 26.5 with KDK 25F71. Leave `tahoe_xnu.pair_provenance.status` pending until an owner-supplied exact pair and matching evidence are attached; a mismatch or missing artifact cannot be recorded as accepted.

## Prepare one record per machine

1. Copy the template into the private evidence bundle. Set a unique `record_id`, a shared `campaign_id`, the `vendor` (`intel` or `amd`), and a pseudonymous `asset_alias`. Record model/family/stepping/microcode without serial numbers.
2. Obtain an **external confirmation** that this exact machine is physical from someone independent of the run executor. Record the verifier's role, method, and a hash-addressed confirmation artifact. A clear `systemd-detect-virt` result or the host-profile collector's output is advisory and does not establish physicality.
3. Capture a host profile before artifact preparation and again at the native boot boundary. If the collector from PR #425 is available, it may be used:
   `sudo tests/x86_64/capture-physical-host-profile.sh before-artifact > <bundle>/host-before.tsv`
   and
   `sudo tests/x86_64/capture-physical-host-profile.sh at-boot > <bundle>/host-at-boot.tsv`.
   This helper is optional; the record schema has no dependency on it. If it is unavailable, attach equivalent raw reports and mark their source.
4. Record the exact Linux distribution, running release/build string, kernel source and headers revisions/hashes, running `.config` source/hash, page size, compiler identity/version, Kbuild version, and build manifest. A release string alone does not identify the kernel build used for FKI/XNU.
5. Record the Tahoe target as **26.7.3 (25G342)** and identify the exact XNU source revision/tree plus the user-supplied kernel artifact by SHA-256. Record FKI, XNU module, and machine-layer source commits, artifact hashes, and build manifests. Keep the artifact bytes out of this repository.
6. Record installed RAM with its evidence source; `MemTotal` and `MemAvailable` before preparation and at the native boot boundary; memory-limit boot arguments and firmware reservations; and the FKI carve-out's physical range, size, ownership, and XNU-managed memory. Do not infer installed RAM from Linux-visible memory.

## Record native execution and integrity

Capture the selected logical CPU IDs for XNU and each worker's **effective** affinity from the actual runtime assignment, with hash-addressed logs. A requested affinity or a host-wide CPU feature list is not evidence that the worker ran on that CPU.

Mark these stages separately, with timestamped evidence for each:

1. `preflight`: artifact/build compatibility and host checks completed before entering XNU.
2. `hosted_xnu_boot_marker`: a marker emitted by the native hosted-XNU path at its furthest verified boot stage. State the exact marker/stage; module build or probe does not count.
3. `guest_initiated_shutdown`: evidence that the hosted macOS/XNU guest initiated shutdown, and the observed request/result.
4. `module_unload`: XNU unloaded before FKI, with both outcomes recorded.
5. `post_run_linux_host_integrity`: Linux remained usable after shutdown; compare pre/post kernel identity and host-state checks, record unexpected kernel messages or failures, and retain the evidence.

Do not mark the overall record `pass` unless all five stages pass, a separate reviewer verifies the evidence, and external physical confirmation is attached. A failed, blocked, or missing stage is not an acceptance pass. GitHub Actions, QEMU TCG, QEMU/KVM, and other virtualized or emulated runs may validate build/tooling paths, but they cannot satisfy physical acceptance stages, independent physical confirmation, or CPU/RAM/Linux-kernel floor comparisons.

## Establish a resource floor

Keep CPU, RAM, and Linux-kernel assessments separate and repeat Intel and AMD independently. A single run-level `pass` does not establish any floor; keep all `floor_assessments` pending until each has its own comparison records. A floor can be `established` only when an upper profile completes the full native route and a lower profile is rejected at the documented expected compatibility/resource gate. Change one resource dimension at a time; preserve the other inputs or explain why the comparison is not controlled. Link both records and the comparison evidence, and name the expected and observed rejection gate. A build failure is only a build constraint; a VM/QEMU result, the fail-closed stub's refusal, or a crash/unexplained failure does not establish a native floor. Until the pair of records and comparison evidence are attached, leave the floor status `pending`.

This template contains no hardware run. It does not enable x86_64 execution or make a support claim.
