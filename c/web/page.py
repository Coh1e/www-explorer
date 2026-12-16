from xml.etree.ElementTree import Element, SubElement, tostring
from pathlib import Path
import sys

out = Path(sys.argv[1])
out.mkdir(parents=True, exist_ok=True)
page = Element("html", lang="zh-CN")
head = SubElement(page, "head")
SubElement(head, "meta", charset="utf-8")
SubElement(head, "meta", name="viewport", content="width=device-width, initial-scale=1")
SubElement(head, "meta", {"http-equiv": "Content-Security-Policy",
    "content": "default-src 'self'; script-src 'self' 'wasm-unsafe-eval'; "
               "worker-src 'self'; style-src 'self' 'unsafe-inline'; object-src 'none'; base-uri 'none'; form-action 'none'"})
SubElement(head, "title").text = "www-explorer"
SubElement(SubElement(page, "body"), "script", src="./app.js")
(out / "index.html").write_bytes(b"<!DOCTYPE html>\n" + tostring(page, method="html", encoding="utf-8"))
