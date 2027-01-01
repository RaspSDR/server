#!/usr/bin/env python3
"""Write an apk v2 archive the way apk-tools reads one.

    mkapk.py --stage <dir> --out <apk> --pkginfo <file> [--sign <key.pem>]
             [--signame <keyfile in /etc/apk/keys>]

packaging/build-apk.sh stages the receiver's files and writes the package
description; this writes the archive bytes.  It does that itself rather than
piping tar and gzip because the layout apk-tools accepts is not what GNU tar
produces, and the difference is invisible to tar:

  * An archive is a sequence of independent gzip members: the signature
    section, the control section (.PKGINFO) and the payload section.
  * apk does not read those sections separately.  It inflates them onto one
    continuous tar stream, so a tar terminator (two zero records) between two
    sections is read as the end of the archive and the next section's first
    header is read as a leftover record: 'apk add' then fails with
    BAD archive (-EBADMSG) even though every section is a valid tar on its own.
    The signature and control sections therefore carry no terminator; the
    payload keeps the usual two zero records, which is where the archive really
    ends.
  * The signature is an RSA signature of the sha256 of the *compressed* control
    member, and datahash is the sha256 of the *compressed* payload member
    (apk-tools 2.14.15 io_gunzip.c feeds the multipart callback spans of
    zs.next_in, the input buffer).  Both are therefore computed over the gzip
    bytes, not over the tars, and both have to be written into the control
    section that is compressed before being signed.  Signing the tar would
    produce a package whose only error message is BAD signature.

Everything that goes into a tar header is fixed here (uid, gid, mtime, order),
so the same stage directory produces the same bytes and the update path can
pin a checksum.
"""

import argparse
import gzip
import hashlib
import io
import os
import subprocess
import sys
import tempfile
import zlib
import os
import subprocess
import sys

ZERO = b"\0" * 512

# The digest names apk-tools matches in a .SIGN.<name>.<keyfile> member
# (apk-tools 2.14.15 package.c signature_type[]).  Only RSA256 is written here.
SIGNATURE_ALGORITHMS = ("RSA512", "RSA256", "RSA", "DSA")


class ApkError(Exception):
    """A package that apk-tools would refuse, with the reason in the message."""


def pax_record(key, value, name):
    """One pax extended header applying to the record that follows it.

    apk-tools reads APK-TOOLS.checksum.* here (io_archive.c
    handle_extended_header) and stores it as the installed file's checksum.  A
    package without it installs, but apk labels the installation broken_files
    and warns that the support will be dropped in apk-tools 3, and 'apk audit'
    can then never tell whether a file on the receiver is the one shipped.
    """
    record = "%s=%s\n" % (key, value)
    length = len(record) + len(str(len(record) + len(" "))) + 1
    while len("%d %s" % (length, record)) != length:
        length += 1
    # The header size is the pax text itself, not the 512-byte block it is
    # padded to: apk reads exactly that many bytes as the extended header, and
    # counts the padding as a malformed second record.
    payload = ("%d %s" % (length, record)).encode()
    return tar_record("./PaxHeaders/" + name.rsplit("/", 1)[-1], len(payload),
                      0o644, "x"), payload


def tar_record(name, size, mode, typeflag, mtime=0):
    """One POSIX ustar header block."""
    name = name.encode()
    if len(name) > 100:
        raise SystemExit("error: apk's tar reader has no place in a header for a "
                         "name longer than 100 bytes: %s" % name.decode())
    fields = [
        name.ljust(100, b"\0"),
        b"%07o\0" % (mode & 0o7777),
        b"%07o\0" % 0,                      # uid
        b"%07o\0" % 0,                      # gid
        b"%011o\0" % size,
        b"%011o\0" % mtime,
        b" " * 8,                           # checksum, filled below
        bytes([ord(typeflag)]).ljust(1, b"\0"),
        b"\0" * 100,                        # link name
        b"ustar\0",
        b"00",
        b"root".ljust(32, b"\0"),
        b"root".ljust(32, b"\0"),
        b"\0" * 8,
        b"\0" * 8,
        b"\0" * 155,                       # prefix (names here are under 100 bytes)
        b"\0" * 12,
    ]
    header = b"".join(fields)
    assert len(header) == 512, len(header)
    checksum = sum(header)
    header = header[:148] + b"%06o\0 " % checksum + header[156:]
    return header


