#!/usr/bin/env python3
"""Tests for tools/scales_pack.py.

    python3 tests/test_scales_pack.py        (or: make test-tools)

The script makes one file of an archive's scale files for pianotool to
hold. The archive is somebody else's and is not trusted, so most of this
is archives that are not what they should be: every one is made up here.

What pianotool reads of a pack is in tests/test_pianotool.py (`Scales`).
The numbers the two share are compared here, read from pianotool's source.

The pack that pianotool is built with is in this repository, pianotool/
scales.pack: the Scala scale archive as this script packed it. That it is
such a pack, and says whose the scales are, is looked at here as well.
"""

import contextlib
import io
import os
import re
import struct
import sys
import tempfile
import unittest
import zipfile

sys.dont_write_bytecode = True
HERE = os.path.dirname(os.path.abspath(__file__))
FIRMWARE = os.path.normpath(os.path.join(HERE, ".."))
sys.path.insert(0, os.path.join(FIRMWARE, "tools"))

import scales_pack  # noqa: E402
from scales_pack import FIRST, LONGEST, kept_credit, kept_name, pack, unpack  # noqa: E402

FIFTHS = b"! fifths.scl\nfifths\n 2\n 3/2\n 2/1\n"
WHOSE = "Some scales \xa9 Somebody, some.where/scales"
WHOSE_LINE = WHOSE.encode("utf-8") + b"\n"
SCALA = "Scala scale archive \xa9 Manuel Op de Coul, huygens-fokker.org/scala"


class Case(unittest.TestCase):
    def setUp(self):
        self.dir = tempfile.TemporaryDirectory()
        self.addCleanup(self.dir.cleanup)

    def path(self, name):
        return os.path.join(self.dir.name, name)

    def zipped(self, members, name="scales.zip"):
        """An archive of [(member's name, bytes)]; where it is."""
        with zipfile.ZipFile(self.path(name), "w", zipfile.ZIP_DEFLATED) as archive:
            for member, data in members:
                archive.writestr(zipfile.ZipInfo(member), data, zipfile.ZIP_DEFLATED)
        return self.path(name)

    def run_main(self, *argv):
        """(what main() gave, what it printed, what it said was wrong)."""
        out, err = io.StringIO(), io.StringIO()
        with contextlib.redirect_stderr(err):
            code = scales_pack.main(list(argv), out)
        return code, out.getvalue(), err.getvalue()

    def limit(self, name, value):
        was = getattr(scales_pack, name)
        setattr(scales_pack, name, value)
        self.addCleanup(setattr, scales_pack, name, was)


class Numbers(unittest.TestCase):
    """What the script and pianotool both have to know."""

    def source(self, name):
        with open(os.path.join(FIRMWARE, "pianotool", "src", name), encoding="utf-8") as f:
            return f.read()

    def test_a_scale_file_is_as_long_as_pianotool_takes(self):
        found = re.search(r"pub const LONGEST: usize = 1 << (\d+);", self.source("scale.rs"))
        self.assertEqual(LONGEST, 1 << int(found.group(1)))

    def test_a_name_is_as_long_as_pianotool_keeps(self):
        found = re.search(r"const NAME_MOST: usize = (\d+);", self.source("library.rs"))
        self.assertEqual(scales_pack.NAME_MOST, int(found.group(1)))

    def test_the_first_line_is_the_one_pianotool_looks_for(self):
        found = re.search(r'const FIRST: &\[u8\] = b"([^"]*)";', self.source("library.rs"))
        self.assertEqual(FIRST, found.group(1).encode().decode("unicode_escape").encode())

    def test_no_more_files_than_pianotool_takes_of_a_directory(self):
        found = re.search(r"const FILES_MOST: usize = (\d+);", self.source("library.rs"))
        self.assertEqual(scales_pack.FILES_MOST, int(found.group(1)))

    def test_whose_they_are_is_as_long_as_pianotool_keeps(self):
        found = re.search(r"const CREDIT_MOST: usize = (\d+);", self.source("library.rs"))
        self.assertEqual(scales_pack.CREDIT_MOST, int(found.group(1)))


