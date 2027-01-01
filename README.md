# About

Ezstream is a command line source client for media streams, primarily for
streaming to Icecast servers.

It allows the creation of media streams based on input from files or standard
input that is piped through an optional external de- and encoder. As every
part of this chain is highly configurable, ezstream can be useful in a large
number of streaming setups.

It uses libshout to communicate with streaming servers and currently supports
Ogg, MP3, WebM, and Matroska streams using the HTTP, ICY, and RoarAudio
protocols. Opus audio can be streamed in Ogg, WebM, and Matroska; MPEG-TS
streams are not supported. It uses TagLib to read and manage metadata in
numerous media files.

Ezstream is free software and licensed under the GNU General Public License.
See the `COPYING` file for details.


# Dependencies

Ezstream depends on:

 - [libshout](https://www.icecast.org/download/) version 2.4.3 or newer
 - [libxml](http://xmlsoft.org/) version 2.9.5 or newer
 - [TagLib](https://taglib.github.io/) for C version 1.x (1.4 or newer
   recommended)

Ezstream optionally uses:

 - [libiconv](https://www.gnu.org/software/libiconv/) on systems where
   `iconv()` is not available in libc, for basic non-ASCII charset support in
   metadata and filenames

Building ezstream depends on:

 - [check](https://libcheck.github.io/check) unit testing framework for C
 - [pkg-config](https://www.freedesktop.org/wiki/Software/pkg-config/) or
   compatible replacements
 - [GNU make](https://www.gnu.org/software/make/) in case the system make(1)
   does not work

Developers of ezstream also need:

 - [gettext](https://www.gnu.org/software/gettext/)
 - [autoconf](https://www.gnu.org/software/autoconf/) version 2.69
 - [automake](https://www.gnu.org/software/automake/)
 - [libtool](https://www.gnu.org/software/libtool/)

# Installation

The ezstream software uses the GNU auto-tools to configure, build, and
install on a variety of systems. Several (additional) configuration options
are available.

Run `./configure --help` to get an overview.

The compilation and installation process then boils down to the usual

```console
    $ ./configure --help | less         # Skim over the available options
    $ ./configure [options] && make && [sudo] make install
                                        # Configure, build and install
                                        # [as root] the software
```

If this procedure is unfamiliar to you, please consult the `INSTALL` file for
more detailed instructions.

On systems where the libshout installation does not include the required
shout.pc file for `pkg-config(1)`, the non-standard `shout-config` utility
is available. However, the ezstream build system does not support the latter.

If this is an issue, configure ezstream with

```console
    $ ./configure \
        LIBSHOUT_CPPFLAGS="$(shout-config --cppflags)" \
        LIBSHOUT_CFLAGS="$(shout-config --cflags-only)" \
        LIBSHOUT_LIBS="$(shout-config --libs)"
```

If needed, verbose configuration error messages can be found in the
`config.log` file.

When working on a fresh checkout from source control, the `autogen.sh` script
must be run first.

## Confinement

Ezstream confines some of its own processes to what they need, with Landlock
and seccomp on Linux, and pledge and unveil on OpenBSD. External programs are
not confined.

On Linux, `configure` warns about missing parts. Ezstream works without them.
They require:

 - Linux 5.13 or newer, with
   [Landlock enabled](https://docs.kernel.org/userspace-api/landlock.html#kernel-support)
 - current kernel headers
 - an x86-64, ARM, or 64-bit RISC-V processor

Use `./configure --without-confinement` to disable it at build time.

If ezstream logs that its confinement is degraded or has failed, please report
it.


# Usage

Once ezstream is installed successfully, type `man ezstream` on the command
line for a comprehensive manual. This distribution package also comes with
example configuration files that can be used as a guide to configure
ezstream.

As ezstream is a source client, a media streaming server like Icecast
must be available to distribute the stream to listening clients. See
(https://www.icecast.org/) for more information and resources.


# External Decoders/Encoders

Ezstream should be able to work with any media decoder and encoder that
fulfills the following requirements:

 1. Must be an executable that can be run from the command line without the
    need for a graphical display or terminal
 2. Decoding software must be able to write raw audio data to standard output
 3. Encoding software must be able to either
    1. read raw audio data from standard input, or
    2. read the media files itself

The following incomplete list of programs shows a few that are known to work.
These are also used in the example configuration files:

 - MP3
   - Decoder: madplay (https://www.underbit.com/products/mad/)
   - Encoder: lame (https://lame.sourceforge.io/)

 - Ogg Vorbis (https://xiph.org/vorbis/):
   - Decoder: oggdec
   - Encoder: oggenc

 - Ogg Opus (https://opus-codec.org/):
   - Decoder: opusdec
   - Encoder: opusenc

 - FLAC (https://xiph.org/flac/):
   - Decoder: flac
   - Encoder: flac (requires Ogg FLAC output)

 - Ogg Theora:
   - Encoder: ffmpeg (https://ffmpeg.org/)

## Hints

 - x264 writes its first output sooner with `-tune zerolatency`, which
   shortens the gap between two tracks.
 - For live video, the decoder should write NUT or Matroska. Raw video stays
   damaged if a stream starts or returns in the middle of a picture.
 - When live video returns, players may freeze on an old picture. With ffmpeg
   as the encoder, `-vf 'select=gt(n\,0)'` leaves that picture out.
 - With a live input, opusenc is about 4 seconds behind, oggenc 1 second, and
   lame less than half a second.
 - While a stream plays, Icecast can only change the metadata of MP3 and Ogg
   Vorbis. MP3 streams have a single field for artist and title.
 - Servers, players, and encoders may not support every character in metadata.
   In streams other than Ogg, only those of ISO-8859-1 are safe.


# Development

 - Xiph.org Gitlab: https://gitlab.xiph.org/xiph/ezstream/
 - GitHub mirror: https://github.com/xiph/ezstream/
