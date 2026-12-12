#!/bin/bash
# From a fresh clone to the live TUI in one command.
#
# Usage: ./quickstart.sh [--check] [--yes] [--dry-run] [workload] [ipc]
#   workload, ipc  what to watch (default: io-intensive unix; see run.sh)
#   --check        only check the prerequisites and build; install nothing,
#                  ask nothing, start nothing. Exits non-zero if one is missing.
#   --yes          install what is missing without asking
#   --dry-run      print the install, build and run commands instead of
#                  running them
#
# Steps:
#   1. checks clang, llvm, libbpf-dev, libelf-dev, zlib1g-dev, bpftool,
#      bazel (version from .bazelversion), python3 + rich for you (the TUI
#      does not run as root) and stress-ng (optional, for scenarios/), and
#      prints the exact install command for each one that is missing;
#   2. offers to install them: `sudo apt-get install` (Ubuntu/Debian only;
#      elsewhere it prints the package names), and rich with
#      `pip install --user`, or in .venv/ if pip refuses (PEP 668);
#   3. bazel build //...
#   4. checks that the observer can run as root: the passwordless sudo rule
#      (docs/WORKFLOW.md), or asks for your password once, like run.sh;
#   5. ./run.sh <workload> <ipc> --tui (press q to quit).

set -euo pipefail

check=0 yes=0 dry=0
pos=()
for arg in "$@"; do
	case $arg in
	--check) check=1 ;;
	--yes | -y) yes=1 ;;
	--dry-run) dry=1 ;;
	-h | --help)
		sed -n '2,/^$/s/^# \{0,1\}//p' "$0"
		exit 0
		;;
	-*)
		echo "unknown option: $arg (see $0 --help)" >&2
		exit 2
		;;
	*) pos+=("$arg") ;;
	esac
done
workload=${pos[0]:-io-intensive}
ipc=${pos[1]:-unix}

root=$(cd "$(dirname "$0")" && pwd)
cd "$root"
# bpftool often lives in sbin, outside a normal user's PATH (as in BUILD.bazel).
export PATH="$PATH:/usr/sbin:/usr/local/sbin"

ok() { printf '  ok       %s\n' "$*"; }
miss() { printf '  MISSING  %s\n' "$*"; }
warn() { printf '  warning  %s\n' "$*"; }

# Runs a command, or only prints it with --dry-run.
run() {
	if [ "$dry" = 1 ]; then
		printf '  would run: %s\n' "$*"
	else
		"$@"
	fi
}

# Asks y/N; --yes answers yes; no terminal and no --yes answers no.
confirm() {
	[ "$yes" = 1 ] && return 0
	[ -t 0 ] || return 1
	local answer
	read -r -p "$1 [y/N] " answer
	[[ $answer == [yY]* ]]
}

# The Python the TUI runs with: the same choice as run.sh --tui.
tui_python() {
	if "$root/.venv/bin/python3" -c 'import rich' 2>/dev/null; then
		echo "$root/.venv/bin/python3"
	else
		echo python3
	fi
}

kernel=$(uname -r)
apt=()  # apt packages to install
fatal=0 # missing prerequisites that apt cannot install
need_rich=0

echo "== prerequisites"
have_cmd() { command -v "$1" >/dev/null 2>&1; }
check_cmd() { # check_cmd <command> <apt package>
	if have_cmd "$1"; then ok "$1"; else
		miss "$1  (sudo apt-get install -y $2)"
		apt+=("$2")
	fi
}
check_header() { # check_header <file> <apt package>
	if [ -f "$1" ]; then ok "$2 ($1)"; else
		miss "$2  (sudo apt-get install -y $2)"
		apt+=("$2")
	fi
}

check_cmd clang clang
check_cmd llvm-strip llvm
check_header /usr/include/bpf/libbpf.h libbpf-dev
check_header /usr/include/libelf.h libelf-dev
check_header /usr/include/zlib.h zlib1g-dev

# The linux-tools-common wrapper exists even when the tools for this kernel
# are missing, so the check runs it.
if bpftool version >/dev/null 2>&1; then ok "bpftool"; else
	miss "bpftool  (sudo apt-get install -y linux-tools-common linux-tools-$kernel)"
	apt+=(linux-tools-common "linux-tools-$kernel")
fi