class Names(unittest.TestCase):
    def test_the_last_part_is_the_name(self):
        for member, name in (("a.scl", "a.scl"), ("scl/a.scl", "a.scl"), ("x/y/B.SCL", "B.SCL"),
                             ("x\\y\\c.scl", "c.scl"), ("/etc/d.scl", "d.scl"),
                             ("../../e.scl", "e.scl"), ("scl/two words.scl", "two words.scl"),
                             ("scl/\xe9t\xe9.scl", "\xe9t\xe9.scl"), ("scl/.scl", ".scl"),
                             ("scl/a\xa0b.scl", "a\xa0b.scl")):
            with self.subTest(member=member):
                self.assertEqual(kept_name(member), name)

    def test_what_is_no_scale_file_or_cannot_be_kept(self):
        for member in ("a.txt", "a.scl.txt", "scl", "a.scl/", "", "scl/ a.scl", "scl/a\n.scl",
                       "scl/a\x00.scl", "scl/a\x7f.scl", "scl/a\x85.scl", "scl/a\u2028.scl",
                       "scl/a\u2029.scl", "scl/a\t.scl", "scl/" + "a" * 97 + ".scl",
                       "scl/a\x1f.scl", "scl/a\x9f.scl",
                       # and one that cannot be written down in UTF-8
                       "scl/a" + chr(0xdc80) + ".scl"):
            with self.subTest(member=member):
                self.assertIsNone(kept_name(member))
        self.assertEqual(kept_name("scl/" + "a" * 96 + ".scl"), "a" * 96 + ".scl")

    def test_whose_the_scales_are_is_one_line(self):
        for given in (WHOSE, SCALA, "a", "a" * 200, "of/a\\place", "a\xa0b"):
            with self.subTest(given=given):
                self.assertEqual(kept_credit(given), given)
        # a command line's bytes, as Python hands them on
        self.assertEqual(kept_credit(os.fsdecode(WHOSE.encode("utf-8"))), WHOSE)
        for given in ("", " ", " a", "a ", "a\nb", "a\n", "a\x00", "a\x7f", "a\x85b", "a\tb",
                      "a\u2028b", "a\u2029b", "a" * 201, os.fsdecode(b"\xa9 in other letters"),
                      "a\x1fb", "a\x9fb"):
            with self.subTest(given=given):
                with self.assertRaises(scales_pack.Failure) as raised:
                    kept_credit(given)
                self.assertEqual(str(raised.exception), "whose the scales are is to be said in "
                                 "one line, of no more than 200 letters")


class Packs(unittest.TestCase):
    def test_a_pack_is_two_lines_and_then_name_length_and_bytes(self):
        self.assertEqual(pack({}, WHOSE), b"piano scales 2\n" + WHOSE_LINE)
        self.assertEqual(unpack(pack({}, WHOSE)), (WHOSE, []))
        files = {"b.scl": b"two\n", "a.scl": b"", "C.scl": b"\x00\xff\n\n"}
        self.assertEqual(pack(files, "theirs"),
                         b"piano scales 2\ntheirs\n"
                         b"a.scl\n0\n" b"b.scl\n4\ntwo\n" b"C.scl\n4\n\x00\xff\n\n")
        self.assertEqual(unpack(pack(files, "theirs")),
                         ("theirs", [("a.scl", b""), ("b.scl", b"two\n"),
                                     ("C.scl", b"\x00\xff\n\n")]))

    def test_the_files_are_in_the_order_of_their_names_whatever_the_case(self):
        names = ["b.scl", "B.scl", "a.scl", "C.scl", "10.scl", "9.scl", "_.scl", "\xe9.scl"]
        packed = unpack(pack({name: name.encode("utf-8") for name in names}, WHOSE))[1]
        self.assertEqual([name for name, _ in packed],
                         ["10.scl", "9.scl", "_.scl", "a.scl", "B.scl", "b.scl", "C.scl",
                          "\xe9.scl"])
        self.assertTrue(all(data == name.encode("utf-8") for name, data in packed))

    def test_unpack_refuses_what_is_no_pack(self):
        for data in (b"", b"piano scales 1\n", b"piano scales 1\nw\n", b"piano scales 2\n",
                     b"piano scales 2\nwhose", b"piano scales 2\nw\na.scl\n5\nfour",
                     b"piano scales 2\nw\na", b"piano scales 2\nw\na.scl\nmany\n"):
            with self.subTest(data=data):
                self.assertRaises(ValueError, unpack, data)


