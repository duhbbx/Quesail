package httpapi

import (
	"archive/zip"
	"bufio"
	"bytes"
	"encoding/csv"
	"encoding/json"
	"encoding/xml"
	"errors"
	"io"
	"net/http"
	"path"
	"path/filepath"
	"strconv"
	"strings"
)

const maxImportUploadBytes = 10 * 1024 * 1024

// ParsedImportFileResponse returns parsed tabular rows or SQL statements from uploaded files.
type ParsedImportFileResponse struct {
	Format        string     `json:"format"` // xlsx | csv | tsv | json | sql
	FileName      string     `json:"fileName"`
	Sheets        []string   `json:"sheets,omitempty"`
	SelectedSheet string     `json:"selectedSheet,omitempty"`
	Columns       []string   `json:"columns"`
	Rows          [][]string `json:"rows"`
	TotalRows     int        `json:"totalRows"`
	Truncated     bool       `json:"truncated"`
	Statements    []string   `json:"statements,omitempty"`
}

func (s *Server) handleParseImportFile(w http.ResponseWriter, r *http.Request) {
	r.Body = http.MaxBytesReader(w, r.Body, maxImportUploadBytes+64*1024)
	if err := r.ParseMultipartForm(maxImportUploadBytes + 64*1024); err != nil {
		writeError(w, http.StatusBadRequest, "bad_multipart", "文件过大或请求格式无效（最大支持 10 MB）")
		return
	}
	file, header, err := r.FormFile("file")
	if err != nil {
		writeError(w, http.StatusBadRequest, "missing_file", "请上传待导入的数据或 SQL 文件")
		return
	}
	defer file.Close()

	rawBytes, err := io.ReadAll(io.LimitReader(file, maxImportUploadBytes+1))
	if err != nil {
		writeError(w, http.StatusBadRequest, "read_failed", err.Error())
		return
	}
	if len(rawBytes) > maxImportUploadBytes {
		writeError(w, http.StatusBadRequest, "file_too_large", "文件超过 10 MB 上限，请拆分后导入")
		return
	}

	reqSheet := strings.TrimSpace(r.FormValue("sheet"))
	maxRows := 2000
	if rawMax := strings.TrimSpace(r.FormValue("maxRows")); rawMax != "" {
		if v, err := strconv.Atoi(rawMax); err == nil && v > 0 {
			if v > 5000 {
				v = 5000
			}
			maxRows = v
		}
	}

	ext := strings.ToLower(filepath.Ext(header.Filename))
	var resp ParsedImportFileResponse
	resp.FileName = header.Filename

	switch ext {
	case ".xlsx":
		resp, err = parseXlsxBytes(rawBytes, header.Filename, reqSheet, maxRows)
	case ".json", ".jsonl":
		resp, err = parseJsonOrJsonlBytes(rawBytes, header.Filename, maxRows)
	case ".sql":
		stmts := splitTopLevelSQLStatements(string(rawBytes))
		resp = ParsedImportFileResponse{
			Format:     "sql",
			FileName:   header.Filename,
			Columns:    []string{},
			Rows:       [][]string{},
			TotalRows:  len(stmts),
			Statements: stmts,
		}
	case ".csv", ".tsv", ".txt":
		resp, err = parseDelimitedBytes(rawBytes, header.Filename, ext == ".tsv", maxRows)
	default:
		trimmed := strings.TrimSpace(string(bytes.TrimPrefix(rawBytes, []byte{0xEF, 0xBB, 0xBF})))
		if strings.HasPrefix(trimmed, "[") || strings.HasPrefix(trimmed, "{") {
			resp, err = parseJsonOrJsonlBytes(rawBytes, header.Filename, maxRows)
		} else {
			resp, err = parseDelimitedBytes(rawBytes, header.Filename, false, maxRows)
		}
	}

	if err != nil {
		writeError(w, http.StatusBadRequest, "parse_failed", err.Error())
		return
	}
	if resp.Columns == nil {
		resp.Columns = []string{}
	}
	if resp.Rows == nil {
		resp.Rows = [][]string{}
	}
	writeJSON(w, http.StatusOK, resp)
}

