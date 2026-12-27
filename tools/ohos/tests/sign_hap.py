#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later

import argparse
import hashlib
import json
import os
from pathlib import Path
import secrets
import shutil
import subprocess
import tempfile
import time
import uuid
import zipfile


BUNDLE = 'org.oheco.eglantine'
LIBRARY = 'libs/arm64-v8a/libeglantine_presenter.so'


def test(hap, work):
    tool = shutil.which('hap-sign-tool')
    if not tool:
        raise SystemExit('Missing SDK hap-sign-tool')
    template = (Path(tool).resolve().parents[1] / 'sdk/default/openharmony/toolchains/lib'
                / 'UnsgnedDebugProfileTemplate.json')
    password = secrets.token_hex(18)

    def invoke(command, reject=False, **values):
        args = [tool, command]
        for name, value in values.items():
            args.extend(['-' + name, str(value)])
        p = subprocess.run(args, cwd=work, capture_output=True, text=True, timeout=90)
        if p.returncode < 0 or bool(p.returncode) != reject:
            message = (p.stdout + p.stderr).replace(password, '<redacted>')
            raise SystemExit(f'{command} failed ({p.returncode}): {message}')
        print(command, 'rejected as expected' if reject else 'OK')

    keys = dict(keystoreFile=work / 'test.p12', keystorePwd=password, keyPwd=password)
    signing = dict(**keys, signAlg='SHA256withECDSA')
    ca = dict(**signing, keyAlg='ECC', keySize='NIST-P-256', validity=2)
    root = 'CN=Eglantine Test Root,O=oheco,C=CN'
    sub = 'CN=Eglantine Test Issuer,O=oheco,C=CN'
    invoke('generate-ca', keyAlias='root', subject=root, outFile=work / 'root.cer', **ca)
    invoke('generate-ca', keyAlias='issuer', subject=sub, issuer=root, issuerKeyAlias='root',
           issuerKeyPwd=password, basicConstraintsPathLen=0, outFile=work / 'sub.cer', **ca)
    for role in ('app', 'profile'):
        invoke('generate-keypair', keyAlias=role, keyAlg='ECC', keySize='NIST-P-256', **keys)
        invoke(f'generate-{role}-cert', keyAlias=role, issuer=sub, issuerKeyAlias='issuer',
               subject=f'CN=Eglantine Test {role},O=oheco,C=CN', issuerKeyPwd=password,
               validity=2, outForm='certChain', rootCaCertFile=work / 'root.cer',
               subCaCertFile=work / 'sub.cer', outFile=work / (role + '.cer'), **signing)
    profile = json.loads(template.read_text())
    profile['uuid'] = str(uuid.uuid4())
    now = int(time.time())
    profile['validity'] = {'not-before': now - 60, 'not-after': now + 86400}
    end = '-----END CERTIFICATE-----'
    certificate = (work / 'app.cer').read_text().partition(end)[0] + end + '\n'
    profile['bundle-info'].update({'bundle-name': BUNDLE, 'developer-id': 'local-fixture',
                                   'development-certificate': certificate})
    profile['debug-info']['device-ids'] = ['0' * 64]
    profile['acls']['allowed-acls'] = []
    profile['permissions']['restricted-permissions'] = []
    raw = work / 'profile.json'
    raw.write_text(json.dumps(profile))
    provision = work / 'profile.p7b'
    invoke('sign-profile', mode='localSign', keyAlias='profile', profileCertFile=work / 'profile.cer',
           inFile=raw, outFile=provision, **signing)
    signed = work / 'test.hap'
    invoke('sign-app', mode='localSign', keyAlias='app', appCertFile=work / 'app.cer',
           profileFile=provision, compatibleVersion=26, signCode=1, inFile=hap, outFile=signed,
           **signing)
    invoke('verify-app', inFile=signed, outCertChain=work / 'chain.cer', outProfile=work / 'check.p7b')
    if provision.read_bytes() != (work / 'check.p7b').read_bytes():
        raise SystemExit('Signed profile differs from verification output')
    with zipfile.ZipFile(signed) as z:
        member = z.getinfo(LIBRARY)
        if member.compress_size < 128:
            raise SystemExit('Invalid presenter payload')
    data = bytearray(signed.read_bytes())
    start = member.header_offset
    name = int.from_bytes(data[start + 26:start + 28], 'little')
    extra = int.from_bytes(data[start + 28:start + 30], 'little')
    data[start + 30 + name + extra + 64] ^= 1
    broken = work / 'changed.hap'
    broken.write_bytes(data)
    invoke('verify-app', reject=True, inFile=broken, outCertChain=work / 'bad.cer',
           outProfile=work / 'bad.p7b')
    print('HAP test signature: PASS; device trust: NOT TESTED')


def main():
    parser = argparse.ArgumentParser(description='Verify a disposable, non-installable signature')
    parser.add_argument('hap', type=Path)
    hap = parser.parse_args().hap.resolve(strict=True)
    with zipfile.ZipFile(hap) as package:
        if json.loads(package.read('module.json'))['app']['bundleName'] != BUNDLE:
            parser.error('expected the Eglantine developer HAP')
        package.getinfo(LIBRARY)
    with hap.open('rb') as src:
        print('Unsigned input SHA256', hashlib.file_digest(src, 'sha256').hexdigest())
    with tempfile.TemporaryDirectory(prefix='eglantine-sign-', dir=os.environ['TMPDIR']) as private:
        test(hap, Path(private))


if __name__ == '__main__':
    main()
