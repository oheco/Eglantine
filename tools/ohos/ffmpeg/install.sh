#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later

set -eu
test "$1" = -m && test "$2" = 644 || exit 2
shift 2
exec cp "$@"
