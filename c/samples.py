"""Synthetic reader fixtures. Requires Pillow with JPEG2000 support."""
from pathlib import Path
from struct import pack
from zipfile import ZipFile
from PIL import Image

root = Path("target/reader-samples")
root.mkdir(parents=True, exist_ok=True)
image = Image.new("RGB", (64, 48), "navy")
image.paste("orange", (8, 8, 40, 24))
for ext in ("png", "jpeg", "jp2", "j2k"):
    image.save(root / f"picture.{ext}")

with ZipFile(root / "comic.cbz", "w") as book:
    book.write(root / "picture.png", "001.png")
    book.write(root / "picture.jpeg", "002.jpg")

def segment(number, kind, page, data=b""):
    return pack(">IBBBI", number, kind, 0, page, len(data)) + data

(root / "page.jbig2").write_bytes(
    bytes.fromhex("974a42320d0a1a0a 01 00000001")
    + segment(1, 48, 1, pack(">IIIIBH", 64, 48, 0, 0, 4, 0))
    + segment(2, 49, 1) + segment(3, 51, 0)
)
(root / "vector.svg").write_text(
    '<svg xmlns="http://www.w3.org/2000/svg" width="64" height="48">'
    '<circle cx="24" cy="24" r="20" fill="red"/></svg>')
(root / "search-demo.TXT").write_text("Explorer 中文阅读", encoding="utf-8")
(root / "search-story.fb2").write_text(
    '<?xml version="1.0"?><FictionBook xmlns="http://www.gribuser.ru/xml/fictionbook/2.0">'
    '<body><section><p>Explorer</p></section></body></FictionBook>')
with ZipFile(root / "search-story.epub", "w") as book:
    book.writestr("mimetype", "application/epub+zip")
    book.writestr("META-INF/container.xml", """<container version="1.0"
        xmlns="urn:oasis:names:tc:opendocument:xmlns:container"><rootfiles>
        <rootfile full-path="book.opf" media-type="application/oebps-package+xml"/>
        </rootfiles></container>""")
    book.writestr("book.opf", """<package version="2.0" xmlns="http://www.idpf.org/2007/opf">
        <metadata/><manifest><item id="p" href="p.xhtml" media-type="application/xhtml+xml"/>
        </manifest><spine><itemref idref="p"/></spine></package>""")
    book.writestr("p.xhtml", '<html xmlns="http://www.w3.org/1999/xhtml">'
                  '<head><title>Test</title></head><body><p>Explorer</p></body></html>')

stream = b"BT /F 14 Tf 20 50 Td (Explorer) Tj ET"
objects = [b"<< /Type /Catalog /Pages 2 0 R >>",
           b"<< /Type /Pages /Count 1 /Kids [3 0 R] >>",
           b"<< /Type /Page /Parent 2 0 R /MediaBox [0 0 200 100] "
           b"/Resources << /Font << /F 4 0 R >> >> /Contents 5 0 R >>",
           b"<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>",
           b"<< /Length %d >>\nstream\n%s\nendstream" % (len(stream), stream)]
pdf = bytearray(b"%PDF-1.4\n")
offsets = []
for index, obj in enumerate(objects, 1):
    offsets.append(len(pdf))
    pdf.extend(b"%d 0 obj\n%s\nendobj\n" % (index, obj))
xref = len(pdf)
pdf.extend(b"xref\n0 6\n0000000000 65535 f \n")
for offset in offsets:
    pdf.extend(b"%010d 00000 n \n" % offset)
pdf.extend(b"trailer\n<< /Size 6 /Root 1 0 R >>\nstartxref\n%d\n%%%%EOF\n" % xref)
(root / "search-demo.pdf").write_bytes(pdf)