class Archives(Case):
    def test_the_scale_files_of_an_archive(self):
        path = self.zipped([("scl/b.scl", FIFTHS), ("scl/A.SCL", b"upper\n"),
                            ("scl/readme.txt", b"about\n"), ("scl/", b""), ("c.scl", b""),
                            ("deep\\down\\d.scl", b"\xff\x00")])
        self.assertEqual(scales_pack.scale_files(path),
                         ({"b.scl": FIFTHS, "A.SCL": b"upper\n", "c.scl": b"",
                           "d.scl": b"\xff\x00"}, 0))

    def test_of_two_files_of_one_name_the_first_is_taken(self):
        path = self.zipped([("one/a.scl", b"first"), ("two/a.scl", b"second"), ("a.scl", b"third"),
                            ("A.scl", b"another name")])
        self.assertEqual(scales_pack.scale_files(path),
                         ({"a.scl": b"first", "A.scl": b"another name"}, 2))

    def test_names_that_cannot_be_kept_are_left_out_and_counted(self):
        path = self.zipped([("scl/a\n.scl", FIFTHS), ("scl/" + "n" * 200 + ".scl", FIFTHS),
                            ("scl/ok.scl", FIFTHS), ("scl/ .scl", FIFTHS)])
        self.assertEqual(scales_pack.scale_files(path), ({"ok.scl": FIFTHS}, 3))

    def test_a_file_is_no_longer_than_a_scale_file_is(self):
        most = b"!" * LONGEST
        path = self.zipped([("most.scl", most), ("more.scl", most + b"!"), ("ok.scl", FIFTHS)])
        self.assertLess(os.path.getsize(path), 10000)   # it is small, as an archive
        self.assertEqual(scales_pack.scale_files(path), ({"most.scl": most, "ok.scl": FIFTHS}, 1))

    def test_a_file_that_is_longer_than_the_archive_says_is_not_taken(self):
        """The length an archive gives for a member is the archive's word.
        Python reads no more than that of it, and then the member's sum is
        wrong."""
        path = self.zipped([("big.scl", b"!" * (LONGEST * 4)), ("ok.scl", FIFTHS)])
        with open(path, "rb") as f:
            data = bytearray(f.read())
        at = data.index(b"PK\x01\x02")              # the first entry of the central directory
        self.assertEqual(struct.unpack_from("<I", data, at + 24)[0], LONGEST * 4)
        struct.pack_into("<I", data, at + 24, 100)
        with open(path, "wb") as f:
            f.write(data)
        with self.assertRaises(scales_pack.Failure) as raised:
            scales_pack.scale_files(path)
        self.assertIn("it cannot be read as a zip archive", str(raised.exception))

    def test_no_more_files_than_so_many(self):
        self.limit("FILES_MOST", 3)
        members = [("%d.scl" % i, FIFTHS) for i in range(3)]
        others = [("more%d.txt" % i, b"") for i in range(5)]
        path = self.zipped(members + others + [("again/0.scl", b"again")])
        self.assertEqual(scales_pack.scale_files(path), (dict(members), 1))
        path = self.zipped(members + [("3.scl", FIFTHS)])
        with self.assertRaises(scales_pack.Failure) as raised:
            scales_pack.scale_files(path)
        self.assertEqual(str(raised.exception),
                         "%s: it has more scale files than are taken (3)" % path)

    def test_no_more_bytes_than_so_many(self):
        self.limit("ALL_MOST", 100)
        path = self.zipped([("a.scl", b"!" * 60), ("b.scl", b"!" * 40)])
        self.assertEqual(scales_pack.scale_files(path)[1], 0)
        path = self.zipped([("a.scl", b"!" * 60), ("b.scl", b"!" * 41)])
        with self.assertRaises(scales_pack.Failure) as raised:
            scales_pack.scale_files(path)
        self.assertEqual(str(raised.exception),
                         "%s: its scale files are more than are taken (100 bytes)" % path)

    def test_an_archive_is_no_larger_than_so_much(self):
        path = self.zipped([("a.scl", FIFTHS)])
        self.limit("ZIP_MOST", os.path.getsize(path))
        self.assertEqual(scales_pack.scale_files(path), ({"a.scl": FIFTHS}, 0))
        self.limit("ZIP_MOST", os.path.getsize(path) - 1)
        with self.assertRaises(scales_pack.Failure) as raised:
            scales_pack.scale_files(path)
        self.assertEqual(str(raised.exception),
                         "%s: it is larger than an archive of scale files is" % path)

    def test_what_is_no_archive(self):
        with open(self.zipped([("a.scl", FIFTHS)]), "rb") as f:
            whole = f.read()
        for name, data in (("text.zip", b"this is no archive\n"), ("empty.zip", b""),
                           ("cut.zip", whole[:-10])):
            with self.subTest(name=name):
                with open(self.path(name), "wb") as f:
                    f.write(data)
                with self.assertRaises(scales_pack.Failure) as raised:
                    scales_pack.scale_files(self.path(name))
                self.assertTrue(str(raised.exception).startswith(
                    "%s: it cannot be read as a zip archive (" % self.path(name)))
        with self.assertRaises(scales_pack.Failure) as raised:
            scales_pack.scale_files(self.path("none.zip"))
        self.assertEqual(str(raised.exception),
                         "%s: No such file or directory" % self.path("none.zip"))

    def test_a_member_that_is_spoilt_spoils_the_archive(self):
        path = self.zipped([("a.scl", os.urandom(4000)), ("b.scl", FIFTHS)])
        with open(path, "rb") as f:
            data = bytearray(f.read())
        data[2000] ^= 0x55
        with open(path, "wb") as f:
            f.write(data)
        self.assertRaises(scales_pack.Failure, scales_pack.scale_files, path)

    def test_nothing_is_written_beside_the_archive(self):
        path = self.zipped([("../../evil.scl", FIFTHS), ("/tmp/evil2.scl", FIFTHS),
                            ("sub/dir/ok.scl", FIFTHS)])
        before = sorted(os.listdir(self.dir.name))
        self.assertEqual(sorted(scales_pack.scale_files(path)[0]),
                         ["evil.scl", "evil2.scl", "ok.scl"])
        self.assertEqual(sorted(os.listdir(self.dir.name)), before)


