#!/usr/bin/env python3
"""Sign the native game modules in a mod's client pk3 for iortcwOSP.

The iortcwOSP client loads a cgame or ui library from a pk3 only when the
library is one of a few known releases' own, by its SHA-512 (files.c
iortcwosp_known_modules), or when the pk3 holds a valid signature for it,
made with the key whose public half the engine has built in (files.c
iortcwosp_module_keys). This script makes the key and the signatures.

    iortcwosp-sign.py keygen KEYFILE          make a new key (KEYFILE must not exist;
                                              it is written readable by you only)
    iortcwosp-sign.py pubkey KEYFILE          print the public key, as hex and as the
                                              C initializer for files.c
    iortcwosp-sign.py sign KEYFILE IN.pk3 OUT.pk3
                                              copy IN.pk3 to OUT.pk3 with iortcwosp.sig
                                              added (or replaced): a signature for
                                              every .so and .dll at the top level
    iortcwosp-sign.py verify KEY IN.pk3       check IN.pk3's signatures; KEY is the
                                              public key in hex or a KEYFILE. Exit
                                              status 0 only when every module is signed
                                              and every signature is right
    iortcwosp-sign.py selftest                check this script's Ed25519 against the
                                              RFC 8032 test vectors

Keep KEYFILE secret and backed up, outside any repository or game folder:
anyone who has it can sign code that iortcwOSP clients will run, and without it
no new module can be signed until the engine is built with another key.

What is signed (Ed25519, RFC 8032), for each module NAME with contents DATA:
    b"iortcwOSP module 1\\0" + NAME + b"\\0" + DATA
and iortcwosp.sig, a text file at the pk3's top level, holds
    iortcwOSP signatures 1
    NAME HEX-SIGNATURE
    ...
It needs Python 3.6 or later and nothing else (Ed25519 is written out below,
from RFC 8032 section 5.1; it is slow but only runs on a few files).
"""
import hashlib
import os
import sys
import zipfile

SIG_FILE = 'iortcwosp.sig'
SIG_HEADER = 'iortcwOSP signatures 1'
KEY_HEADER = 'iortcwOSP signing key 1'
MESSAGE_PREFIX = b'iortcwOSP module 1\0'
# the most the engine reads (files.c IORTCWOSP_SIG_MAX_FILE, IORTCWOSP_MAX_MODULE)
SIG_MAX_FILE = 64 * 1024
SIG_MAX_MODULE = 16 * 1024 * 1024