want_bazel=$(cat .bazelversion)
if have_cmd bazel; then
	got_bazel=$(bazel --version 2>/dev/null | awk '{print $2}')
	if [ "$got_bazel" = "$want_bazel" ]; then ok "bazel $got_bazel"; else
		warn "bazel ${got_bazel:-?}, .bazelversion wants $want_bazel (bazelisk picks it by itself)"
	fi
elif have_cmd bazelisk; then
	miss "bazel  (bazelisk is installed: ln -s \"\$(command -v bazelisk)\" ~/.local/bin/bazel)"
	fatal=1
else
	miss "bazel $want_bazel  (bazelisk reads .bazelversion: mkdir -p ~/.local/bin && curl -fLo ~/.local/bin/bazel https://github.com/bazelbuild/bazelisk/releases/latest/download/bazelisk-linux-amd64 && chmod +x ~/.local/bin/bazel)"
	fatal=1
fi

if ! have_cmd python3; then
	miss "python3  (sudo apt-get install -y python3 python3-pip python3-venv)"
	apt+=(python3 python3-pip python3-venv)
	need_rich=1
else
	py=$(tui_python)
	if "$py" -c 'import rich' 2>/dev/null; then ok "python3 + rich, as $(id -un) ($py)"; else
		miss "rich for $(id -un)  (python3 -m pip install --user -r tools/requirements.txt)"
		need_rich=1
	fi
fi

if have_cmd stress-ng; then ok "stress-ng (optional)"; else
	warn "stress-ng not found: optional, only scenarios/ need it (sudo apt-get install -y stress-ng)"
fi

missing=$((${#apt[@]} + fatal + need_rich))
if [ "$missing" -gt 0 ]; then
	if [ "$check" = 1 ]; then
		echo "error: prerequisites missing (see above); run ./quickstart.sh to install them." >&2
		exit 1
	fi
	if [ "$fatal" = 1 ]; then
		echo "error: install bazel with the command above, then rerun ./quickstart.sh." >&2
		exit 1
	fi

	if [ ${#apt[@]} -gt 0 ]; then
		echo "== install: sudo apt-get install -y ${apt[*]}"
		if ! have_cmd apt-get; then
			echo "error: no apt-get: install these packages (Debian/Ubuntu names) with your distribution's tool: ${apt[*]}" >&2
			exit 1
		fi
		confirm "Install them now?" || {
			echo "error: not installed; run: sudo apt-get install -y ${apt[*]}" >&2
			exit 1
		}
		run sudo apt-get update -q
		run sudo apt-get install -y "${apt[@]}"
	fi

	if [ "$need_rich" = 1 ]; then
		echo "== install rich for $(id -un): python3 -m pip install --user -r tools/requirements.txt"
		confirm "Install it now?" || {
			echo "error: not installed; run: python3 -m pip install --user -r tools/requirements.txt" >&2
			exit 1
		}
		if [ "$dry" = 1 ]; then
			run python3 -m pip install --user -r tools/requirements.txt
			echo "  (if pip refuses, PEP 668:)"
			run python3 -m venv .venv
			run .venv/bin/python3 -m pip install -r tools/requirements.txt
		elif ! python3 -m pip install --user -r tools/requirements.txt; then
			echo "pip --user refused (PEP 668?): installing into .venv/ instead." >&2
			python3 -m venv .venv || {
				echo "error: python3 -m venv failed; run: sudo apt-get install -y python3-venv" >&2
				exit 1
			}
			.venv/bin/python3 -m pip install -r tools/requirements.txt
		fi
	fi
fi

echo "== build: bazel build //..."
run bazel build //...

echo "== root access for the observer"
obs=$root/bazel-bin/observer/observer
if [ "$(id -u)" -eq 0 ]; then
	ok "running as root"
elif sudo -n "$obs" --help >/dev/null 2>&1; then
	ok "passwordless sudo rule for $(readlink -f "$obs")"
elif [ "$check" = 1 ]; then
	warn "no passwordless sudo rule for the observer: run.sh will ask for your password once (rule: docs/WORKFLOW.md, \"Running the observer\")"
else
	echo "  no passwordless sudo rule for the observer (docs/WORKFLOW.md): asking for your password once."
	run sudo -v
fi

if [ "$check" = 1 ]; then
	echo "== ready: ./quickstart.sh (or ./run.sh $workload $ipc --tui) opens the TUI"
	exit 0
fi

echo "== ./run.sh $workload $ipc --tui   (q quits)"
if [ "$dry" = 1 ]; then
	run ./run.sh "$workload" "$ipc" --tui
else
	exec ./run.sh "$workload" "$ipc" --tui
fi