func parseDelimitedBytes(raw []byte, fileName string, forceTab bool, maxRows int) (ParsedImportFileResponse, error) {
	cleaned := bytes.TrimPrefix(raw, []byte{0xEF, 0xBB, 0xBF})
	text := strings.TrimSpace(string(cleaned))
	if text == "" {
		return ParsedImportFileResponse{}, errors.New("文件内容为空")
	}

	delimiter := ','
	if forceTab {
		delimiter = '\t'
	} else {
		firstLine := text
		if idx := strings.IndexByte(text, '\n'); idx >= 0 {
			firstLine = text[:idx]
		}
		tabCnt := strings.Count(firstLine, "\t")
		commaCnt := strings.Count(firstLine, ",")
		semiCnt := strings.Count(firstLine, ";")
		if tabCnt > commaCnt && tabCnt > semiCnt {
			delimiter = '\t'
		} else if semiCnt > commaCnt && commaCnt == 0 {
			delimiter = ';'
		}
	}

	cr := csv.NewReader(strings.NewReader(text))
	cr.Comma = delimiter
	cr.LazyQuotes = true
	cr.FieldsPerRecord = -1

	records, err := cr.ReadAll()
	if err != nil {
		return ParsedImportFileResponse{}, err
	}
	if len(records) == 0 {
		return ParsedImportFileResponse{}, errors.New("未识别到有效表头")
	}

	cols := make([]string, len(records[0]))
	for i, c := range records[0] {
		name := strings.TrimSpace(c)
		if name == "" {
			name = "col_" + strconv.Itoa(i+1)
		}
		cols[i] = name
	}

	dataRows := records[1:]
	total := len(dataRows)
	truncated := false
	if total > maxRows {
		dataRows = dataRows[:maxRows]
		truncated = true
	}

	normRows := make([][]string, 0, len(dataRows))
	for _, r := range dataRows {
		row := make([]string, len(cols))
		for i := range cols {
			if i < len(r) {
				row[i] = r[i]
			}
		}
		normRows = append(normRows, row)
	}

	format := "csv"
	if delimiter == '\t' {
		format = "tsv"
	}
	return ParsedImportFileResponse{
		Format:    format,
		FileName:  fileName,
		Columns:   cols,
		Rows:      normRows,
		TotalRows: total,
		Truncated: truncated,
	}, nil
}

