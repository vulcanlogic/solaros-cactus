import subprocess
import tempfile
import unittest
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]
ENGINE = ROOT / "packages/cactus/upstream/engine"
FIXTURE = ROOT.parent / "solar_os_zoo/models/whistle-d4-p4/1.0.0"


class WhistleSourceTest(unittest.TestCase):
    def test_file_backed_transcription_matches_resident_model(self):
        model = FIXTURE / "whistle-d4.cact"
        wav = FIXTURE / "test.wav"
        if not model.is_file() or not wav.is_file():
            self.skipTest("Whistle D4 Zoo model and speech fixture are required")
        with tempfile.TemporaryDirectory() as work:
            binary = Path(work) / "whistle-source"
            sources = ["nd_cact.c", "nd_quant.c", "nd_tokenizer.c", "nd_whistle.c", "nd_ledcmd.c"]
            subprocess.run([
                "cc", "-std=gnu11", "-O2", "-I", str(ENGINE / "include"),
                str(ROOT / "tests/whistle_source_test.c"),
                *(str(ENGINE / "src" / source) for source in sources),
                "-lm", "-o", str(binary),
            ], check=True)
            subprocess.run([str(binary), str(model), str(wav)], check=True)


if __name__ == "__main__":
    unittest.main()
