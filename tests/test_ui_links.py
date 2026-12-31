"""화면 문서(ui/*.html)의 그림·링크 검사. 바깥 주소는 WebViewHost.cpp의 IsOurLink가 이 문서들의 href와 글자까지 같을 때만 연다"""
import unittest
from html.parser import HTMLParser
from pathlib import Path
from urllib.parse import urlsplit

UI = Path(__file__).resolve().parent.parent / "app/Scan360App/ui"


class Tags(HTMLParser):
    def __init__(self):
        super().__init__()
        self.found = []

    def handle_starttag(self, tag, attrs):
        self.found.append((tag, dict(attrs)))


class UiLinks(unittest.TestCase):
    def setUp(self):
        self.pages = {}
        for path in sorted(UI.glob("*.html")):
            page = Tags()
            page.feed(path.read_text("utf-8-sig"))
            self.pages[path.name] = page.found

    def test_outside_links_open_in_the_browser(self):
        for name, tags in self.pages.items():
            for tag, a in tags:
                url = a.get("href") or ""
                if tag != "a" or url.startswith("#"):
                    continue
                with self.subTest(page=name, url=url):
                    parts = urlsplit(url)
                    self.assertEqual(parts.scheme, "https")
                    self.assertEqual(parts.netloc, parts.netloc.lower())  # WebView2가 넘겨주는 모양 그대로여야 찾는다
                    self.assertTrue(parts.path.startswith("/") and "&" not in url and " " not in url)
                    self.assertEqual(a.get("target"), "_blank")

    def test_files_exist(self):
        for name, tags in self.pages.items():
            for tag, a in tags:
                for key in ("src", "href"):
                    url = a.get(key) or ""
                    if not url or url.startswith(("https://", "#", "data:")):
                        continue
                    with self.subTest(page=name, file=url):
                        self.assertTrue((UI / url.split("#")[0]).is_file())

    def test_inner_links_have_targets(self):
        for name, tags in self.pages.items():
            ids = {a.get("id") for _, a in tags}
            for tag, a in tags:
                if tag == "a" and (a.get("href") or "").startswith("#"):
                    with self.subTest(page=name, link=a["href"]):
                        self.assertIn(a["href"][1:], ids)


if __name__ == "__main__":
    unittest.main()
