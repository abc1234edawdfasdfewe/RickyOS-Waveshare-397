"""Trust material and the compiled non-audio target boundary; no cloud calls."""
import base64
import hashlib
from pathlib import Path
import re
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]


class XiaozhiBoundaryTest(unittest.TestCase):
    def test_reviewed_public_ca_fingerprints(self):
        text = (ROOT / 'src/network/xiaozhi/XiaozhiTrust.h').read_text()
        bodies = re.findall(r'-----BEGIN CERTIFICATE-----\s*(.*?)\s*-----END CERTIFICATE-----', text, re.S)
        fingerprints = {
            hashlib.sha256(base64.b64decode(''.join(body.split()), validate=True)).hexdigest()
            for body in bodies
        }
        self.assertEqual(fingerprints, {
            'cb3ccbb76031e5e0138f8dd39a23f9de47ffc35e43c1144cea27d46a5ab1cb5f',
            'e793c9b02fd8aa13e21c31228accb08119643b749c898964b1746d46c3d4cbd2',
        })

    def test_other_targets_compile_without_audio_tls_or_codec_dependencies(self):
        with tempfile.TemporaryDirectory(prefix='xiaozhi-capability-') as folder:
            source = Path(folder) / 'disabled.cpp'
            binary = Path(folder) / 'disabled'
            source.write_text(r'''
#include "network/xiaozhi/XiaozhiClient.h"
#include <cassert>
int main() {
  xiaozhi::Client client;
  assert(!client.begin(nullptr, nullptr, nullptr));
  assert(!client.retryActivation());
  assert(!client.startListening());
  assert(!client.sendPcm(nullptr, 960));
  assert(!client.stopListening());
  assert(!client.poll());
  client.close();
  assert(client.snapshot().state == xiaozhi::State::Error);
}
''')
            subprocess.run(['c++', '-std=c++20', '-Wall', '-Wextra', '-Werror',
                            '-DCROSSPOINT_CAP_MEDIA_AUDIO=0', '-I' + str(ROOT / 'src'),
                            str(source), str(ROOT / 'src/network/xiaozhi/XiaozhiClient.cpp'),
                            '-o', str(binary)], check=True)
            subprocess.run([str(binary)], check=True)


if __name__ == '__main__':
    unittest.main()
