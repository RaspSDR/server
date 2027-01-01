#!/usr/bin/env python3
"""Write packages the way apk-tools reads them, not the way tar does.

Every rule checked here was measured on the receiver while web888-server was
first packaged: an archive made of valid tars and valid gzip still failed
'apk add' with 'BAD archive'.  The build host has no apk, so the only way these
are caught before a boot is to read the package back the way apk-tools does
(packaging/mkapk.py --check) and to check that it still refuses the shapes the
receiver refuses.
"""

import gzip
import hashlib
import io
import os
import subprocess
import sys
import tarfile
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
MKAPK = os.path.join(os.path.dirname(HERE), "packaging", "mkapk.py")
ZERO = b"\0" * 512

SCRIPT = b"#!/bin/sh\necho one\n"
TOOL = b"tool\n"


def description(size):
    return ("pkgname = web888-format-test\npkgver = 1.0-r0\narch = armv7\n"
            "origin = web888-format-test\npkgdesc = package format check\n"
            "size = %d\n" % size)


def stage(root):
    os.makedirs(os.path.join(root, "etc", "init.d"))
    os.makedirs(os.path.join(root, "usr", "bin"))
    with open(os.path.join(root, "etc", "init.d", "one"), "wb") as f:
        f.write(SCRIPT)
    os.chmod(os.path.join(root, "etc", "init.d", "one"), 0o755)
    with open(os.path.join(root, "usr", "bin", "tool"), "wb") as f:
        f.write(TOOL)
    os.chmod(os.path.join(root, "usr", "bin", "tool"), 0o755)


def run(args, check=False):
    result = subprocess.run(args, capture_output=True, text=True)
    if check and result.returncode != 0:
        raise AssertionError("%s failed: %s" % (args[0], result.stdout + result.stderr))
    return result


def mkcheck(path, *extra):
    return run([sys.executable, MKAPK, "--check", path] + list(extra))


def expect_rejected(path, must_say, why):
    result = mkcheck(path)
    if result.returncode == 0:
        raise AssertionError("%s was accepted: %s" % (why, result.stdout))
    message = result.stdout + result.stderr
    if must_say not in message:
        raise AssertionError("%s was rejected, but not for the reason that matters.\n"
                             "expected %r in:\n%s" % (why, must_say, message))
    return message


def tar_bytes(entries, terminator_records):
    """ustar bytes as tarfile writes them, with a chosen end-of-archive."""
    buf = io.BytesIO()
    with tarfile.open(fileobj=buf, mode="w", format=tarfile.USTAR_FORMAT) as tar:
        for name, data, mode in entries:
            info = tarfile.TarInfo(name)
            info.size = len(data)
            info.mode = mode
            info.uid = info.gid = 0
            info.uname, info.gname = "root", "root"
            info.mtime = 0
            info.type = tarfile.REGTYPE
            tar.addfile(info, io.BytesIO(data))
    # tarfile always ends its archive with two zero records; the point of this
    # helper is to choose how the section ends, so take them back out first
    out = buf.getvalue()
    while out.endswith(ZERO):
        out = out[:-512]
    return out + ZERO * terminator_records


def gz(data):
    return gzip.compress(data, mtime=0)


