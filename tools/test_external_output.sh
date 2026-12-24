#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
cc -std=c11 -Wall -Wextra -Werror -pthread tools/test_external_target.c runtime/nvn/vulkan/target_mailbox.c -o "$tmp/target"
"$tmp/target"
cc -std=c11 -Wall -Wextra -Werror -Iandroid/deps/out/include tools/test_external_present_retire.c runtime/nvn/vulkan/present_retire.c -o "$tmp/retire"
"$tmp/retire"
