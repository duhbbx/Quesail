// Zero-dependency standards-compliant OOXML (.docx) generator using STORE-mode PKZIP.
// Produces valid Word documents compatible with Microsoft Word, WPS Office, LibreOffice, and Pages.

const CRC32_TABLE = (() => {
  const tbl = new Uint32Array(256);
  for (let i = 0; i < 256; i++) {
    let c = i;
    for (let k = 0; k < 8; k++) {
      c = c & 1 ? 0xedb88320 ^ (c >>> 1) : c >>> 1;
    }
    tbl[i] = c >>> 0;
  }
  return tbl;
})();

function crc32(bytes: Uint8Array): number {
  let c = 0xffffffff;
  for (let i = 0; i < bytes.length; i++) {
    c = CRC32_TABLE[(c ^ bytes[i]) & 0xff] ^ (c >>> 8);
  }
  return (c ^ 0xffffffff) >>> 0;
}

const textEncoder = new TextEncoder();

export interface ZipEntryInput {
  name: string;
  content: string | Uint8Array;
}

export function buildZipBlob(entries: ZipEntryInput[], mimeType: string): Blob {
  const localParts: Uint8Array[] = [];
  const centralParts: Uint8Array[] = [];
  let offset = 0;

  for (const entry of entries) {
    const nameBytes = textEncoder.encode(entry.name);
    const data = typeof entry.content === 'string' ? textEncoder.encode(entry.content) : entry.content;
    const crc = crc32(data);

    const lh = new Uint8Array(30 + nameBytes.length);
    const ldv = new DataView(lh.buffer);
    ldv.setUint32(0, 0x04034b50, true); // Local file header signature
    ldv.setUint16(4, 20, true); // Version needed
    ldv.setUint16(6, 0x0800, true); // UTF-8 flag
    ldv.setUint16(8, 0, true); // STORE compression
    ldv.setUint16(10, 0, true); // Mod time
    ldv.setUint16(12, 0x5821, true); // Mod date
    ldv.setUint32(14, crc, true);
    ldv.setUint32(18, data.length, true);
    ldv.setUint32(22, data.length, true);
    ldv.setUint16(26, nameBytes.length, true);
    ldv.setUint16(28, 0, true);
    lh.set(nameBytes, 30);

    localParts.push(lh, data);

    const ch = new Uint8Array(46 + nameBytes.length);
    const cdv = new DataView(ch.buffer);
    cdv.setUint32(0, 0x02014b50, true); // Central directory header signature
    cdv.setUint16(4, 20, true);
    cdv.setUint16(6, 20, true);
    cdv.setUint16(8, 0x0800, true);
    cdv.setUint16(10, 0, true);
    cdv.setUint16(12, 0, true);
    cdv.setUint16(14, 0x5821, true);
    cdv.setUint32(16, crc, true);
    cdv.setUint32(20, data.length, true);
    cdv.setUint32(24, data.length, true);
    cdv.setUint16(28, nameBytes.length, true);
    cdv.setUint16(30, 0, true);
    cdv.setUint16(32, 0, true);
    cdv.setUint16(34, 0, true);
    cdv.setUint16(36, 0, true);
    cdv.setUint32(38, 0, true);
    cdv.setUint32(42, offset, true);
    ch.set(nameBytes, 46);
    centralParts.push(ch);

    offset += lh.length + data.length;
  }

  let centralSize = 0;
  for (const part of centralParts) centralSize += part.length;

  const eocd = new Uint8Array(22);
  const edv = new DataView(eocd.buffer);
  edv.setUint32(0, 0x06054b50, true);
  edv.setUint16(4, 0, true);
  edv.setUint16(6, 0, true);
  edv.setUint16(8, entries.length, true);
  edv.setUint16(10, entries.length, true);
  edv.setUint32(12, centralSize, true);
  edv.setUint32(16, offset, true);
  edv.setUint16(20, 0, true);

  const blobParts: BlobPart[] = [...localParts, ...centralParts, eocd].map(
    (u) => u.buffer.slice(u.byteOffset, u.byteOffset + u.byteLength) as ArrayBuffer
  );
  return new Blob(blobParts, { type: mimeType });
}