def pad(data):
    return data + b"\0" * ((-len(data)) % 512)


def tar_bytes(entries, terminator, checksums=False):
    """entries: (name, mode, typeflag, payload bytes)"""
    out = bytearray()
    for name, mode, typeflag, payload in entries:
        if checksums and typeflag == "0":
            header, pax = pax_record("APK-TOOLS.checksum.SHA1",
                                     hashlib.sha1(payload).hexdigest(), name)
            out += header + pad(pax)
        out += tar_record(name, len(payload), mode, typeflag)
        out += pad(payload)
    if terminator:
        out += ZERO * terminator
    return bytes(out)


def gzip_member(data):
    import io
    buf = io.BytesIO()
    with gzip.GzipFile(fileobj=buf, mode="wb", compresslevel=9, mtime=0) as f:
        f.write(data)
    return buf.getvalue()


def walk_stage(stage):
    """The payload: every directory and file under stage, in a fixed order."""
    entries = []
    dirs, files = [], []
    for root, dirnames, filenames in os.walk(stage):
        rel = os.path.relpath(root, stage)
        if rel != ".":
            dirs.append(rel)
        for name in filenames:
            files.append(os.path.normpath(os.path.join(rel, name)))
    for path in sorted(set(dirs)):
        mode = os.stat(os.path.join(stage, path)).st_mode & 0o7777
        entries.append((path + "/", mode, "5", b""))
    for path in sorted(set(files)):
        full = os.path.join(stage, path)
        if not os.path.isfile(full) or os.path.islink(full):
            raise SystemExit("error: staged '%s' is not a regular file" % path)
        mode = os.stat(full).st_mode & 0o7777
        with open(full, "rb") as f:
            entries.append((path, mode, "0", f.read()))
    return entries



def gzip_members(data):
    """The compressed members of an apk, in file order."""
    members, pos = [], 0
    while pos < len(data):
        if data[pos:pos + 2] != b"\x1f\x8b":
            raise ApkError("byte %d is not the start of a gzip member: apk reads an "
                           "archive as a sequence of gzip members" % pos)
        decompressor = zlib.decompressobj(16 + zlib.MAX_WBITS)
        inflated, at = b"", pos
        while at < len(data):
            block = data[at:at + 65536]
            inflated += decompressor.decompress(block)
            at += len(block)
            if decompressor.eof:
                # everything the inflate did not consume belongs to the next member
                members.append((data[pos:at - len(decompressor.unused_data)], inflated))
                pos = at - len(decompressor.unused_data)
                break
        else:
            raise ApkError("the gzip member at byte %d is truncated" % pos)
    return members


def tar_records(data):
    """(name, typeflag, payload) of every tar record, plus how many zero records
    the stream ended with."""
    records, pos, zero_run = [], 0, 0
    while pos + 512 <= len(data):
        header = data[pos:pos + 512]
        pos += 512
        if header == ZERO:
            zero_run += 1
            continue
        if header[257:262] != b"ustar":
            raise ApkError("the tar record at byte %d has no ustar magic" % (pos - 512))
        if zero_run:
            raise ApkError(
                "a tar record follows %d zero record(s): apk ends the archive at the "
                "second one and reports what follows as a leftover record, which is the "
                "BAD archive 'apk add' says about a package whose sections are each "
                "padded like a tarball of their own" % zero_run)
        size = int(header[124:136].rstrip(b"\0 ") or b"0", 8)
        name = header[0:100].split(b"\0")[0].decode()
        records.append((name, chr(header[156]), data[pos:pos + size]))
        pos += (size + 511) & -512
    return records, zero_run