class Main(Case):
    def test_the_pack_of_an_archive(self):
        path = self.zipped([("scl/b.scl", FIFTHS), ("scl/a.scl", b"one\n"), ("scl/x.txt", b"")])
        out = self.path("scales.pack")
        self.assertEqual(self.run_main(out, path, WHOSE),
                         (0, "%s: 2 scale files of %s\n" % (out, path), ""))
        with open(out, "rb") as f:
            data = f.read()
        self.assertEqual(data, b"piano scales 2\n" + WHOSE_LINE
                         + b"a.scl\n4\none\nb.scl\n%d\n%s" % (len(FIFTHS), FIFTHS))
        self.assertEqual(unpack(data), (WHOSE, [("a.scl", b"one\n"), ("b.scl", FIFTHS)]))
        self.assertEqual(sorted(os.listdir(self.dir.name)), ["scales.pack", "scales.zip"])

    def test_it_says_how_many_were_left_out(self):
        path = self.zipped([("a.scl", FIFTHS), ("x/a.scl", FIFTHS), ("b\n.scl", FIFTHS)])
        said = self.run_main(self.path("out.pack"), path, WHOSE)
        self.assertEqual(said, (0, "%s: 1 scale files of %s (2 more were left out: a name that "
                                   "cannot be kept, or too long)\n" % (self.path("out.pack"), path),
                                ""))

    def test_whose_they_are_has_to_be_said(self):
        path = self.zipped([("a.scl", FIFTHS)])
        out = self.path("scales.pack")
        for whose in ("", "two\nlines", "a" * 201):
            with self.subTest(whose=whose):
                self.assertEqual(self.run_main(out, path, whose),
                                 (1, "", "error: whose the scales are is to be said in one line, "
                                         "of no more than 200 letters\n"))
        self.assertEqual(os.listdir(self.dir.name), ["scales.zip"])

    def test_a_pack_that_is_the_same_already_is_left_alone(self):
        path = self.zipped([("a.scl", FIFTHS)])
        out = self.path("scales.pack")
        self.assertEqual(self.run_main(out, path, WHOSE)[0], 0)
        os.utime(out, ns=(10 ** 18, 10 ** 18))
        was = os.stat(out)
        self.assertEqual(self.run_main(out, path, WHOSE)[0], 0)
        self.assertEqual((os.stat(out).st_mtime_ns, os.stat(out).st_ino),
                         (was.st_mtime_ns, was.st_ino))
        # another archive, or other words for whose it is: the pack is another one
        more = self.zipped([("a.scl", FIFTHS + b"!")], "more.zip")
        for whose in (WHOSE, "theirs"):
            self.assertEqual(self.run_main(out, more, whose)[0], 0)
            self.assertNotEqual(os.stat(out).st_mtime_ns, was.st_mtime_ns)
            os.utime(out, ns=(10 ** 18, 10 ** 18))
        packed = pack({"a.scl": FIFTHS + b"!"}, "theirs")
        with open(out, "rb") as f:
            self.assertEqual(f.read(), packed)
        # and one that begins as this pack does and goes on is not it
        with open(out, "ab") as f:
            f.write(b"b.scl\n0\n")
        os.utime(out, ns=(10 ** 18, 10 ** 18))
        self.assertEqual(self.run_main(out, more, "theirs")[0], 0)
        with open(out, "rb") as f:
            self.assertEqual(f.read(), packed)

    def test_a_look_writes_nothing(self):
        path = self.zipped([("a.scl", FIFTHS)])
        self.assertEqual(self.run_main("-", path), (0, "1 scale files of %s\n" % path, ""))
        self.assertEqual(os.listdir(self.dir.name), ["scales.zip"])

    def test_what_is_wrong_with_an_archive_is_said_and_no_pack_is_made(self):
        out = self.path("scales.pack")
        with open(self.path("no.zip"), "wb") as f:
            f.write(b"no archive")
        code, said, wrong = self.run_main(out, self.path("no.zip"), WHOSE)
        self.assertEqual((code, said), (1, ""))
        self.assertTrue(wrong.startswith("error: %s: it cannot be read as a zip archive ("
                                         % self.path("no.zip")), wrong)
        path = self.zipped([("readme.txt", b"about"), ("long.scl", b"!" * (LONGEST + 1))])
        self.assertEqual(self.run_main(out, path, WHOSE),
                         (1, "", "error: %s: there is no scale file (.scl) in it\n" % path))
        self.assertEqual(self.run_main("-", path)[0], 1)
        self.assertFalse(os.path.exists(out))
        self.assertFalse(os.path.exists(out + ".new"))

    def test_a_pack_that_cannot_be_written(self):
        path = self.zipped([("a.scl", FIFTHS)])
        out = self.path("no/such/scales.pack")
        self.assertEqual(self.run_main(out, path, WHOSE),
                         (1, "", "error: %s: No such file or directory\n" % out))

    def test_what_it_is_run_with(self):
        path = self.zipped([("a.scl", FIFTHS)])
        for argv in ([], ["a"], ["a", path], ["a", path, WHOSE, "d"], ["--help"],
                     ["--help", path, WHOSE], ["-"], ["-", path, WHOSE]):
            with self.subTest(argv=argv):
                code, said, wrong = self.run_main(*argv)
                self.assertEqual((code, said), (2, ""))
                self.assertIn("python3 tools/scales_pack.py OUT ZIP CREDIT", wrong)
        self.assertEqual(os.listdir(self.dir.name), ["scales.zip"])


class Inside(unittest.TestCase):
    """pianotool/scales.pack: the scales that every pianotool is built with."""

    def test_it_is_a_pack_as_the_script_writes_one_and_says_whose_it_is(self):
        with open(os.path.join(FIRMWARE, "pianotool", "scales.pack"), "rb") as f:
            data = f.read()
        credit, files = unpack(data)
        self.assertEqual(credit, SCALA)
        self.assertGreater(len(files), 5000)
        self.assertTrue(all(kept_name(name) == name and len(one) <= LONGEST
                            for name, one in files))
        # nothing is in it twice, and no line of it was changed on the way here
        self.assertEqual(pack(dict(files), kept_credit(credit)), data)

    def test_the_makefile_says_the_same_of_whose_it_is(self):
        with open(os.path.join(FIRMWARE, "Makefile"), encoding="utf-8") as f:
            found = re.search(r"^SCALES_CREDIT := (.*)$", f.read(), re.M)
        self.assertEqual(found.group(1), SCALA)


if __name__ == "__main__":
    unittest.main()
