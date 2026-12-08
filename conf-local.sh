#!/bin/sh

exec ./configure CPPFLAGS=-I/usr/local/include LDFLAGS=-L/usr/local/lib $*