export function xmlEsc(value: string): string {
  return String(value ?? '')
    .replace(/[\u0000-\u0008\u000b\u000c\u000e-\u001f]/g, '')
    .replace(/&/g, '&amp;')
    .replace(/</g, '&lt;')
    .replace(/>/g, '&gt;')
    .replace(/"/g, '&quot;')
    .replace(/'/g, '&apos;');
}

export interface WRunOptions {
  bold?: boolean;
  italic?: boolean;
  color?: string; // 6-char hex without '#'
  sizePt?: number;
  mono?: boolean;
}

export function wRun(text: string, opts: WRunOptions = {}): string {
  const rPr: string[] = [];
  if (opts.mono) {
    rPr.push('<w:rFonts w:ascii="Consolas" w:hAnsi="Consolas" w:eastAsia="微软雅黑"/>');
  } else {
    rPr.push('<w:rFonts w:ascii="Calibri" w:hAnsi="Calibri" w:eastAsia="微软雅黑"/>');
  }
  if (opts.bold) rPr.push('<w:b/>');
  if (opts.italic) rPr.push('<w:i/>');
  if (opts.color) rPr.push(`<w:color w:val="${opts.color.replace('#', '')}"/>`);
  if (opts.sizePt) {
    const halfPt = Math.round(opts.sizePt * 2);
    rPr.push(`<w:sz w:val="${halfPt}"/><w:szCs w:val="${halfPt}"/>`);
  }
  const lines = String(text ?? '').split('\n');
  const content = lines.map((ln) => `<w:t xml:space="preserve">${xmlEsc(ln)}</w:t>`).join('<w:br/>');
  return `<w:r><w:rPr>${rPr.join('')}</w:rPr>${content}</w:r>`;
}

export interface WParaOptions {
  align?: 'left' | 'center' | 'right';
  spaceBefore?: number;
  spaceAfter?: number;
  line?: number;
  bottomBorderColor?: string;
  bottomBorderSz?: number;
  keepNext?: boolean;
  shading?: string;
}

export function wPara(runsXml: string, opts: WParaOptions = {}): string {
  const pPr: string[] = [];
  if (opts.align) pPr.push(`<w:jc w:val="${opts.align}"/>`);
  if (opts.keepNext) pPr.push('<w:keepNext/>');
  const spacing: string[] = [];
  if (opts.spaceBefore !== undefined) spacing.push(`w:before="${opts.spaceBefore}"`);
  if (opts.spaceAfter !== undefined) spacing.push(`w:after="${opts.spaceAfter}"`);
  if (opts.line !== undefined) spacing.push(`w:line="${opts.line}" w:lineRule="auto"`);
  if (spacing.length > 0) pPr.push(`<w:spacing ${spacing.join(' ')}/>`);
  if (opts.bottomBorderColor) {
    pPr.push(`<w:pBdr><w:bottom w:val="single" w:sz="${opts.bottomBorderSz ?? 8}" w:space="4" w:color="${opts.bottomBorderColor.replace('#', '')}"/></w:pBdr>`);
  }
  if (opts.shading) {
    pPr.push(`<w:shd w:val="clear" w:color="auto" w:fill="${opts.shading.replace('#', '')}"/>`);
  }
  return `<w:p>${pPr.length ? `<w:pPr>${pPr.join('')}</w:pPr>` : ''}${runsXml}</w:p>`;
}

export function wHeading1(text: string, spaceBefore = 260): string {
  return wPara(wRun(text, { bold: true, color: '0F172A', sizePt: 13 }), {
    spaceBefore,
    spaceAfter: 120,
    keepNext: true,
    bottomBorderColor: '2563EB',
    bottomBorderSz: 10
  });
}

export function wHeading2(text: string): string {
  return wPara(wRun(text, { bold: true, color: '1E40AF', sizePt: 10.5 }), {
    spaceBefore: 160,
    spaceAfter: 80,
    keepNext: true
  });
}

export function wCalloutBox(title: string, body: string, accentHex = '2563EB', fillHex = 'EFF6FF'): string {
  const accent = accentHex.replace('#', '');
  const fill = fillHex.replace('#', '');
  return `<w:tbl>
    <w:tblPr>
      <w:tblW w:w="9638" w:type="dxa"/>
      <w:tblLayout w:type="fixed"/>
      <w:tblBorders>
        <w:top w:val="single" w:sz="4" w:color="E2E8F0"/>
        <w:left w:val="single" w:sz="24" w:color="${accent}"/>
        <w:bottom w:val="single" w:sz="4" w:color="E2E8F0"/>
        <w:right w:val="single" w:sz="4" w:color="E2E8F0"/>
      </w:tblBorders>
    </w:tblPr>
    <w:tblGrid><w:gridCol w:w="9638"/></w:tblGrid>
    <w:tr>
      <w:trPr><w:cantSplit/></w:trPr>
      <w:tc>
        <w:tcPr>
          <w:tcW w:w="9638" w:type="dxa"/>
          <w:shd w:val="clear" w:color="auto" w:fill="${fill}"/>
          <w:tcMar><w:top w:w="120" w:type="dxa"/><w:left w:w="180" w:type="dxa"/><w:bottom w:w="120" w:type="dxa"/><w:right w:w="160" w:type="dxa"/></w:tcMar>
        </w:tcPr>
        ${wPara(wRun(title, { bold: true, color: '0F172A', sizePt: 9.5 }), { spaceAfter: 40 })}
        ${wPara(wRun(body, { color: '334155', sizePt: 9 }), { spaceAfter: 0, line: 280 })}
      </w:tc>
    </w:tr>
  </w:tbl>`;
}

export interface WTableCell {
  xml: string;
  fill?: string;
  vAlign?: 'top' | 'center' | 'bottom';
  borderLeftColor?: string;
  borderLeftSz?: number;
}

export interface WTableRow {
  cells: WTableCell[];
  isHeader?: boolean;
}

export function wTable(colWidths: number[], rows: WTableRow[], borderHex = 'CBD5E1'): string {
  const totalW = colWidths.reduce((s, w) => s + w, 0);
  const bColor = borderHex.replace('#', '');
  const gridXml = colWidths.map((w) => `<w:gridCol w:w="${w}"/>`).join('');
  const rowsXml = rows
    .map((row) => {
      const trPr = `<w:trPr><w:cantSplit/>${row.isHeader ? '<w:tblHeader/>' : ''}</w:trPr>`;
      const tcs = row.cells
        .map((cell, ci) => {
          const w = colWidths[ci] ?? 1200;
          const fillXml = cell.fill ? `<w:shd w:val="clear" w:color="auto" w:fill="${cell.fill.replace('#', '')}"/>` : '';
          const vAlignXml = `<w:vAlign w:val="${cell.vAlign ?? 'center'}"/>`;
          const customLeft = cell.borderLeftColor
            ? `<w:tcBorders><w:left w:val="single" w:sz="${cell.borderLeftSz ?? 18}" w:color="${cell.borderLeftColor.replace('#', '')}"/></w:tcBorders>`
            : '';
          return `<w:tc>
            <w:tcPr>
              <w:tcW w:w="${w}" w:type="dxa"/>
              ${customLeft}${fillXml}${vAlignXml}
              <w:tcMar><w:top w:w="90" w:type="dxa"/><w:left w:w="120" w:type="dxa"/><w:bottom w:w="90" w:type="dxa"/><w:right w:w="120" w:type="dxa"/></w:tcMar>
            </w:tcPr>
            ${cell.xml}
          </w:tc>`;
        })
        .join('');
      return `<w:tr>${trPr}${tcs}</w:tr>`;
    })
    .join('');

  return `<w:tbl>
    <w:tblPr>
      <w:tblW w:w="${totalW}" w:type="dxa"/>
      <w:tblLayout w:type="fixed"/>
      <w:tblBorders>
        <w:top w:val="single" w:sz="4" w:color="${bColor}"/>
        <w:left w:val="single" w:sz="4" w:color="${bColor}"/>
        <w:bottom w:val="single" w:sz="4" w:color="${bColor}"/>
        <w:right w:val="single" w:sz="4" w:color="${bColor}"/>
        <w:insideH w:val="single" w:sz="4" w:color="${bColor}"/>
        <w:insideV w:val="single" w:sz="4" w:color="E2E8F0"/>
      </w:tblBorders>
    </w:tblPr>
    <w:tblGrid>${gridXml}</w:tblGrid>
    ${rowsXml}
  </w:tbl>`;
}

export function buildStyledDocxBlob(opts: {
  title: string;
  headerText: string;
  bodyXml: string;
}): Blob {
  const contentTypes = `<?xml version="1.0" encoding="UTF-8" standalone="yes"?>
<Types xmlns="http://schemas.openxmlformats.org/package/2006/content-types">
  <Default Extension="rels" ContentType="application/vnd.openxmlformats-package.relationships+xml"/>
  <Default Extension="xml" ContentType="application/xml"/>
  <Override PartName="/word/document.xml" ContentType="application/vnd.openxmlformats-officedocument.wordprocessingml.document.main+xml"/>
  <Override PartName="/word/styles.xml" ContentType="application/vnd.openxmlformats-officedocument.wordprocessingml.styles+xml"/>
  <Override PartName="/word/header1.xml" ContentType="application/vnd.openxmlformats-officedocument.wordprocessingml.header+xml"/>
  <Override PartName="/word/footer1.xml" ContentType="application/vnd.openxmlformats-officedocument.wordprocessingml.footer+xml"/>
  <Override PartName="/docProps/core.xml" ContentType="application/vnd.openxmlformats-package.core-properties+xml"/>
</Types>`;

  const rootRels = `<?xml version="1.0" encoding="UTF-8" standalone="yes"?>
<Relationships xmlns="http://schemas.openxmlformats.org/package/2006/relationships">
  <Relationship Id="rId1" Type="http://schemas.openxmlformats.org/officeDocument/2006/relationships/officeDocument" Target="word/document.xml"/>
  <Relationship Id="rId2" Type="http://schemas.openxmlformats.org/package/2006/relationships/metadata/core-properties" Target="docProps/core.xml"/>
</Relationships>`;

  const docRels = `<?xml version="1.0" encoding="UTF-8" standalone="yes"?>
<Relationships xmlns="http://schemas.openxmlformats.org/package/2006/relationships">
  <Relationship Id="rId1" Type="http://schemas.openxmlformats.org/officeDocument/2006/relationships/styles" Target="styles.xml"/>
  <Relationship Id="rId2" Type="http://schemas.openxmlformats.org/officeDocument/2006/relationships/header" Target="header1.xml"/>
  <Relationship Id="rId3" Type="http://schemas.openxmlformats.org/officeDocument/2006/relationships/footer" Target="footer1.xml"/>
</Relationships>`;

  const styles = `<?xml version="1.0" encoding="UTF-8" standalone="yes"?>
<w:styles xmlns:w="http://schemas.openxmlformats.org/wordprocessingml/2006/main">
  <w:docDefaults>
    <w:rPrDefault>
      <w:rPr>
        <w:rFonts w:ascii="Calibri" w:hAnsi="Calibri" w:eastAsia="微软雅黑"/>
        <w:sz w:val="19"/><w:szCs w:val="19"/>
        <w:color w:val="1E293B"/>
      </w:rPr>
    </w:rPrDefault>
    <w:pPrDefault>
      <w:pPr><w:spacing w:after="80" w:line="260" w:lineRule="auto"/></w:pPr>
    </w:pPrDefault>
  </w:docDefaults>
  <w:style w:type="paragraph" w:default="1" w:styleId="Normal">
    <w:name w:val="Normal"/>
  </w:style>
</w:styles>`;

  const header1 = `<?xml version="1.0" encoding="UTF-8" standalone="yes"?>
<w:hdr xmlns:w="http://schemas.openxmlformats.org/wordprocessingml/2006/main">
  ${wPara(wRun(opts.headerText, { color: '64748B', sizePt: 8 }), {
    align: 'right',
    spaceAfter: 40,
    bottomBorderColor: 'E2E8F0',
    bottomBorderSz: 4
  })}
</w:hdr>`;

  const footer1 = `<?xml version="1.0" encoding="UTF-8" standalone="yes"?>
<w:ftr xmlns:w="http://schemas.openxmlformats.org/wordprocessingml/2006/main">
  <w:p>
    <w:pPr>
      <w:jc w:val="center"/>
      <w:pBdr><w:top w:val="single" w:sz="4" w:space="4" w:color="E2E8F0"/></w:pBdr>
    </w:pPr>
    ${wRun('Quesail 数据库巡检监控平台 · 第 ', { color: '64748B', sizePt: 8 })}
    <w:r><w:rPr><w:color w:val="64748B"/><w:sz w:val="16"/></w:rPr><w:fldChar w:fldCharType="begin"/></w:r>
    <w:r><w:rPr><w:color w:val="64748B"/><w:sz w:val="16"/></w:rPr><w:instrText xml:space="preserve"> PAGE </w:instrText></w:r>
    <w:r><w:rPr><w:color w:val="64748B"/><w:sz w:val="16"/></w:rPr><w:fldChar w:fldCharType="end"/></w:r>
    ${wRun(' 页 / 共 ', { color: '64748B', sizePt: 8 })}
    <w:r><w:rPr><w:color w:val="64748B"/><w:sz w:val="16"/></w:rPr><w:fldChar w:fldCharType="begin"/></w:r>
    <w:r><w:rPr><w:color w:val="64748B"/><w:sz w:val="16"/></w:rPr><w:instrText xml:space="preserve"> NUMPAGES </w:instrText></w:r>
    <w:r><w:rPr><w:color w:val="64748B"/><w:sz w:val="16"/></w:rPr><w:fldChar w:fldCharType="end"/></w:r>
    ${wRun(' 页', { color: '64748B', sizePt: 8 })}
  </w:p>
</w:ftr>`;

  const core = `<?xml version="1.0" encoding="UTF-8" standalone="yes"?>
<cp:coreProperties xmlns:cp="http://schemas.openxmlformats.org/package/2006/metadata/core-properties"
  xmlns:dc="http://purl.org/dc/elements/1.1/"
  xmlns:dcterms="http://purl.org/dc/terms/"
  xmlns:xsi="http://www.w3.org/2001/XMLSchema-instance">
  <dc:title>${xmlEsc(opts.title)}</dc:title>
  <dc:creator>Quesail</dc:creator>
  <dcterms:created xsi:type="dcterms:W3CDTF">${new Date().toISOString()}</dcterms:created>
</cp:coreProperties>`;

  const documentXml = `<?xml version="1.0" encoding="UTF-8" standalone="yes"?>
<w:document xmlns:w="http://schemas.openxmlformats.org/wordprocessingml/2006/main"
  xmlns:r="http://schemas.openxmlformats.org/officeDocument/2006/relationships">
  <w:body>
    ${opts.bodyXml}
    <w:sectPr>
      <w:headerReference w:type="default" r:id="rId2"/>
      <w:footerReference w:type="default" r:id="rId3"/>
      <w:pgSz w:w="11906" w:h="16838"/>
      <w:pgMar w:top="1020" w:right="1134" w:bottom="1020" w:left="1134" w:header="510" w:footer="510"/>
    </w:sectPr>
  </w:body>
</w:document>`;

  return buildZipBlob(
    [
      { name: '[Content_Types].xml', content: contentTypes },
      { name: '_rels/.rels', content: rootRels },
      { name: 'docProps/core.xml', content: core },
      { name: 'word/_rels/document.xml.rels', content: docRels },
      { name: 'word/styles.xml', content: styles },
      { name: 'word/header1.xml', content: header1 },
      { name: 'word/footer1.xml', content: footer1 },
      { name: 'word/document.xml', content: documentXml }
    ],
    'application/vnd.openxmlformats-officedocument.wordprocessingml.document'
  );
}