def check(path, pubkey=None):
    """Re-read a written package the way apk-tools does, and say what is wrong."""
    with open(path, "rb") as f:
        data = f.read()
    members = gzip_members(data)
    if len(members) not in (2, 3):
        raise ApkError("%d gzip members; expected a payload, a control section and "
                       "optionally a signature section" % len(members))

    signature = control = payload = None
    if len(members) == 3:
        (compressed, inflated) = members[0]
        records, _ = tar_records(inflated)
        if len(records) != 1 or not records[0][0].startswith(".SIGN."):
            raise ApkError("the first section is %r; apk only looks for a signature in a "
                           ".SIGN.<algorithm>.<keyfile> member of the first section"
                           % (records[0][0] if records else "nothing"))
        signature = (compressed, records[0])
        members = members[1:]

    (control_compressed, control_inflated) = members[0]
    (payload_compressed, payload_inflated) = members[1]
    control_records, control_zeros = tar_records(control_inflated)
    payload_records, payload_zeros = tar_records(payload_inflated)
    first = next((record for record in control_records if record[1] not in "xg"), None)
    if not first or first[0] != ".PKGINFO":
        raise ApkError("the control section's first member is %r; apk requires .PKGINFO "
                       "before anything else (a pax header for it is allowed)"
                       % (first[0] if first else "nothing"))
    if control_zeros:
        raise ApkError("the control section ends with %d zero record(s): apk would read "
                       "the payload that follows as a leftover record" % control_zeros)
    if payload_zeros < 2:
        raise ApkError("the payload ends with %d zero record(s); an archive has to end "
                       "with two" % payload_zeros)

    description = first[2].decode()
    datahash = None
    size = None
    for line in description.splitlines():
        key, _, value = line.partition(" = ")
        if key == "datahash":
            datahash = value
        elif key == "size":
            size = int(value)
    if datahash is None:
        raise ApkError(".PKGINFO has no datahash: apk would warn that the support for "
                       "packages without one is going away")
    if datahash != hashlib.sha256(payload_compressed).hexdigest():
        raise ApkError("datahash is not the sha256 of the compressed payload member")
    # 'size' is what apk reports as the disk the installation takes, so real
    # packages count the directory inodes as well; it has no lower bound beyond
    # the file content itself.
    installed = sum(len(record[2]) for record in payload_records if record[1] == "0")
    if size is None or size < installed:
        raise ApkError("size = %s but the payload holds %d bytes of file content"
                       % (size, installed))
    unchecksummed, pending = [], None
    for name, typeflag, value in payload_records:
        if typeflag == "x" and b"APK-TOOLS.checksum.SHA1" in value:
            pending = name
        elif typeflag == "0":
            if pending is None:
                unchecksummed.append(name)
            pending = None
    if unchecksummed:
        raise ApkError("no APK-TOOLS.checksum.SHA1 for %s: apk marks the installation "
                       "broken and 'apk audit' cannot check it"
                       % ", ".join(unchecksummed))

    if signature is not None:
        compressed, (name, _, value) = signature
        algorithm = next((a for a in SIGNATURE_ALGORITHMS
                         if name.startswith(".SIGN." + a + ".")), None)
        if algorithm is None or name[len(".SIGN." + algorithm):].count(".") < 1:
            raise ApkError("signature member %r is not .SIGN.<algorithm>.<keyfile> with "
                           "one of %s" % (name, "/".join(SIGNATURE_ALGORITHMS)))
        if pubkey and algorithm != "RSA256":
            raise ApkError("--check --pubkey verifies an RSA256 signature; %s uses %s"
                           % (path, algorithm))
        if pubkey:
            with tempfile.TemporaryDirectory() as tmp:
                control_file = os.path.join(tmp, "control")
                signature_file = os.path.join(tmp, "signature")
                with open(control_file, "wb") as f:
                    f.write(control_compressed)
                with open(signature_file, "wb") as f:
                    f.write(value)
                verified = subprocess.run(
                    ["openssl", "dgst", "-sha256", "-verify", pubkey,
                     "-signature", signature_file, control_file],
                    capture_output=True)
                if b"Verified OK" not in verified.stdout:
                    raise ApkError("%s does not verify the control section: %s"
                                   % (pubkey, (verified.stdout or verified.stderr)
                                      .strip().decode()))

    names = [record[0] for record in payload_records if record[1] in "015"]
    return {"payload": len(payload_compressed), "control": len(control_compressed),
            "signature": signature is not None, "names": names}


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--check", help="only read an existing package and report what apk would think of it")
    ap.add_argument("--pubkey", help="public key to verify the signature of a checked package with")
    ap.add_argument("--stage", help="directory holding the payload tree")
    ap.add_argument("--out", help="archive to write")
    ap.add_argument("--pkginfo", help="package description, without datahash")
    ap.add_argument("--sign", help="RSA private key to sign the control section with")
    ap.add_argument("--signame", help="name of the matching key file in /etc/apk/keys")
    args = ap.parse_args()

    if args.check:
        if args.stage or args.out or args.pkginfo:
            raise SystemExit("error: --check reads an existing package; it takes no "
                             "--stage/--out/--pkginfo")
        try:
            result = check(args.check, args.pubkey)
        except ApkError as e:
            print("%s: %s" % (args.check, e), file=sys.stderr)
            return 1
        print("%s: %d byte payload, %d byte control, %s, %d staged entries"
              % (args.check, result["payload"], result["control"],
                 ("signed" if result["signature"] else "unsigned"),
                 len(result["names"])))
        return 0

    if not (args.stage and args.out and args.pkginfo):
        raise SystemExit("error: --stage, --out and --pkginfo are all required")
    if not os.path.isdir(args.stage):
        raise SystemExit("error: no stage directory '%s'" % args.stage)
    with open(args.pkginfo, "rb") as f:
        description = f.read()
    if b"datahash" in description:
        raise SystemExit("error: %s must not carry a datahash line; it is computed here"
                         % args.pkginfo)

    payload = gzip_member(tar_bytes(walk_stage(args.stage), terminator=2, checksums=True))

    # .PKGINFO is the first member of the control section, and the datahash
    # inside it is the checksum of the compressed payload written above.
    control_entry = (b".PKGINFO", description + b"datahash = %s\n" % hashlib.sha256(payload).hexdigest().encode())
    control = gzip_member(tar_bytes(
        [(control_entry[0].decode(), 0o644, "0", control_entry[1])], terminator=0))

    parts = []
    if args.sign:
        if not args.signame:
            raise SystemExit("error: --sign needs --signame, the key file name the "
                             "receiver must have in /etc/apk/keys")
        signature = subprocess.run(
            ["openssl", "dgst", "-sha256", "-sign", args.sign],
            input=control, check=True, capture_output=True).stdout
        # .SIGN.RSA256.<keyfile>: apk-tools matches the algorithm name and then
        # opens the rest of the member name under /etc/apk/keys to check it.
        parts.append(gzip_member(tar_bytes(
            [(".SIGN.RSA256." + args.signame, 0o644, "0", signature)], terminator=0)))

    # signature, control, payload: the order apk's multipart reader expects, with
    # the payload last because that is the part the tar reader ends on.
    parts += [control, payload]

    with open(args.out, "wb") as f:
        for part in parts:
            f.write(part)

    print("%s: %d byte payload, %d byte control, %d byte signature section"
          % (os.path.basename(args.out), len(payload), len(control),
             sum(len(p) for p in parts) - len(control) - len(payload)))
    return 0


if __name__ == "__main__":
    sys.exit(main())
