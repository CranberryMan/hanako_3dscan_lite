"""화면 글의 일본어 사전(ui/ja.js)이 소스와 맞는지. 화면 글을 바꾸고 번역을 빠뜨리면 여기서 걸린다."""
import re
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
import ja_strings


class JapaneseDictionaryTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.source, cls.words = ja_strings.collect(), ja_strings.dictionary()

    def test_every_string_is_translated(self):
        self.assertGreater(len(self.source), 400)
        self.assertEqual([ko for ko in self.source if ko not in self.words], [])

    def test_nothing_is_left_over(self):
        self.assertEqual([ko for ko in self.words if ko not in self.source and ko not in ja_strings.NOT_SHOWN], [])

    def test_values_keep_their_places(self):
        def places(text):
            return sorted(re.findall(r"\{\d+\}", text))

        self.assertEqual([ko for ko, ja in self.words.items() if places(ko) != places(ja)], [])

    def test_no_korean_is_left(self):
        self.assertEqual([ja for ja in self.words.values() if re.search("[가-힣]", ja)], [])


if __name__ == "__main__":
    unittest.main()
