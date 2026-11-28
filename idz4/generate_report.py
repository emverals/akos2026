#!/usr/bin/env python3
"""Сборка report.pdf из report.md (Python 3 и ReportLab)."""
from html import escape
from pathlib import Path
import re
import textwrap

from reportlab.lib import colors
from reportlab.lib.enums import TA_CENTER
from reportlab.lib.pagesizes import A4
from reportlab.lib.styles import ParagraphStyle
from reportlab.pdfbase import pdfmetrics
from reportlab.pdfbase.ttfonts import TTFont
from reportlab.platypus import SimpleDocTemplate, Paragraph, Preformatted, Spacer, KeepTogether

ROOT = Path(__file__).resolve().parent
FONT = next(p for p in (Path('/usr/share/fonts/truetype/dejavu'), Path('/usr/share/fonts/TTF')) if (p / 'DejaVuSans.ttf').exists())
pdfmetrics.registerFont(TTFont('DejaVu', str(FONT / 'DejaVuSans.ttf')))
pdfmetrics.registerFont(TTFont('DejaVuBold', str(FONT / 'DejaVuSans-Bold.ttf')))
pdfmetrics.registerFont(TTFont('DejaVuMono', str(FONT / 'DejaVuSansMono.ttf')))
styles = {
    'title': ParagraphStyle('title', fontName='DejaVuBold', fontSize=16, leading=22, alignment=TA_CENTER, spaceAfter=15),
    'h1': ParagraphStyle('h1', fontName='DejaVuBold', fontSize=13, leading=18, spaceBefore=10, spaceAfter=7, keepWithNext=True),
    'h2': ParagraphStyle('h2', fontName='DejaVuBold', fontSize=11, leading=15, spaceBefore=8, spaceAfter=5, keepWithNext=True),
    'body': ParagraphStyle('body', fontName='DejaVu', fontSize=10, leading=14, spaceAfter=6, splitLongWords=True, allowWidows=0, allowOrphans=0),
    'code': ParagraphStyle('code', fontName='DejaVuMono', fontSize=7.4, leading=10, leftIndent=8, spaceAfter=6),
}

def number(canvas, doc):
    canvas.setFont('DejaVu', 8)
    canvas.setFillColor(colors.grey)
    canvas.drawCentredString(A4[0] / 2, 25, str(doc.page))

def markup(text):
    return re.sub(r'`([^`]+)`', r'<font name="DejaVuMono">\1</font>', escape(text))

story, block = [], None
for line in (ROOT / 'report.md').read_text(encoding='utf-8').splitlines():
    if line.startswith('```'):
        if block is None:
            block = []
        else:
            # Preformatted does not wrap: bound every line to the available width.
            lines = []
            for item in block:
                lines.extend(textwrap.wrap(item, width=83, replace_whitespace=False,
                                           drop_whitespace=False) or [''])
            story.append(KeepTogether(Preformatted('\n'.join(lines), styles['code'])))
            block = None
    elif block is not None:
        block.append(line)
    elif line.startswith('### '):
        story.append(Paragraph(markup(line[4:]), styles['h2']))
    elif line.startswith('## '):
        story.append(Paragraph(markup(line[3:]), styles['h1']))
    elif line.startswith('# '):
        story.append(Paragraph(markup(line[2:]), styles['title']))
    elif line:
        story.append(Paragraph(markup(line), styles['body']))
    else:
        story.append(Spacer(1, 2))
if block is not None:
    raise SystemExit('Не закрыт блок кода')
SimpleDocTemplate(str(ROOT / 'report.pdf'), pagesize=A4, leftMargin=55, rightMargin=55,
                  topMargin=48, bottomMargin=45, title='ИДЗ 4. Танковые бои',
                  author='Адаменко Мирослав Александрович').build(story, onFirstPage=number, onLaterPages=number)