func parseJsonOrJsonlBytes(raw []byte, fileName string, maxRows int) (ParsedImportFileResponse, error) {
	cleaned := bytes.TrimPrefix(raw, []byte{0xEF, 0xBB, 0xBF})
	trimmed := strings.TrimSpace(string(cleaned))
	if trimmed == "" {
		return ParsedImportFileResponse{}, errors.New("JSON 文件内容为空")
	}

	var objs []map[string]any
	if err := json.Unmarshal([]byte(trimmed), &objs); err != nil {
		var wrapper map[string]any
		if wErr := json.Unmarshal([]byte(trimmed), &wrapper); wErr == nil {
			for _, k := range []string{"rows", "data", "items", "records"} {
				if arr, ok := wrapper[k].([]any); ok {
					for _, el := range arr {
						if m, ok := el.(map[string]any); ok {
							objs = append(objs, m)
						}
					}
					break
				}
			}
			if len(objs) == 0 && len(wrapper) > 0 {
				objs = []map[string]any{wrapper}
			}
		} else {
			scanner := bufio.NewScanner(strings.NewReader(trimmed))
			scanner.Buffer(make([]byte, 0, 64*1024), 2*1024*1024)
			for scanner.Scan() {
				line := strings.TrimSpace(scanner.Text())
				if line == "" {
					continue
				}
				var m map[string]any
				if lErr := json.Unmarshal([]byte(line), &m); lErr == nil {
					objs = append(objs, m)
				}
			}
		}
	}

	if len(objs) == 0 {
		return ParsedImportFileResponse{}, errors.New("未识别到 JSON 对象数组")
	}

	colSet := make(map[string]struct{})
	cols := make([]string, 0, 16)
	for _, obj := range objs {
		for k := range obj {
			if _, ok := colSet[k]; !ok {
				colSet[k] = struct{}{}
				cols = append(cols, k)
			}
		}
	}

	total := len(objs)
	truncated := false
	if total > maxRows {
		objs = objs[:maxRows]
		truncated = true
	}

	rows := make([][]string, 0, len(objs))
	for _, obj := range objs {
		row := make([]string, len(cols))
		for i, c := range cols {
			val, exists := obj[c]
			if !exists || val == nil {
				row[i] = ""
				continue
			}
			switch v := val.(type) {
			case string:
				row[i] = v
			case float64:
				row[i] = strconv.FormatFloat(v, 'f', -1, 64)
			case bool:
				if v {
					row[i] = "true"
				} else {
					row[i] = "false"
				}
			default:
				encoded, _ := json.Marshal(v)
				row[i] = string(encoded)
			}
		}
		rows = append(rows, row)
	}

	return ParsedImportFileResponse{
		Format:    "json",
		FileName:  fileName,
		Columns:   cols,
		Rows:      rows,
		TotalRows: total,
		Truncated: truncated,
	}, nil
}

func splitTopLevelSQLStatements(sqlText string) []string {
	cleaned := strings.TrimPrefix(sqlText, "\uFEFF")
	var out []string
	var cur strings.Builder
	inSingle := false
	inDouble := false
	inBacktick := false
	inLineComment := false
	inBlockComment := false

	for i := 0; i < len(cleaned); i++ {
		ch := cleaned[i]
		nxt := byte(0)
		if i+1 < len(cleaned) {
			nxt = cleaned[i+1]
		}
		if inLineComment {
			cur.WriteByte(ch)
			if ch == '\n' {
				inLineComment = false
			}
			continue
		}
		if inBlockComment {
			cur.WriteByte(ch)
			if ch == '*' && nxt == '/' {
				cur.WriteByte(nxt)
				i++
				inBlockComment = false
			}
			continue
		}
		if inSingle {
			cur.WriteByte(ch)
			if ch == '\'' && nxt == '\'' {
				cur.WriteByte(nxt)
				i++
			} else if ch == '\\' && nxt != 0 {
				cur.WriteByte(nxt)
				i++
			} else if ch == '\'' {
				inSingle = false
			}
			continue
		}
		if inDouble {
			cur.WriteByte(ch)
			if ch == '"' && nxt == '"' {
				cur.WriteByte(nxt)
				i++
			} else if ch == '"' {
				inDouble = false
			}
			continue
		}
		if inBacktick {
			cur.WriteByte(ch)
			if ch == '`' {
				inBacktick = false
			}
			continue
		}

		if ch == '-' && nxt == '-' {
			inLineComment = true
			cur.WriteByte(ch)
			cur.WriteByte(nxt)
			i++
			continue
		}
		if ch == '/' && nxt == '*' {
			inBlockComment = true
			cur.WriteByte(ch)
			cur.WriteByte(nxt)
			i++
			continue
		}
		switch ch {
		case '\'':
			inSingle = true
			cur.WriteByte(ch)
		case '"':
			inDouble = true
			cur.WriteByte(ch)
		case '`':
			inBacktick = true
			cur.WriteByte(ch)
		case ';':
			stmt := strings.TrimSpace(cur.String())
			if stmt != "" {
				out = append(out, stmt+";")
			}
			cur.Reset()
		default:
			cur.WriteByte(ch)
		}
	}
	if tail := strings.TrimSpace(cur.String()); tail != "" {
		out = append(out, tail)
	}
	return out
}

