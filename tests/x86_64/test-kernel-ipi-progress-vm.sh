#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-only
# Load the IPI progress probe only in a disposable QEMU guest.
set -euo pipefail

if [[ $# != 3 && $# != 4 ]]; then
	echo "usage: $0 PATCHED_KDIR KERNEL_IMAGE STATIC_BUSYBOX [EVIDENCE_DIR]" >&2
	exit 2
fi
kdir=$(cd "$1" && pwd)
kernel=$(realpath "$2")
busybox=$(realpath "$3")
evidence_dir=${4:-}
repo=$(cd "$(dirname "$0")/../.." && pwd)
stage=$(mktemp -d)
cleanup()
{
	local status=$?

	trap - EXIT
	if [[ -n "$evidence_dir" ]]; then
		mkdir -p "$evidence_dir" 2>/dev/null || true
		for file in \
			qemu.log \
			qemu.txt \
			qemu-command-line.txt \
			kernel-command-line.txt \
			runtime-alternatives.txt \
			ipi-progress-evidence.json; do
			if [[ -f "$stage/$file" ]]; then
				cp -f "$stage/$file" "$evidence_dir/$file" 2>/dev/null || true
			fi
		done
	fi
	rm -rf -- "$stage"
	exit "$status"
}
trap cleanup EXIT
test -s "$kernel" && test -x "$busybox"

mkdir -p "$stage/mediation" "$stage/ipi" "$stage/rootfs"/{bin,dev,proc,sys}
cp "$repo/tests/x86_64/kernel-mediation/"* "$stage/mediation/"
cp "$repo/tests/x86_64/kernel-ipi-progress/"* "$stage/ipi/"
make -C "$kdir" ARCH=x86_64 M="$stage/mediation" modules
make -C "$kdir" ARCH=x86_64 M="$stage/ipi" modules

install -m 0755 "$busybox" "$stage/rootfs/bin/busybox"
install -m 0644 "$stage/mediation/lixnu_mediation_probe.ko" \
	"$stage/rootfs/lixnu_mediation_probe.ko"
install -m 0644 "$stage/ipi/lixnu_ipi_progress_probe.ko" \
	"$stage/rootfs/lixnu_ipi_progress_probe.ko"
printf '%s\n' "$(cat "$kdir/include/config/kernel.release")" > \
	"$stage/rootfs/expected-kernel-release"
cat > "$stage/rootfs/init" <<'INIT'
#!/bin/busybox sh
set -eu
export PATH=/bin
/bin/busybox --install -s /bin
mount -t devtmpfs devtmpfs /dev 2>/dev/null || true
mount -t proc proc /proc
mount -t sysfs sysfs /sys
exec </dev/console >/dev/console 2>&1
expected_release=$(cat /expected-kernel-release)
actual_release=$(uname -r)
if [ "$actual_release" != "$expected_release" ]; then
	printf 'kernel release mismatch: headers %s, booted kernel %s\n' \
		"$expected_release" "$actual_release" >&2
	exit 1
fi
insmod /lixnu_mediation_probe.ko
insmod /lixnu_ipi_progress_probe.ko
dmesg > /ipi-progress-dmesg.log
grep -F 'LIXNU_TEST_MEDIATION_MODULE_PASS' /ipi-progress-dmesg.log >/dev/null
grep -F 'LIXNU_TEST_MEDIATION_IPI_PROGRESS_PASS' /ipi-progress-dmesg.log >/dev/null
rmmod lixnu_ipi_progress_probe
rmmod lixnu_mediation_probe
dmesg > /ipi-progress-dmesg.log
grep -F 'LIXNU_TEST_MEDIATION_IPI_PROGRESS_UNLOADED' /ipi-progress-dmesg.log >/dev/null
grep -F 'LIXNU_TEST_MEDIATION_MODULE_UNLOADED' /ipi-progress-dmesg.log >/dev/null
dmesg | grep -F 'RETBleed: Mitigation: Stuffing'
dmesg | grep -F 'LIXNU_TEST_MEDIATION_IPI_'
dmesg | grep -F -A3 \
	'SMP alternatives: feat: 11*32+19, old: (error_entry+' \
	> /runtime-alternatives.txt
cat /runtime-alternatives.txt
echo LIXNU_TEST_MEDIATION_IPI_PROGRESS_VM_PASS
echo 7 4 1 7 > /proc/sys/kernel/printk
sync
poweroff -f
INIT
chmod 0755 "$stage/rootfs/init"
(
	cd "$stage/rootfs"
	find . -print0 | sort -z | cpio --null --create --format=newc --owner=0:0 2>/dev/null
) | gzip -n -9 > "$stage/initrd.gz"

kernel_command_line='console=ttyS0,115200 rdinit=/init panic=1 loglevel=4 log_buf_len=16M debug-alternative=1 no5lvl spectre_v2=retpoline retbleed=stuff'
qemu_cpu_model='Skylake-Client,+hypervisor'
qemu_args=(
	-machine q35
	-accel tcg
	-cpu "$qemu_cpu_model"
	-smp 3
	-m 1024
	-kernel "$kernel"
	-initrd "$stage/initrd.gz"
	-append "$kernel_command_line"
	-display none
	-serial stdio
	-monitor none
	-no-reboot
)
printf '%q ' qemu-system-x86_64 "${qemu_args[@]}" > "$stage/qemu-command-line.txt"
printf '\n' >> "$stage/qemu-command-line.txt"
printf '%s\n' "$kernel_command_line" > "$stage/kernel-command-line.txt"
set +e
timeout --kill-after=20 180 qemu-system-x86_64 "${qemu_args[@]}" \
	> "$stage/qemu.log" 2>&1
status=$?
set -e
tr -d '\r' < "$stage/qemu.log" > "$stage/qemu.txt"
python3 - "$stage/qemu.txt" "$stage/ipi-progress-evidence.json" \
	"$status" "$kdir" "$kernel" "$repo" \
	"${LIXNU_TEST_SOURCE_ARCHIVE:-}" "$kernel_command_line" \
	"$qemu_cpu_model" <<'PY'
import hashlib
import json
import os
import re
import sys
from pathlib import Path

log_path, report_path, exit_status, kdir, kernel, repo, source_archive, \
	kernel_command_line, qemu_cpu_model = sys.argv[1:]
text = Path(log_path).read_text(errors="replace")
lines = text.splitlines()

def marker_payload(marker):
	result = []
	for line in lines:
		position = line.find(marker)
		if position >= 0:
			result.append(line[position + len(marker):].strip())
	return result

def parse_fields(payload):
	fields = {}
	for item in payload.split():
		if "=" not in item:
			continue
		key, value = item.split("=", 1)
		if key in fields:
			raise ValueError("duplicate field: " + key)
		fields[key] = value
	return fields

def sha256(path):
	if not path or not os.path.isfile(path):
		return None
	digest = hashlib.sha256()
	with open(path, "rb") as source:
		for chunk in iter(lambda: source.read(1024 * 1024), b""):
			digest.update(chunk)
	return digest.hexdigest()

errors = []
call_depth_alternative_marker = (
	"SMP alternatives: feat: 11*32+19, old: (error_entry+"
)
call_depth_alternative_headers = [
	(index, line) for index, line in enumerate(lines)
	if call_depth_alternative_marker in line
]
runtime_alternative_lines = []
runtime_alternative = {
	"feature": "X86_FEATURE_CALL_DEPTH",
	"feature_bit": "11*32+19",
	"site_symbol": "error_entry",
	"selected_by_linux": bool(call_depth_alternative_headers),
	"selection_record_count": len(call_depth_alternative_headers),
	"record_captured": False,
	"bytes_validated": False,
	"increment_candidate_count": 0,
	"records": [],
	"selected_record": None,
}
labels = ("old_insn", "rpl_insn", "final_insn")
call_depth_opcode = bytes.fromhex("65 48 c1 3d")
parsed_records = []
increment_candidates = []
for alternative_number, (index, header) in enumerate(call_depth_alternative_headers):
	if alternative_number:
		runtime_alternative_lines.append("--")
	runtime_alternative_lines.extend(lines[index:index + 4])
	if index + 3 >= len(lines):
		errors.append("selected error_entry alternative is missing instruction bytes")
		continue
	parsed_bytes = {}
	for offset, label in enumerate(labels, start=1):
		record_line = lines[index + offset]
		match = re.search(r"\b" + label + r":\s*(.*)$", record_line)
		if not match:
			errors.append("selected error_entry alternative is missing " + label)
			continue
		tokens = match.group(1).split()
		if not tokens or any(not re.fullmatch(r"[0-9a-fA-F]{2}", token)
				     for token in tokens):
			errors.append("selected error_entry alternative has invalid " + label + " bytes")
			continue
		parsed_bytes[label] = bytes.fromhex(" ".join(tokens))
	if len(parsed_bytes) != len(labels):
		continue
	old_insn = parsed_bytes["old_insn"]
	replacement_insn = parsed_bytes["rpl_insn"]
	final_insn = parsed_bytes["final_insn"]
	is_increment = (
		old_insn == bytes([0x90]) * 9 and
		len(replacement_insn) == 9 and
		replacement_insn[:4] == call_depth_opcode and
		replacement_insn[-1:] == b"\x05" and
		len(final_insn) == 9 and
		final_insn[:4] == call_depth_opcode and
		final_insn[-1:] == b"\x05"
	)
	parsed = {
		"selection_record": header.strip(),
		"old_insn": old_insn.hex(" "),
		"replacement_insn": replacement_insn.hex(" "),
		"final_insn": final_insn.hex(" "),
		"is_sarq_increment_candidate": is_increment,
	}
	parsed_records.append(parsed)
	if is_increment:
		increment_candidates.append((parsed, old_insn, replacement_insn, final_insn))
runtime_alternative["records"] = parsed_records
runtime_alternative["record_captured"] = (
	bool(call_depth_alternative_headers) and
	len(parsed_records) == len(call_depth_alternative_headers)
)
runtime_alternative["increment_candidate_count"] = len(increment_candidates)
if not call_depth_alternative_headers:
	errors.append("missing selected X86_FEATURE_CALL_DEPTH alternatives at error_entry")
elif len(increment_candidates) != 1:
	errors.append(
		"expected exactly one GS sarq $5 increment among selected call-depth alternatives at error_entry"
	)
else:
	selected, old_insn, replacement_insn, final_insn = increment_candidates[0]
	runtime_alternative["selected_record"] = selected
	if not runtime_alternative["record_captured"]:
		errors.append("not all selected error_entry call-depth alternatives were captured")
	if len(old_insn) != len(final_insn) or final_insn == old_insn:
		errors.append("selected GS sarq $5 alternative has inconsistent old/final bytes")
	if runtime_alternative["record_captured"] and len(increment_candidates) == 1 and \
			len(old_insn) == len(final_insn) and final_insn != old_insn:
		runtime_alternative["bytes_validated"] = True
if not call_depth_alternative_headers:
	runtime_alternative_lines = []
runtime_alternatives_path = Path(report_path).with_name("runtime-alternatives.txt")
runtime_alternatives_path.write_text(
	"\n".join(runtime_alternative_lines) +
	("\n" if runtime_alternative_lines else "")
)
runtime_alternative["evidence_sha256"] = sha256(runtime_alternatives_path)

summary_lines = marker_payload("LIXNU_TEST_MEDIATION_IPI_PROGRESS_PASS ")
failure_lines = marker_payload("LIXNU_TEST_MEDIATION_IPI_PROGRESS_FAIL ")
summary = {}
if len(summary_lines) == 1:
	try:
		summary = parse_fields(summary_lines[0])
	except ValueError as error:
		errors.append(str(error))
elif len(summary_lines) == 0:
	errors.append("missing PASS marker")
else:
	errors.append("multiple PASS markers")

snapshot_fields = {
	"cpu", "task_pid", "preempt_count", "irqs_disabled", "hardirq",
	"serving_softirq", "in_task", "softirq_pending", "rcu_watching",
	"hardirq_stack_inuse", "stack_pointer",
}
boolean_fields = {
	"irqs_disabled", "hardirq", "serving_softirq", "in_task",
	"rcu_watching", "hardirq_stack_inuse",
}
snapshots = {}
for payload in marker_payload("LIXNU_TEST_MEDIATION_IPI_SNAPSHOT "):
	try:
		fields = parse_fields(payload)
		phase = fields.pop("phase", None)
		if phase not in {
			"owner_before", "owner_irq_off", "owner_after",
			"callback_entry", "callback_exit",
		}:
			errors.append("unknown snapshot phase: " + str(phase))
			continue
		if phase in snapshots:
			errors.append("duplicate snapshot phase: " + phase)
			continue
		missing = snapshot_fields - set(fields)
		if missing:
			errors.append(phase + " missing fields: " + ",".join(sorted(missing)))
			continue
		converted = {}
		for key, value in fields.items():
			if key in boolean_fields:
				if value not in {"0", "1"}:
					raise ValueError(phase + " invalid boolean " + key)
				converted[key] = value == "1"
			elif key in {"softirq_pending", "stack_pointer"}:
				converted[key] = int(value, 0)
			else:
				converted[key] = int(value, 10)
		snapshots[phase] = converted
	except (ValueError, TypeError) as error:
		errors.append(str(error))

required_snapshots = {
	"owner_before", "owner_irq_off", "owner_after",
	"callback_entry", "callback_exit",
}
if set(snapshots) != required_snapshots:
	errors.append("required owner and callback snapshots are incomplete")

summary_required = {
	"owner_cpu", "owner_pid", "remote_cpu", "observer_cpu", "window_ns", "ipi_queued",
	"callback_during", "completed_during", "callback_after",
	"completed_after", "many_callback_owner", "many_callback_observer",
	"wrapper_tag_errors",
}
if summary_required - set(summary):
	errors.append("PASS marker is missing summary fields")
else:
	for key in summary_required:
		try:
			summary[key] = int(summary[key], 10)
		except ValueError:
			errors.append("invalid summary integer: " + key)
	if all(isinstance(summary.get(key), int) for key in summary_required):
		if summary["owner_cpu"] == summary["remote_cpu"]:
			errors.append("owner and remote CPUs are not distinct")
		if summary["window_ns"] < 100000000:
			errors.append("IRQ-off window is shorter than 100 ms")
		for key, expected in {
			"ipi_queued": 1,
			"callback_during": 0,
			"completed_during": 0,
			"callback_after": 1,
			"completed_after": 1,
			"wrapper_tag_errors": 0,
		}.items():
			if summary[key] != expected:
				errors.append("unexpected summary value: " + key)
		if summary["observer_cpu"] in {summary["owner_cpu"], summary["remote_cpu"]}:
			errors.append("observer CPU is not distinct from owner and remote CPUs")
		if summary["many_callback_owner"] != 1 or summary["many_callback_observer"] != 1:
			errors.append("generic call-function callbacks did not reach both remote targets")

wrapper_reports = {}
for payload in marker_payload("LIXNU_TEST_MEDIATION_IPI_WRAPPER_REPORT "):
	try:
		fields = parse_fields(payload)
		cpu = int(fields["cpu"], 10)
		if cpu in wrapper_reports:
			errors.append("duplicate wrapper report for CPU " + str(cpu))
			continue
		report = {key: int(value, 10) for key, value in fields.items()}
		wrapper_reports[cpu] = report
	except (KeyError, ValueError) as error:
		errors.append("invalid wrapper report: " + str(error))

call_depth_samples = {}
call_depth_boolean_fields = {
	"irqs_disabled", "tracking_configured", "feature_present", "runtime_feature", "tracking_active",
}
call_depth_integer_fields = {"cpu", "preempt_count", "value"}
for payload in marker_payload("LIXNU_TEST_MEDIATION_IPI_CALL_DEPTH "):
	try:
		fields = parse_fields(payload)
		phase = fields.pop("phase", None)
		if phase not in {"worker_before_irq_restore", "worker_resumed"}:
			raise ValueError("unknown worker call-depth phase")
		if phase in call_depth_samples:
			raise ValueError("duplicate worker call-depth phase")
		missing = call_depth_boolean_fields.union(call_depth_integer_fields) - set(fields)
		if missing:
			raise ValueError("call-depth sample missing fields: " + ",".join(sorted(missing)))
		converted = {}
		for key, value in fields.items():
			if key in call_depth_boolean_fields:
				if value not in {"0", "1"}:
					raise ValueError("invalid call-depth boolean " + key)
				converted[key] = value == "1"
			elif key == "value":
				converted[key] = int(value, 0)
			else:
				converted[key] = int(value, 10)
		call_depth_samples[phase] = converted
	except (KeyError, ValueError) as error:
		errors.append("invalid worker call-depth sample: " + str(error))

required_call_depth_phases = {"worker_before_irq_restore", "worker_resumed"}
if set(call_depth_samples) != required_call_depth_phases:
	errors.append("worker baseline/resume call-depth samples are incomplete")

for phase, expected in {
	"worker_before_irq_restore": True,
	"worker_resumed": False,
}.items():
	if phase in call_depth_samples and call_depth_samples[phase].get("irqs_disabled") is not expected:
		errors.append(phase + " has an unexpected local IRQ state")
for sample in call_depth_samples.values():
	if sample.get("tracking_active") != (
			sample.get("tracking_configured") and sample.get("runtime_feature")):
		errors.append("worker call-depth active gate does not match config/runtime flags")
if set(call_depth_samples) == required_call_depth_phases:
	before = call_depth_samples["worker_before_irq_restore"]
	resumed = call_depth_samples["worker_resumed"]
	if before.get("cpu") != resumed.get("cpu"):
		errors.append("call-depth worker samples came from different CPUs")
	if before.get("preempt_count") != resumed.get("preempt_count"):
		errors.append("call-depth worker preempt_count did not return to its sample baseline")
	if before.get("tracking_configured") != resumed.get("tracking_configured") or \
			before.get("feature_present") != resumed.get("feature_present") or \
			before.get("runtime_feature") != resumed.get("runtime_feature") or \
			before.get("tracking_active") != resumed.get("tracking_active"):
		errors.append("call-depth worker gate state changed across the native IPI")

wrapper_snapshots = {}
wrapper_boolean_fields = {
	"irqs_disabled", "hardirq", "serving_softirq", "in_task", "in_nmi",
	"rcu_watching", "hardirq_stack_inuse", "lockdep_configured", "complete",
	"call_depth_tracking_configured", "call_depth_runtime_feature",
	"call_depth_feature_present",
	"call_depth_tracking_active", "call_depth_return_thunk_selected",
}
wrapper_integer_fields = {
	"event", "cpu", "vector", "tag", "task_pid", "preempt_count",
	"softirq_pending", "rcu_preempt_depth", "lockdep_hardirq_context",
	"lockdep_softirq_context", "lockdep_hardirqs_enabled",
	"lockdep_softirqs_enabled", "stack_pointer", "call_depth",
}
for payload in marker_payload("LIXNU_TEST_MEDIATION_IPI_WRAPPER "):
	try:
		fields = parse_fields(payload)
		phase = fields.pop("phase", None)
		if phase not in {"entry", "exit"}:
			raise ValueError("unknown wrapper phase")
		missing = wrapper_integer_fields.union(wrapper_boolean_fields) - set(fields)
		if missing:
			raise ValueError("missing fields: " + ",".join(sorted(missing)))
		converted = {}
		for key, value in fields.items():
			if key in wrapper_boolean_fields:
				if value not in {"0", "1"}:
					raise ValueError("invalid boolean " + key)
				converted[key] = value == "1"
			elif key in {"softirq_pending", "stack_pointer", "call_depth"}:
				converted[key] = int(value, 0)
			else:
				converted[key] = int(value, 10)
		key = (converted["cpu"], converted["event"])
		if key not in wrapper_snapshots:
			wrapper_snapshots[key] = {}
		if phase in wrapper_snapshots[key]:
			raise ValueError("duplicate wrapper snapshot")
		wrapper_snapshots[key][phase] = converted
	except (KeyError, ValueError) as error:
		errors.append("invalid wrapper snapshot: " + str(error))

wrapper_events = []
for (cpu, event_index), phases in sorted(wrapper_snapshots.items()):
	if set(phases) != {"entry", "exit"}:
		errors.append("wrapper event is missing entry or exit snapshot")
		continue
	entry, exit_snapshot = phases["entry"], phases["exit"]
	if entry["complete"] is not True or exit_snapshot["complete"] is not True:
		errors.append("wrapper event was not completed")
	for key in (
		"cpu", "vector", "tag", "task_pid", "preempt_count", "irqs_disabled",
		"hardirq", "serving_softirq", "in_task", "in_nmi", "rcu_watching",
		"hardirq_stack_inuse", "rcu_preempt_depth",
		"lockdep_hardirq_context", "lockdep_softirq_context",
		"lockdep_hardirqs_enabled", "lockdep_softirqs_enabled",
		"call_depth_tracking_configured", "call_depth_feature_present",
		"call_depth_runtime_feature", "call_depth_tracking_active",
		"call_depth_return_thunk_selected",
	):
		if entry.get(key) != exit_snapshot.get(key):
			errors.append("wrapper context did not return to its entry state: " + key)
	for snapshot in (entry, exit_snapshot):
		for key, expected in {
			"irqs_disabled": True, "in_nmi": False,
			"rcu_watching": True,
		}.items():
			if snapshot.get(key) != expected:
				errors.append("wrapper boundary has unexpected context: " + key)
		if snapshot.get("lockdep_configured") and (
				snapshot.get("lockdep_hardirqs_enabled", -1) != 0):
			errors.append("lockdep did not report IRQs disabled at wrapper boundary")
		if snapshot.get("call_depth_tracking_active") != (
				snapshot.get("call_depth_tracking_configured") and
				snapshot.get("call_depth_runtime_feature") and
				snapshot.get("call_depth_return_thunk_selected")):
			errors.append("wrapper call-depth active gate does not match config/runtime/thunk state")
		if not snapshot.get("call_depth_tracking_configured") and snapshot.get("call_depth") != 0:
			errors.append("call_depth value is present while call-depth tracking is not compiled")
	wrapper_events.append({"cpu": cpu, "event": event_index,
			       "tag": entry["tag"], "entry": entry,
			       "exit": exit_snapshot})

expected_wrapper_tags = {
	int(summary.get("owner_cpu", -1)): {1: 251, 2: 252},
	int(summary.get("observer_cpu", -1)): {2: 252},
}
wrapper_callbacks_correlated = set(wrapper_reports) == set(expected_wrapper_tags)
if not wrapper_callbacks_correlated:
	errors.append("wrapper reports do not match the expected target CPUs")
if set(event["cpu"] for event in wrapper_events) != set(expected_wrapper_tags):
	errors.append("wrapper events include a CPU outside the expected target set")
	wrapper_callbacks_correlated = False
for cpu, expected_tags in expected_wrapper_tags.items():
	report = wrapper_reports.get(cpu)
	if report is None:
		errors.append("missing wrapper report for CPU " + str(cpu))
		wrapper_callbacks_correlated = False
		continue
	if report.get("overflow") != 0:
		errors.append("wrapper event buffer overflowed on CPU " + str(cpu))
		wrapper_callbacks_correlated = False
	if report.get("cpu") != cpu:
		errors.append("wrapper report CPU field mismatch")
		wrapper_callbacks_correlated = False
	cpu_events = [event for event in wrapper_events if event["cpu"] == cpu]
	if report.get("count") != len(cpu_events) or report.get("count", 0) > 8:
		errors.append("wrapper report count does not match retained events on CPU " + str(cpu))
		wrapper_callbacks_correlated = False
	if [event["event"] for event in cpu_events] != list(range(len(cpu_events))):
		errors.append("wrapper event indices are not contiguous on CPU " + str(cpu))
		wrapper_callbacks_correlated = False
	for event in cpu_events:
		if event["entry"]["vector"] not in {251, 252}:
			errors.append("unexpected call-function vector on CPU " + str(cpu))
			wrapper_callbacks_correlated = False
		if event["tag"] != 0 and event["tag"] not in expected_tags:
			errors.append("unexpected callback tag on CPU " + str(cpu))
			wrapper_callbacks_correlated = False
		if event["tag"] != 0 and event["entry"]["vector"] != expected_tags.get(event["tag"]):
			errors.append("callback tag does not match its call-function vector")
			wrapper_callbacks_correlated = False
		if event["tag"] != 0:
			for snapshot in (event["entry"], event["exit"]):
				for key, expected in {
					"hardirq": False, "serving_softirq": False,
					"in_task": True, "hardirq_stack_inuse": False,
				}.items():
					if snapshot.get(key) != expected:
						errors.append("tagged wrapper event has unexpected outer context: " + key)
						wrapper_callbacks_correlated = False
				if snapshot.get("lockdep_configured") and \
						snapshot.get("lockdep_hardirq_context", -1) != 0:
					errors.append("tagged wrapper event is not in lockdep task context")
					wrapper_callbacks_correlated = False
	for tag, expected_vector in expected_tags.items():
		matches = [event for event in cpu_events if event["tag"] == tag and
			   event["entry"]["vector"] == expected_vector]
		if len(matches) != 1:
			errors.append("expected exactly one tagged callback on CPU " + str(cpu) +
				      " for tag " + str(tag))
			wrapper_callbacks_correlated = False

kernel_config = Path(os.path.join(kdir, ".config"))
config_text = kernel_config.read_text() if kernel_config.is_file() else ""
retbleed_stuff_selected = any(
	"RETBleed: Mitigation: Stuffing" in line for line in lines
)
if not retbleed_stuff_selected:
	errors.append("Skylake TCG guest did not select RETBleed call-depth stuffing")
x86_fred_disabled = "# CONFIG_X86_FRED is not set" in config_text
if not x86_fred_disabled:
	errors.append("CONFIG_X86_FRED is not disabled for wrapper-IDT audit")
nr_cpus_match = re.search(r"^CONFIG_NR_CPUS=(\d+)$", config_text, re.MULTILINE)
configured_nr_cpus = int(nr_cpus_match.group(1)) if nr_cpus_match else None
if configured_nr_cpus != 4:
	errors.append("CONFIG_NR_CPUS is not set to 4 for the three-vCPU guest")
call_depth_configured = "CONFIG_MITIGATION_CALL_DEPTH_TRACKING=y" in config_text
if not call_depth_configured and \
		"# CONFIG_MITIGATION_CALL_DEPTH_TRACKING is not set" not in config_text:
	errors.append("MITIGATION_CALL_DEPTH_TRACKING state is missing from final .config")
if not call_depth_configured:
	errors.append("MITIGATION_CALL_DEPTH_TRACKING is required for this Skylake TCG profile")
for phase, sample in call_depth_samples.items():
	if sample.get("cpu") != summary.get("owner_cpu"):
		errors.append(phase + " ran on a CPU other than owner_cpu")
	if sample.get("tracking_configured") != call_depth_configured:
		errors.append(phase + " call-depth config flag disagrees with final .config")
for snapshot in (snapshot for phases in wrapper_snapshots.values() for snapshot in phases.values()):
	if snapshot.get("call_depth_tracking_configured") != call_depth_configured:
		errors.append("wrapper call-depth config flag disagrees with final .config")
return_thunk_selections = {
	snapshot.get("call_depth_return_thunk_selected")
	for phases in wrapper_snapshots.values()
	for snapshot in phases.values()
}
if len(return_thunk_selections) != 1:
	errors.append("effective call-depth return-thunk selection is missing or inconsistent")
call_depth_return_thunk_selected = next(iter(return_thunk_selections), None)
if call_depth_return_thunk_selected is not True:
	errors.append("effective x86_return_thunk is not call_depth_return_thunk")
if not any(sample.get("feature_present") for sample in call_depth_samples.values()):
	errors.append("boot CPU does not report the call-depth mitigation capability")
if not any(sample.get("runtime_feature") for sample in call_depth_samples.values()):
	errors.append("call-depth runtime feature is disabled in the Skylake TCG guest")

for phase, snapshot in snapshots.items():
	if summary.get("owner_cpu") is not None and snapshot["cpu"] != summary["owner_cpu"]:
		errors.append(phase + " ran on a CPU other than owner_cpu")
	if phase.startswith("owner_") and summary.get("owner_pid") is not None and \
			snapshot["task_pid"] != summary["owner_pid"]:
		errors.append(phase + " ran in a task other than owner_pid")
	if phase.startswith("owner_") and isinstance(summary.get("owner_pid"), int) and \
			summary["owner_pid"] <= 0:
		errors.append("owner_pid is not a valid kthread PID")
	if phase in {"owner_before", "owner_after"}:
		for key, expected in {
			"irqs_disabled": False,
			"hardirq": False,
			"serving_softirq": False,
			"in_task": True,
			"rcu_watching": True,
			"hardirq_stack_inuse": False,
		}.items():
			if snapshot.get(key) != expected:
				errors.append(phase + " unexpected context value: " + key)
	if phase == "owner_irq_off":
		for key, expected in {
			"irqs_disabled": True,
			"hardirq": False,
			"serving_softirq": False,
			"in_task": True,
			"rcu_watching": True,
			"hardirq_stack_inuse": False,
		}.items():
			if snapshot.get(key) != expected:
				errors.append(phase + " unexpected context value: " + key)
	for key, expected in {
		"hardirq": True,
		"serving_softirq": False,
		"in_task": False,
		"rcu_watching": True,
	}.items() if phase.startswith("callback_") else ():
		if snapshot.get(key) != expected:
			errors.append(phase + " unexpected context value: " + key)
	if phase.startswith("callback_") and snapshot["irqs_disabled"] is not True:
		errors.append(phase + " did not run with local IRQs disabled")

owner_before = snapshots.get("owner_before", {})
owner_irq_off = snapshots.get("owner_irq_off", {})
owner_after = snapshots.get("owner_after", {})
owner_cpu = summary.get("owner_cpu")
owner_pid = summary.get("owner_pid")
owner_preempt_baseline = owner_before.get("preempt_count")
if not isinstance(owner_cpu, int) or not isinstance(owner_pid, int) or \
		owner_pid <= 0 or not isinstance(owner_preempt_baseline, int):
	errors.append("missing owner identity or preempt_count baseline for wrapper audit")
	wrapper_callbacks_correlated = False
else:
	for event in wrapper_events:
		if event["cpu"] != owner_cpu or event["tag"] not in {1, 2}:
			continue
		for snapshot in (event["entry"], event["exit"]):
			if snapshot.get("task_pid") != owner_pid:
				errors.append("tagged owner wrapper ran in a task other than owner_pid")
				wrapper_callbacks_correlated = False
			if snapshot.get("preempt_count") != owner_preempt_baseline + 1:
				errors.append("tagged owner wrapper preempt_count is not baseline plus one")
				wrapper_callbacks_correlated = False
callback_snapshots = [
	snapshots[phase]
	for phase in ("callback_entry", "callback_exit")
	if phase in snapshots
]
if owner_before and owner_after:
	for key in (
		"cpu", "task_pid", "preempt_count", "irqs_disabled", "hardirq",
		"serving_softirq", "in_task", "rcu_watching", "hardirq_stack_inuse",
	):
		if owner_before.get(key) != owner_after.get(key):
			errors.append("owner context did not return to baseline: " + key)
if owner_before and owner_irq_off and \
		owner_irq_off.get("preempt_count") != owner_before.get("preempt_count", -2) + 1:
	errors.append("owner IRQ-off preempt_count is not baseline plus one")

powerdown = any("reboot: Power down" in line for line in lines)
vm_pass_marker = any(
	"LIXNU_TEST_MEDIATION_IPI_PROGRESS_VM_PASS" in line for line in lines
)
if not powerdown:
	errors.append("missing Linux guest poweroff marker")
if not vm_pass_marker:
	errors.append("missing disposable VM pass marker")
if int(exit_status) != 0:
	errors.append("QEMU exit status was not zero")
if failure_lines:
	errors.append("kernel emitted an IPI progress FAIL marker")

release_path = os.path.join(kdir, "include/config/kernel.release")
kernel_release = Path(release_path).read_text().strip() if os.path.isfile(release_path) else None
report = {
	"schema": "lixnu-test-ipi-progress-v8",
	"result": "pass" if not errors else "fail",
	"execution": {
		"guest": "disposable Linux x86_64 v6.12",
		"accelerator": "QEMU TCG",
		"cpu_model": qemu_cpu_model,
		"virtual_cpus": 3,
		"configured_nr_cpus": configured_nr_cpus,
		"x86_fred_enabled": not x86_fred_disabled,
		"qemu_exit_status": int(exit_status),
		"linux_guest_poweroff": powerdown,
		"kernel_release": kernel_release,
		"kernel_command_line": kernel_command_line,
	},
	"summary": summary,
	"snapshots": snapshots,
	"wrapper_reports": {str(cpu): value for cpu, value in wrapper_reports.items()},
	"wrapper_events": wrapper_events,
	"call_depth_control": {
		"tracking_configured": call_depth_configured,
		"samples": call_depth_samples,
		"runtime_entry_alternative": runtime_alternative,
		"retbleed_stuff_selected": retbleed_stuff_selected,
		"return_thunk_selected": call_depth_return_thunk_selected,
		"measurement_status": "effective_thunk_selected" if (
			call_depth_configured and
			retbleed_stuff_selected and
			call_depth_return_thunk_selected is True and
			any(sample.get("feature_present") for sample in call_depth_samples.values()) and
			any(sample.get("runtime_feature") for sample in call_depth_samples.values())
		) else "not_exercised",
		"feature_present": next((sample["feature_present"]
			for sample in call_depth_samples.values()), None),
		"runtime_feature_enabled": next((sample["runtime_feature"]
			for sample in call_depth_samples.values()), None),
		"active_gate": next((
			snapshot["call_depth_tracking_active"]
			for phases in wrapper_snapshots.values()
			for snapshot in phases.values()
		), None),
	},
	"inputs": {
		"linux_source_archive_sha256": sha256(source_archive),
		"kernel_config_sha256": sha256(os.path.join(kdir, ".config")),
		"kernel_image_sha256": sha256(kernel),
		"kernel_vmlinux_sha256": sha256(os.path.join(kdir, "vmlinux")),
		"mediation_patch_sha256": sha256(os.path.join(repo, "patches/linux/x86_64/0002-lixnu-test-mediation.patch")),
		"wrapper_audit_patch_sha256": sha256(os.path.join(repo, "patches/linux/x86_64/0006-lixnu-test-ipi-wrapper-audit.patch")),
		"wrapper_tags_patch_sha256": sha256(os.path.join(repo, "patches/linux/x86_64/0007-lixnu-test-ipi-wrapper-tags.patch")),
		"call_depth_control_patch_sha256": sha256(os.path.join(repo, "patches/linux/x86_64/test-ipi-call-depth-observer.patch")),
		"probe_source_sha256": sha256(os.path.join(repo, "tests/x86_64/kernel-ipi-progress/lixnu_ipi_progress_probe.c")),
		"test_harness_sha256": sha256(os.path.join(repo, "tests/x86_64/test-kernel-ipi-progress-vm.sh")),
		"serial_log_sha256": sha256(log_path),
		"runtime_alternatives_sha256": sha256(runtime_alternatives_path),
	},
	"checks": {
		"disposable_vm_pass_marker": vm_pass_marker,
		"owner_and_callback_snapshots_captured": set(snapshots) == required_snapshots,
		"owner_task_and_cpu_identity_preserved": bool(owner_before and owner_after) and all(
			owner_before.get(key) == owner_after.get(key)
			for key in ("cpu", "task_pid")
		),
		"owner_context_returned_to_baseline": bool(owner_before and owner_after) and all(
			owner_before.get(key) == owner_after.get(key)
			for key in (
				"preempt_count", "irqs_disabled", "hardirq", "serving_softirq",
				"in_task", "rcu_watching", "hardirq_stack_inuse",
			)
		),
		"owner_irq_off_snapshot_valid": bool(owner_before and owner_irq_off) and (
			owner_irq_off.get("irqs_disabled") is True and
			owner_irq_off.get("preempt_count") == owner_before.get("preempt_count", -2) + 1
		),
		"callback_runs_in_hardirq_with_irqs_disabled": len(callback_snapshots) == 2 and all(
			snapshot.get("hardirq") is True and snapshot.get("irqs_disabled") is True
			for snapshot in callback_snapshots
		),
		"wrapper_entry_exit_selected_context_fields_match": bool(wrapper_events) and all(
			all(event["entry"].get(key) == event["exit"].get(key) for key in (
				"vector", "tag", "cpu", "task_pid", "preempt_count", "irqs_disabled",
				"hardirq", "serving_softirq", "in_task", "in_nmi", "rcu_watching",
				"hardirq_stack_inuse", "rcu_preempt_depth",
				"lockdep_hardirq_context", "lockdep_softirq_context",
				"lockdep_hardirqs_enabled", "lockdep_softirqs_enabled",
				"call_depth_tracking_configured", "call_depth_feature_present",
				"call_depth_runtime_feature", "call_depth_tracking_active",
				"call_depth_return_thunk_selected",
			)) for event in wrapper_events
		),
		"test_callbacks_correlated_to_linux_wrappers": wrapper_callbacks_correlated,
		"worker_call_depth_samples_captured": set(call_depth_samples) == required_call_depth_phases,
		"call_depth_worker_cpu_and_preempt_state_restored": (
			set(call_depth_samples) == required_call_depth_phases and
			call_depth_samples["worker_before_irq_restore"].get("cpu") ==
			call_depth_samples["worker_resumed"].get("cpu") and
			call_depth_samples["worker_before_irq_restore"].get("preempt_count") ==
			call_depth_samples["worker_resumed"].get("preempt_count")
		),
		"runtime_call_depth_entry_alternative_selected": runtime_alternative["selected_by_linux"],
		"runtime_call_depth_entry_bytes_validated": runtime_alternative["bytes_validated"],
		"call_depth_config_matches_build_config": all(
			sample.get("tracking_configured") == call_depth_configured
			for sample in call_depth_samples.values()
		) and all(
			snapshot.get("call_depth_tracking_configured") == call_depth_configured
			for phases in wrapper_snapshots.values() for snapshot in phases.values()
		),
		"call_depth_gate_flags_consistent": all(
			sample.get("tracking_active") == (
				sample.get("tracking_configured") and sample.get("runtime_feature"))
			for sample in call_depth_samples.values()
		) and all(
			snapshot.get("call_depth_tracking_active") == (
				snapshot.get("call_depth_tracking_configured") and
				snapshot.get("call_depth_runtime_feature") and
				snapshot.get("call_depth_return_thunk_selected"))
			for phases in wrapper_snapshots.values() for snapshot in phases.values()
		),
		"retbleed_call_depth_stuffing_selected": retbleed_stuff_selected,
		"boot_cpu_call_depth_feature_present": any(
			sample.get("feature_present") for sample in call_depth_samples.values()
		),
		"runtime_call_depth_feature_enabled": any(
			sample.get("runtime_feature") for sample in call_depth_samples.values()
		),
		"effective_call_depth_return_thunk_selected":
			call_depth_return_thunk_selected is True,
		"x86_fred_disabled": x86_fred_disabled,
		"kernel_config_supports_three_vcpus": configured_nr_cpus == 4,
		"linux_guest_poweroff_observed": powerdown,
	},
	"errors": errors,
	"limitations": [
		"Wrapper snapshots describe normal Linux v6.12 call-function IDT wrappers in a disposable QEMU TCG guest; entry is after irqentry_enter accounting and exit is before irqentry_exit.",
		"Opt-in per-CPU tags correlate the test callbacks with their Linux wrapper snapshots in this fixture only; untagged wrapper samples are retained as background traffic.",
		"The generic tagged callback is delivered while the owner kthread is non-preemptible with IRQs enabled; this characterizes the task-context fixture path, not a wrapper arriving during softirq processing.",
		"The wrapper hooks do not prove pre-IPI state or post-iret return to baseline, and they do not cover the FRED path.",
		"Call-depth values are raw samples: worker baseline is read immediately before local_irq_restore, resumed is the first read after it returns, and wrapper values are captured after irqentry_enter and before irqentry_exit. Config, boot-CPU feature presence, effective runtime feature, RETBleed stuffing selection, and the x86_return_thunk pointer comparison are separate fields. The artifact includes the selected X86_FEATURE_CALL_DEPTH alternative at error_entry from debug-alternative=1, plus its old, replacement and computed final bytes, and final vmlinux disassembly for the return thunks. Linux logs these bytes immediately before text_poke_early; they are not a readback of patched memory or evidence of executing that instruction, and do not establish bridge call-depth or physical behavior.",
		"This does not exercise the TLB bridge, enter XNU, or establish host recovery or physical Intel/AMD support.",
		"The stack pointer is a point sample, not a historical stack high-water, budget, or headroom measurement.",
		"hardirq_stack_inuse is an observed Linux state flag, not proof of bridge-stack safety.",
		"The shutdown marker is Linux guest poweroff, not XNU-initiated macOS shutdown.",
	],
}
Path(report_path).write_text(json.dumps(report, indent=2, sort_keys=True) + "\n")
PY
if (( status != 0 )) || \
	! grep -Fx 'LIXNU_TEST_MEDIATION_IPI_PROGRESS_VM_PASS' "$stage/qemu.txt" >/dev/null || \
	! grep -F 'reboot: Power down' "$stage/qemu.txt" >/dev/null || \
	! python3 -c 'import json,sys; sys.exit(0 if json.load(open(sys.argv[1]))["result"] == "pass" else 1)' "$stage/ipi-progress-evidence.json"; then
	cat "$stage/qemu.txt" >&2
	echo "test-only Linux IPI progress VM failed (status $status)" >&2
	exit 1
fi
grep -F 'LIXNU_TEST_MEDIATION_IPI_' "$stage/qemu.txt"
