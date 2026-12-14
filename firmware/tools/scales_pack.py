#!/usr/bin/env python3
"""The scale files of a zip archive as one file, for pianotool to hold.

    python3 tools/scales_pack.py OUT [ZIP]
    python3 tools/scales_pack.py - ZIP

The Makefile runs it. pianotool's page has a tab that shows scales to
choose from (pianotool/src/library.rs). The ones it is built with are the
Scala scale archive's, some 5000 files, if `make scales` has fetched that
(deps/scales.zip). Nothing of the archive is in this repository.

Rust has no reader of zip archives without a library, and pianotool has
no library. So the build unpacks the archive here, into a pack:

    piano scales 1          one line that says what the file is
    NAME                    then, for every scale file: its name,
    LENGTH                  how many bytes it has,
    ...                     and the bytes, as they are in the archive

Without ZIP the pack has the first line and no more, and pianotool is
built with no scales inside. With `-` for OUT nothing is written: that is
a look at whether ZIP is an archive of scale files at all.

OUT is left alone when it is this pack already, so that `make` does not
build pianotool again for nothing.

The archive is not trusted. Nothing of it is unpacked to a disk, a name in
it is never a path, and what it may hold is limited: so many files, each
no longer than a scale file is. What is in the files is pianotool's to
judge (pianotool/src/scale.rs).

Needs Python 3.8 and nothing else.
"""

import os
import sys
import zipfile

FIRST = b"piano scales 1\n"

LONGEST = 1 << 18       # a scale file, as pianotool's scale::LONGEST has it
NAME_MOST = 100         # letters of a file's name, as pianotool keeps them
FILES_MOST = 20000      # scale files in an archive
ZIP_MOST = 16 << 20     # bytes of the archive itself
ALL_MOST = 64 << 20     # and of all its scale files, unpacked


class Failure(Exception):
    pass


def kept_name(member):
    """The scale file's name of an archive member's, or None: its last
    part, if that is a name pianotool keeps as it is."""
    name = member.replace("\\", "/").rsplit("/", 1)[-1]
    if not name.lower().endswith(".scl") or len(name) > NAME_MOST or name != name.strip():
        return None
    if any(ord(c) < 32 or 127 <= ord(c) < 160 or c in "\u2028\u2029" for c in name):
        return None
    try:
        name.encode("utf-8")
    except UnicodeEncodeError:
        return None
    return name


def scale_files(path):
    """The scale files of the archive: ({name: bytes}, how many more it
    has that were left out)."""
    try:
        size = os.path.getsize(path)
    except OSError as e:
        raise Failure("%s: %s" % (path, e.strerror or e))
    if size > ZIP_MOST:
        raise Failure("%s: it is larger than an archive of scale files is" % path)
    files, left_out, total = {}, 0, 0
    try:
        with zipfile.ZipFile(path) as archive:
            for info in archive.infolist():
                if info.is_dir() or not info.filename.lower().endswith(".scl"):
                    continue
                name = kept_name(info.filename)
                if name is None or name in files or info.file_size > LONGEST:
                    left_out += 1
                    continue
                if len(files) == FILES_MOST:
                    raise Failure("%s: it has more scale files than are taken (%d)"
                                  % (path, FILES_MOST))
                with archive.open(info) as member:
                    data = member.read(LONGEST + 1)
                if len(data) > LONGEST:
                    left_out += 1
                    continue
                total += len(data)
                if total > ALL_MOST:
                    raise Failure("%s: its scale files are more than are taken (%d bytes)"
                                  % (path, ALL_MOST))
                files[name] = data
    except Failure:
        raise
    except Exception as e:
        # whatever Python's readers of archives say of one that is spoilt: there
        # is one kind of it for every way a member can be packed
        raise Failure("%s: it cannot be read as a zip archive (%s)" % (path, e))
    return files, left_out


def pack(files):
    """The pack of {name: bytes}, the files in the order of their names."""
    parts = [FIRST]
    for name in sorted(files, key=lambda name: (name.lower(), name)):
        parts += [name.encode("utf-8"), b"\n%d\n" % len(files[name]), files[name]]
    return b"".join(parts)


def unpack(data):
    """[(name, bytes)] of a pack, as pianotool reads it. For the tests."""
    if not data.startswith(FIRST):
        raise ValueError("that is no pack of scales")
    at, files = len(FIRST), []
    while at < len(data):
        end = data.index(b"\n", at)
        after = data.index(b"\n", end + 1)
        length = int(data[end + 1:after])
        if after + 1 + length > len(data):
            raise ValueError("the pack ends in a file")
        files.append((data[at:end].decode("utf-8"), data[after + 1:after + 1 + length]))
        at = after + 1 + length
    return files


def main(argv=None, stream=None):
    argv = sys.argv[1:] if argv is None else argv
    stream = stream or sys.stdout
    if len(argv) not in (1, 2) or argv[0].startswith("--") or argv == ["-"]:
        print(__doc__.strip(), file=sys.stderr)
        return 2
    out = argv[0]
    try:
        if len(argv) == 2:
            files, left_out = scale_files(argv[1])
            if not files:
                raise Failure("%s: there is no scale file (.scl) in it" % argv[1])
            said = "%d scale files of %s" % (len(files), argv[1])
            if left_out:
                said += (" (%d more were left out: a name that cannot be kept, or too long)"
                         % left_out)
        else:
            files = {}
            said = ("no scales: there is no archive of them (`make scales` fetches it). "
                    "pianotool is built with none inside")
        data = pack(files)
        if out == "-":
            print(said, file=stream)
            return 0
        try:
            with open(out, "rb") as f:
                same = f.read(len(data) + 1) == data
        except OSError:
            same = False
        if not same:
            with open(out + ".new", "wb") as f:
                f.write(data)
            os.replace(out + ".new", out)
        print("%s: %s" % (out, said), file=stream)
    except Failure as e:
        print("error: %s" % e, file=sys.stderr)
        return 1
    except OSError as e:
        print("error: %s: %s" % (out, e.strerror or e), file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
