#!/bin/sh

test -z "${1}" && echo "other artist - other title"
test x"${1}" = "xartist" && echo "other artist"
test x"${1}" = "xtitle" && echo "other title"

exit 0