def main():
    with tempfile.TemporaryDirectory() as tmp:
        tree = os.path.join(tmp, "stage")
        stage(tree)
        pkginfo = os.path.join(tmp, "pkginfo")
        with open(pkginfo, "w") as f:
            f.write(description(len(SCRIPT) + len(TOOL) + 3 * 4096))

        # 1. what build-apk.sh builds satisfies every rule apk-tools applies
        apk = os.path.join(tmp, "good.apk")
        run([sys.executable, MKAPK, "--stage", tree, "--out", apk, "--pkginfo", pkginfo],
            check=True)
        result = mkcheck(apk)
        if result.returncode != 0:
            raise AssertionError("the packager's own output was rejected: %s"
                                 % (result.stdout + result.stderr))

        # 2. ... and so does it with a signature, against the key it ships with
        key = os.path.join(tmp, "test.rsa")
        run(["openssl", "genrsa", "-out", key, "2048"], check=True)
        pubkey = os.path.join(tmp, "test.rsa.pub")
        run(["openssl", "rsa", "-in", key, "-pubout", "-out", pubkey], check=True)
        signed = os.path.join(tmp, "signed.apk")
        run([sys.executable, MKAPK, "--stage", tree, "--out", signed, "--pkginfo", pkginfo,
             "--sign", key, "--signame", "test.rsa.pub"], check=True)
        result = mkcheck(signed, "--pubkey", pubkey)
        if result.returncode != 0:
            raise AssertionError("the RSA256 signature does not verify: %s"
                                 % (result.stdout + result.stderr))

        # 3. 'tar czf' for each section is the shape that looked right and gave
        # BAD archive on the receiver: every section ends its tar with two zero
        # records, and apk reads the sections as one tar stream
        payload_tar = tar_bytes([("etc/", b"", 0o755), ("etc/init.d/one", SCRIPT, 0o755),
                                 ("usr/bin/tool", TOOL, 0o755)], terminator_records=2)
        payload_gz = gz(payload_tar)
        control_tar = tar_bytes([(".PKGINFO",
                                  (description(len(SCRIPT) + len(TOOL)) +
                                   "datahash = %s\n" % hashlib.sha256(payload_gz).hexdigest()
                                   ).encode(), 0o644)], terminator_records=2)
        # both sections individually valid: this is the archive that 'tar czf'
        # and 'gzip' produce and apk refuses
        padded = os.path.join(tmp, "padded.apk")
        with open(padded, "wb") as out:
            out.write(gz(control_tar))
            out.write(payload_gz)
        expect_rejected(padded, "zero record", "sections padded as tars of their own")

        # 4. a payload that no longer matches the checksum in the description:
        # that is what a package file cut short, edited or corrupted on the card
        # looks like, and the receiver has to refuse it instead of booting half a
        # receiver
        other = tar_bytes([("etc/init.d/one", SCRIPT.replace(b"one", b"two"), 0o755)],
                          terminator_records=2)
        describes_something_else = tar_bytes([
            (".PKGINFO", (description(len(SCRIPT) + len(TOOL)) +
                          "datahash = %s\n"
                          % hashlib.sha256(gz(other)).hexdigest()).encode(), 0o644)],
            terminator_records=0)
        mismatched = os.path.join(tmp, "mismatched.apk")
        with open(mismatched, "wb") as out:
            out.write(gz(describes_something_else))
            out.write(gz(tar_bytes([("etc/init.d/one", SCRIPT, 0o755)],
                                   terminator_records=2)))
        expect_rejected(mismatched, "datahash", "a payload that is not the one described")

        # 5. a payload whose files carry no APK-TOOLS.checksum.SHA1: the receiver
        # installs it, marks the installation broken and 'apk audit' can never
        # tell whether a file on the box is the one that was shipped
        correct_payload = tar_bytes([("etc/", b"", 0o755), ("etc/init.d/one", SCRIPT, 0o755),
                                     ("usr/bin/tool", TOOL, 0o755)], terminator_records=2)
        plain_control = tar_bytes([(".PKGINFO",
                                    (description(len(SCRIPT) + len(TOOL)) +
                                     "datahash = %s\n"
                                     % hashlib.sha256(gz(correct_payload)).hexdigest()).encode(),
                                    0o644)], terminator_records=0)
        unchecksummed = os.path.join(tmp, "unchecksummed.apk")
        with open(unchecksummed, "wb") as out:
            out.write(gz(plain_control))
            out.write(gz(correct_payload))
        expect_rejected(unchecksummed, "APK-TOOLS.checksum",
                        "files with no embedded checksum")

    print("package_format: sections, terminators, datahash, signature and file "
          "checksums all pinned")
    return 0


if __name__ == "__main__":
    sys.exit(main())
