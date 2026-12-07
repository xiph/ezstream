#!/bin/sh

test -z "${1}" && echo "test artist - other title"
test x"${1}" = "xartist" && echo "test artist"
test x"${1}" = "xtitle" && echo "other title"

exit 0