func parseXlsxBytes(raw []byte, fileName, requestedSheet string, maxRows int) (ParsedImportFileResponse, error) {
	zr, err := zip.NewReader(bytes.NewReader(raw), int64(len(raw)))
	if err != nil {
		return ParsedImportFileResponse{}, errors.New("无法打开 .xlsx 文件，请确认是有效的 Excel 工作簿")
	}

	zipFiles := make(map[string]*zip.File, len(zr.File))
	for _, f := range zr.File {
		zipFiles[f.Name] = f
	}

	readEntry := func(name string) ([]byte, error) {
		f := zipFiles[name]
		if f == nil {
			return nil, errors.New("missing entry: " + name)
		}
		rc, err := f.Open()
		if err != nil {
			return nil, err
		}
		defer rc.Close()
		return io.ReadAll(io.LimitReader(rc, 25*1024*1024))
	}

	// 1. Shared strings (optional)
	var sharedStrings []string
	if sstBytes, err := readEntry("xl/sharedStrings.xml"); err == nil {
		type sstSI struct {
			T string `xml:"t"`
			R []struct {
				T string `xml:"t"`
			} `xml:"r"`
		}
		type sstDoc struct {
			SI []sstSI `xml:"si"`
		}
		var doc sstDoc
		if xml.Unmarshal(sstBytes, &doc) == nil {
			sharedStrings = make([]string, len(doc.SI))
			for i, si := range doc.SI {
				if si.T != "" || len(si.R) == 0 {
					sharedStrings[i] = si.T
				} else {
					var b strings.Builder
					for _, run := range si.R {
						b.WriteString(run.T)
					}
					sharedStrings[i] = b.String()
				}
			}
		}
	}

	// 2. Workbook sheets + rels mapping
	type wbSheet struct {
		Name string `xml:"name,attr"`
		RID  string `xml:"http://schemas.openxmlformats.org/officeDocument/2006/relationships id,attr"`
		RID2 string `xml:"id,attr"`
	}
	type wbDoc struct {
		Sheets []wbSheet `xml:"sheets>sheet"`
	}
	type relItem struct {
		ID     string `xml:"Id,attr"`
		Target string `xml:"Target,attr"`
	}
	type relsDoc struct {
		Rels []relItem `xml:"Relationship"`
	}

	relsMap := make(map[string]string)
	if relBytes, err := readEntry("xl/_rels/workbook.xml.rels"); err == nil {
		var rd relsDoc
		if xml.Unmarshal(relBytes, &rd) == nil {
			for _, rel := range rd.Rels {
				t := strings.TrimPrefix(rel.Target, "/")
				if !strings.HasPrefix(t, "xl/") {
					t = path.Clean("xl/" + t)
				}
				relsMap[rel.ID] = t
			}
		}
	}

	var sheetNames []string
	sheetTargets := make(map[string]string)
	if wbBytes, err := readEntry("xl/workbook.xml"); err == nil {
		var wb wbDoc
		if xml.Unmarshal(wbBytes, &wb) == nil {
			for idx, sh := range wb.Sheets {
				rid := firstString(sh.RID, sh.RID2)
				target := relsMap[rid]
				if target == "" {
					target = "xl/worksheets/sheet" + strconv.Itoa(idx+1) + ".xml"
				}
				if sh.Name != "" {
					sheetNames = append(sheetNames, sh.Name)
					sheetTargets[sh.Name] = target
				}
			}
		}
	}
	if len(sheetNames) == 0 {
		sheetNames = []string{"Sheet1"}
		sheetTargets["Sheet1"] = "xl/worksheets/sheet1.xml"
	}

	selectedSheet := sheetNames[0]
	if requestedSheet != "" {
		for _, sn := range sheetNames {
			if sn == requestedSheet {
				selectedSheet = sn
				break
			}
		}
	}
	targetPath := sheetTargets[selectedSheet]
	sheetBytes, err := readEntry(targetPath)
	if err != nil {
		return ParsedImportFileResponse{}, errors.New("未找到工作表 XML 数据: " + targetPath)
	}

	// 3. Parse worksheet rows & cells
	type xCell struct {
		Ref  string `xml:"r,attr"`
		Type string `xml:"t,attr"`
		V    string `xml:"v"`
		IS   struct {
			T string `xml:"t"`
			R []struct {
				T string `xml:"t"`
			} `xml:"r"`
		} `xml:"is"`
	}
	type xRow struct {
		Cells []xCell `xml:"c"`
	}
	type wsDoc struct {
		Rows []xRow `xml:"sheetData>row"`
	}

	var ws wsDoc
	if err := xml.Unmarshal(sheetBytes, &ws); err != nil {
		return ParsedImportFileResponse{}, err
	}
	if len(ws.Rows) == 0 {
		return ParsedImportFileResponse{}, errors.New("所选 Excel 工作表为空")
	}

	colIndexFromRef := func(ref string) int {
		idx := 0
		for i := 0; i < len(ref); i++ {
			ch := ref[i]
			if ch >= 'a' && ch <= 'z' {
				ch -= 32
			}
			if ch < 'A' || ch > 'Z' {
				break
			}
			idx = idx*26 + int(ch-'A'+1)
		}
		if idx <= 0 {
			return -1
		}
		return idx - 1
	}

	cellString := func(c xCell) string {
		switch c.Type {
		case "s":
			idx, err := strconv.Atoi(strings.TrimSpace(c.V))
			if err == nil && idx >= 0 && idx < len(sharedStrings) {
				return sharedStrings[idx]
			}
			return c.V
		case "inlineStr":
			if c.IS.T != "" || len(c.IS.R) == 0 {
				return c.IS.T
			}
			var b strings.Builder
			for _, r := range c.IS.R {
				b.WriteString(r.T)
			}
			return b.String()
		case "b":
			if strings.TrimSpace(c.V) == "1" {
				return "true"
			}
			return "false"
		default:
			return c.V
		}
	}

	maxCols := 0
	rawGrid := make([][]string, 0, len(ws.Rows))
	for _, r := range ws.Rows {
		rowMap := make(map[int]string, len(r.Cells))
		nextIdx := 0
		for _, c := range r.Cells {
			ci := colIndexFromRef(c.Ref)
			if ci < 0 {
				ci = nextIdx
			}
			nextIdx = ci + 1
			if ci+1 > maxCols {
				maxCols = ci + 1
			}
			rowMap[ci] = cellString(c)
		}
		if len(rowMap) == 0 {
			continue
		}
		row := make([]string, maxCols)
		for ci, val := range rowMap {
			row[ci] = val
		}
		rawGrid = append(rawGrid, row)
	}
	if len(rawGrid) == 0 || maxCols == 0 {
		return ParsedImportFileResponse{}, errors.New("未解析到有效 Excel 行")
	}

	cols := make([]string, maxCols)
	for i := 0; i < maxCols; i++ {
		if i < len(rawGrid[0]) && strings.TrimSpace(rawGrid[0][i]) != "" {
			cols[i] = strings.TrimSpace(rawGrid[0][i])
		} else {
			cols[i] = "col_" + strconv.Itoa(i+1)
		}
	}

	dataGrid := rawGrid[1:]
	total := len(dataGrid)
	truncated := false
	if total > maxRows {
		dataGrid = dataGrid[:maxRows]
		truncated = true
	}

	rows := make([][]string, 0, len(dataGrid))
	for _, r := range dataGrid {
		padded := make([]string, maxCols)
		copy(padded, r)
		rows = append(rows, padded)
	}

	return ParsedImportFileResponse{
		Format:        "xlsx",
		FileName:      fileName,
		Sheets:        sheetNames,
		SelectedSheet: selectedSheet,
		Columns:       cols,
		Rows:          rows,
		TotalRows:     total,
		Truncated:     truncated,
	}, nil
}
