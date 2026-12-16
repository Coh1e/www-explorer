use build_html::{Html, HtmlContainer, HtmlPage, HtmlVersion};
use std::io::{Cursor, Write};
use zip::{CompressionMethod, ZipWriter, write::SimpleFileOptions};

pub fn pdf() -> Vec<u8> {
    let cover = "BT /F1 26 Tf 32 326 Td (Example) Tj 0 -30 Td /F1 14 Tf (Turn to page two.) Tj ET";
    let stream = "BT /F1 18 Tf 60 300 Td (Paper Needle) Tj ET";
    let mut pdf = String::from("%PDF-1.4\n");
    let mut offsets = Vec::new();
    for body in [
        "<< /Type /Catalog /Pages 2 0 R /Outlines 7 0 R >>",
        "<< /Type /Pages /Kids [3 0 R 4 0 R] /Count 2 /MediaBox [0 0 300 450] >>",
        "<< /Type /Page /Parent 2 0 R /Resources << /Font << /F1 5 0 R >> >> /Contents 10 0 R >>",
        "<< /Type /Page /Parent 2 0 R /Resources << /Font << /F1 5 0 R >> >> /Contents 6 0 R >>",
        "<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>",
        &format!(
            "<< /Length {} >>\nstream\n{stream}\nendstream",
            stream.len()
        ),
        "<< /Type /Outlines /First 8 0 R /Last 8 0 R /Count 1 >>",
        "<< /Title (Section) /Parent 7 0 R /Dest [4 0 R /Fit] >>",
        "<< /Title (Example) /Author (Reader) >>",
        &format!("<< /Length {} >>\nstream\n{cover}\nendstream", cover.len()),
    ] {
        offsets.push(pdf.len());
        pdf.push_str(&format!("{} 0 obj\n{body}\nendobj\n", offsets.len()));
    }
    let xref = pdf.len();
    let size = offsets.len() + 1;
    pdf.push_str(&format!("xref\n0 {size}\n0000000000 65535 f \n"));
    for offset in offsets {
        pdf.push_str(&format!("{offset:010} 00000 n \n"));
    }
    pdf.push_str(&format!(
        "trailer\n<< /Size {size} /Root 1 0 R /Info 9 0 R >>\nstartxref\n{xref}\n%%EOF\n"
    ));
    pdf.into_bytes()
}

pub fn epub() -> Result<Vec<u8>, Box<dyn std::error::Error>> {
    epub_with_nav(
        r#"<navPoint id="s1" playOrder="1"><navLabel><text>Section</text></navLabel>
        <content src="b.xhtml"/></navPoint>"#,
    )
}

pub fn epub_with_nav(items: &str) -> Result<Vec<u8>, Box<dyn std::error::Error>> {
    let mut zip = ZipWriter::new(Cursor::new(Vec::new()));
    let opt = SimpleFileOptions::default().compression_method(CompressionMethod::Stored);
    let chapter = |content| {
        HtmlPage::with_version(HtmlVersion::XHTML1_0)
            .with_title("Book")
            .with_paragraph(content)
            .to_html_string()
    };
    for (name, body) in [
        ("mimetype", "application/epub+zip"),
        (
            "META-INF/container.xml",
            r#"<container version="1.0" xmlns="urn:oasis:names:tc:opendocument:xmlns:container">
            <rootfiles><rootfile full-path="content.opf" media-type="application/oebps-package+xml"/></rootfiles>
        </container>"#,
        ),
        (
            "content.opf",
            r#"<package xmlns="http://www.idpf.org/2007/opf" version="2.0" unique-identifier="id">
            <metadata xmlns:dc="http://purl.org/dc/elements/1.1/">
                <dc:identifier id="id">example</dc:identifier><dc:title>Example</dc:title>
                <dc:creator>Reader</dc:creator><dc:language>zh</dc:language>
            </metadata>
            <manifest>
                <item id="toc" href="toc.ncx" media-type="application/x-dtbncx+xml"/>
                <item id="a" href="a.xhtml" media-type="application/xhtml+xml"/>
                <item id="b" href="b.xhtml" media-type="application/xhtml+xml"/>
            </manifest>
            <spine toc="toc"><itemref idref="a"/><itemref idref="b"/></spine>
        </package>"#,
        ),
        (
            "toc.ncx",
            &format!(
                r#"<ncx xmlns="http://www.daisy.org/z3986/2005/ncx/" version="2005-1">
            <navMap>{items}</navMap></ncx>"#
            ),
        ),
        ("a.xhtml", &chapter("First")),
        ("b.xhtml", &chapter("中文阅读")),
    ] {
        zip.start_file(name, opt)?;
        zip.write_all(body.as_bytes())?;
    }
    Ok(zip.finish()?.into_inner())
}