# ---------------------------------------------------------------- Ed25519
p = 2 ** 255 - 19
L = 2 ** 252 + 27742317777372353535851937790883648493
d = (-121665 * pow(121666, p - 2, p)) % p
SQRT_M1 = pow(2, (p - 1) // 4, p)


def _sha512(b):
    return hashlib.sha512(b).digest()


def _add(P, Q):
    X1, Y1, Z1, T1 = P
    X2, Y2, Z2, T2 = Q
    A = (Y1 - X1) * (Y2 - X2) % p
    B = (Y1 + X1) * (Y2 + X2) % p
    C = 2 * T1 * T2 * d % p
    D = 2 * Z1 * Z2 % p
    E, F, G, H = B - A, D - C, D + C, B + A
    return (E * F % p, G * H % p, F * G % p, E * H % p)


def _mul(s, P):
    Q = (0, 1, 1, 0)
    while s > 0:
        if s & 1:
            Q = _add(Q, P)
        P = _add(P, P)
        s >>= 1
    return Q


def _equal(P, Q):
    return ((P[0] * Q[2] - Q[0] * P[2]) % p == 0
            and (P[1] * Q[2] - Q[1] * P[2]) % p == 0)


def _recover_x(y, sign):
    if y >= p:
        return None
    x2 = (y * y - 1) * pow(d * y * y + 1, p - 2, p)
    if x2 == 0:
        return None if sign else 0
    x = pow(x2, (p + 3) // 8, p)
    if (x * x - x2) % p != 0:
        x = x * SQRT_M1 % p
    if (x * x - x2) % p != 0:
        return None
    if (x & 1) != sign:
        x = p - x
    return x


_gy = 4 * pow(5, p - 2, p) % p
_gx = _recover_x(_gy, 0)
_G = (_gx, _gy, 1, _gx * _gy % p)


def _compress(P):
    zinv = pow(P[2], p - 2, p)
    x, y = P[0] * zinv % p, P[1] * zinv % p
    return int.to_bytes(y | ((x & 1) << 255), 32, 'little')


def _decompress(s):
    if len(s) != 32:
        return None
    y = int.from_bytes(s, 'little')
    sign = y >> 255
    y &= (1 << 255) - 1
    x = _recover_x(y, sign)
    if x is None:
        return None
    return (x, y, 1, x * y % p)


def _expand(secret):
    if len(secret) != 32:
        raise ValueError('a secret key has 32 bytes')
    h = _sha512(secret)
    a = int.from_bytes(h[:32], 'little')
    a &= (1 << 254) - 8
    a |= 1 << 254
    return a, h[32:]


def public_key(secret):
    a, _ = _expand(secret)
    return _compress(_mul(a, _G))


def sign(secret, msg):
    a, prefix = _expand(secret)
    A = _compress(_mul(a, _G))
    r = int.from_bytes(_sha512(prefix + msg), 'little') % L
    R = _compress(_mul(r, _G))
    h = int.from_bytes(_sha512(R + A + msg), 'little') % L
    return R + int.to_bytes((r + h * a) % L, 32, 'little')


def verify(public, msg, signature):
    if len(public) != 32 or len(signature) != 64:
        return False
    A = _decompress(public)
    R = _decompress(signature[:32])
    if A is None or R is None:
        return False
    s = int.from_bytes(signature[32:], 'little')
    if s >= L:
        return False
    h = int.from_bytes(_sha512(signature[:32] + public + msg), 'little') % L
    return _equal(_mul(s, _G), _add(R, _mul(h, A)))


# ---------------------------------------------------------------- files
def die(msg):
    sys.stderr.write('iortcwosp-sign: %s\n' % msg)
    sys.exit(1)


def read_key(path):
    try:
        with open(path) as f:
            lines = [l.strip() for l in f.read().splitlines() if l.strip()]
    except OSError as e:
        die('%s: %s' % (path, e.strerror))
    secret = b''
    if len(lines) == 2 and lines[0] == KEY_HEADER:
        try:
            secret = bytes.fromhex(lines[1])
        except ValueError:
            pass
    if len(secret) != 32:
        die('%s is not an iortcwOSP signing key' % path)
    return secret


def module_names(z, src):
    names = sorted(i.filename for i in z.infolist()
                   if '/' not in i.filename and i.filename.lower().endswith(('.so', '.dll')))
    # the engine finds a file in a pk3 by its name in any case, and takes the
    # last entry of that name: two such entries can't both be what it loads
    seen = set()
    for name in names + [i.filename for i in z.infolist() if i.filename.lower() == SIG_FILE]:
        if name.lower() in seen:
            die('%s holds %s more than once (names are compared in any case)' % (src, name))
        seen.add(name.lower())
    return names


def sig_header_ok(text):
    """Whether iortcwosp.sig's TEXT (bytes) starts as the engine wants."""
    header = SIG_HEADER.encode('ascii')
    return text.startswith(header) and text[len(header):len(header) + 1] in (b'\n', b'\r')


def find_signature(text, name):
    """The signature the engine takes for module NAME from iortcwosp.sig's
    TEXT (bytes), and the name (bytes) it is signed under, as files.c
    FS_CL_FindModuleSignature reads them; None when it finds none."""
    text = text.split(b'\0', 1)[0]
    if not sig_header_ok(text):
        return None
    name = name.encode('utf-8').lower()
    hexdigits = b'0123456789abcdefABCDEF'
    for line in text.split(b'\n')[1:]:
        line = line.lstrip(b' \t')
        end = 0
        while end < len(line) and line[end:end + 1] not in b' \t\r':
            end += 1
        word = line[:end]
        # (bytes.lower() is ASCII only, as the engine's Q_stricmp)
        if not word or len(word) >= 64 or word.lower() != name:
            continue
        rest = line[end:].lstrip(b' \t')
        sig = rest[:128]
        if len(sig) < 128 or any(c not in hexdigits for c in sig) \
                or rest[128:129] not in (b'', b' ', b'\t', b'\r'):
            continue
        return word, bytes.fromhex(sig.decode('ascii'))
    return None


def message(name, data):
    if isinstance(name, str):
        name = name.encode('utf-8')
    return MESSAGE_PREFIX + name + b'\0' + data


def c_initializer(pk):
    return '{ ' + ', '.join('0x%02x' % b for b in pk) + ' }'


def cmd_keygen(path):
    secret = os.urandom(32)
    try:
        fd = os.open(path, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600)
    except OSError as e:
        die('%s: %s' % (path, e.strerror))
    with os.fdopen(fd, 'w') as f:
        f.write('%s\n%s\n' % (KEY_HEADER, secret.hex()))
    print('made %s; its public key:' % path)
    cmd_pubkey(path)


def cmd_pubkey(path):
    pk = public_key(read_key(path))
    print(pk.hex())
    print(c_initializer(pk))


def cmd_sign(keyfile, src, dst):
    secret = read_key(keyfile)
    if os.path.abspath(src) == os.path.abspath(dst):
        die('write the signed pk3 to another file')
    with zipfile.ZipFile(src) as zin:
        names = module_names(zin, src)
        if not names:
            die('%s has no .so or .dll at its top level' % src)
        for name in names:
            if any(ord(c) <= 32 or ord(c) > 126 for c in name) or len(name) >= 64:
                die('%s: a module name must be printable ASCII, under 64 characters, with no spaces' % name)
            if zin.getinfo(name).file_size > SIG_MAX_MODULE:
                die('%s: larger than the engine checks (%d bytes)' % (name, SIG_MAX_MODULE))
        lines = [SIG_HEADER]
        newest = (1980, 1, 1, 0, 0, 0)
        for name in names:
            data = zin.read(name)
            lines.append('%s %s' % (name, sign(secret, message(name, data)).hex()))
            newest = max(newest, zin.getinfo(name).date_time)
        tmp = dst + '.tmp'
        try:
            with zipfile.ZipFile(tmp, 'w') as zout:
                for info in zin.infolist():
                    if info.filename.lower() == SIG_FILE:
                        continue
                    # each entry's own bytes (read by name, two entries of
                    # one name would both get the last one's)
                    zout.writestr(info, zin.read(info), compress_type=info.compress_type)
                sig = zipfile.ZipInfo(SIG_FILE, newest)
                sig.compress_type = zipfile.ZIP_DEFLATED
                sig.external_attr = 0o644 << 16
                zout.writestr(sig, ('\n'.join(lines) + '\n').encode('ascii'))
            os.replace(tmp, dst)
        except BaseException:
            if os.path.exists(tmp):
                os.remove(tmp)
            raise
    for name in names:
        print('signed %s' % name)


def cmd_verify(key, src):
    if os.path.exists(key):
        pk = public_key(read_key(key))
    else:
        try:
            pk = bytes.fromhex(key)
        except ValueError:
            pk = b''
        if len(pk) != 32:
            die('%s is neither a key file nor a public key in hex' % key)
    bad = 0
    with zipfile.ZipFile(src) as z:
        names = module_names(z, src)
        sigfile = [i for i in z.infolist() if i.filename.lower() == SIG_FILE]
        if not sigfile:
            die('%s has no %s' % (src, SIG_FILE))
        if sigfile[0].file_size > SIG_MAX_FILE:
            die('%s in %s is larger than the engine reads (%d bytes)' % (SIG_FILE, src, SIG_MAX_FILE))
        text = z.read(sigfile[0])
        if not sig_header_ok(text):
            die('%s in %s is not an iortcwOSP signature file' % (SIG_FILE, src))
        # read as the engine reads it: the first good line for a module,
        # its name in any case, the message signed under the line's name
        for name in names:
            if z.getinfo(name).file_size > SIG_MAX_MODULE:
                print('TOO BIG %s (the engine checks %d bytes at most)' % (name, SIG_MAX_MODULE))
                bad += 1
                continue
            found = find_signature(text, name)
            ok = bool(found) and verify(pk, message(found[0], z.read(name)), found[1])
            print('%s %s' % ('good' if ok else ('BAD ' if found else 'UNSIGNED'), name))
            bad += not ok
    sys.exit(1 if bad else 0)


def cmd_selftest():
    vectors = [
        ('9d61b19deffd5a60ba844af492ec2cc44449c5697b326919703bac031cae7f60',
         'd75a980182b10ab7d54bfed3c964073a0ee172f3daa62325af021a68f707511a', '',
         'e5564300c360ac729086e2cc806e828a84877f1eb8e5d974d873e065224901555fb8821590a33bacc61e39701cf9b46bd25bf5f0595bbe24655141438e7a100b'),
        ('4ccd089b28ff96da9db6c346ec114e0f5b8a319f35aba624da8cf6ed4fb8a6fb',
         '3d4017c3e843895a92b70aa74d1b7ebc9c982ccf2ec4968cc0cd55f12af4660c', '72',
         '92a009a9f0d4cab8720e820b5f642540a2b27b5416503f8fb3762223ebdb69da085ac1e43e15996e458f3613d0f11d8c387b2eaeb4302aeeb00d291612bb0c00'),
    ]
    for sk, pk, m, sig in vectors:
        sk, pk, m, sig = (bytes.fromhex(x) for x in (sk, pk, m, sig))
        if public_key(sk) != pk or sign(sk, m) != sig or not verify(pk, m, sig) \
                or verify(pk, m + b'x', sig):
            die('self test FAILED')
    print('Ed25519 self test passed (RFC 8032 test vectors)')


def main(argv):
    cmds = {'keygen': (cmd_keygen, 1), 'pubkey': (cmd_pubkey, 1), 'sign': (cmd_sign, 3),
            'verify': (cmd_verify, 2), 'selftest': (cmd_selftest, 0)}
    if len(argv) < 2 or argv[1] not in cmds or len(argv) - 2 != cmds[argv[1]][1]:
        sys.stderr.write(__doc__)
        sys.exit(2)
    cmds[argv[1]][0](*argv[2:])


if __name__ == '__main__':
    main(sys.argv)
