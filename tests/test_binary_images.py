import json
import unittest

import winnerz


def image_pdf(inline=False, jpeg=None):
    pixels = bytes([255, 0, 0, 0, 255, 0])
    if jpeg is not None:
        pixels = jpeg

    content = (b"q 100 0 0 50 10 20 cm BI /W 2 /H 1 /CS /RGB /BPC 8 ID "
               + pixels + b" EI Q") if inline else b"q 100 0 0 50 10 20 cm /Im0 Do Q"
    objects = [
        b"<< /Type /Catalog /Pages 2 0 R >>",
        b"<< /Type /Pages /Kids [3 0 R] /Count 1 >>",
        b"<< /Type /Page /Parent 2 0 R /MediaBox [0 0 120 100] "
        b"/Resources << /XObject << /Im0 4 0 R >> >> /Contents 5 0 R >>",
        b"<< /Type /XObject /Subtype /Image /Width 2 /Height 1 "
        b"/ColorSpace /DeviceRGB /BitsPerComponent 8 " + (b"/Filter /DCTDecode " if jpeg is not None else b"") + b"/Length " + str(len(pixels)).encode() + b" >>\nstream\n" + pixels + b"\nendstream",
        b"<< /Length " + str(len(content)).encode() + b" >>\nstream\n" + content + b"\nendstream",
    ]
    pdf = bytearray(b"%PDF-1.4\n")
    offsets = [0]
    for i, obj in enumerate(objects, 1):
        offsets.append(len(pdf))
        pdf.extend(f"{i} 0 obj\n".encode() + obj + b"\nendobj\n")
    xref = len(pdf)
    pdf.extend(f"xref\n0 {len(offsets)}\n0000000000 65535 f \n".encode())
    for offset in offsets[1:]:
        pdf.extend(f"{offset:010d} 00000 n \n".encode())
    pdf.extend(f"trailer\n<< /Size {len(offsets)} /Root 1 0 R >>\nstartxref\n{xref}\n%%EOF\n".encode())
    return bytes(pdf)


class BinaryImagesTest(unittest.TestCase):
    def test_inline_scene_bytes(self):
        doc = winnerz.open(image_pdf(inline=True))
        try:
            scene = doc[0].get_page_scene()
            image = next(item for item in scene["items"] if item["type"] == "inline_image")
            self.assertIsInstance(image["encoded_data_bytes"], bytes)
            self.assertTrue(image["encoded_data_bytes"])
        finally:
            doc.close()

    def test_jpeg_passthrough(self):
        from pathlib import Path

        jpeg = (Path(__file__).parent / "fixtures" / "rgb.jpg").read_bytes()
        doc = winnerz.open(image_pdf(jpeg=jpeg))
        try:
            block = next(b for b in doc[0].get_text("dict")["blocks"] if b["type"] == 1)
            self.assertEqual(block["ext"], "jpeg")
            self.assertEqual(block["image"], jpeg)
        finally:
            doc.close()

    def test_dict_and_json_image(self):
        doc = winnerz.open(image_pdf())
        try:
            page = doc[0]
            for mode in ("dict", "rawdict"):
                block = next(b for b in page.get_text(mode)["blocks"] if b["type"] == 1)
                self.assertIsInstance(block["image"], bytes)
                self.assertTrue(block["image"].startswith(b"\x89PNG\r\n\x1a\n"))
                self.assertEqual((block["width"], block["height"]), (2, 1))
            result = json.loads(page.get_text("json"))
            image = next(b for b in result["blocks"] if b["type"] == 1)["image"]
            self.assertEqual(bytes(image), block["image"])
        finally:
            doc.close()


if __name__ == "__main__":
    unittest.main()
