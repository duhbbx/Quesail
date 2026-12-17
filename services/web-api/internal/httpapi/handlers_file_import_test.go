package httpapi

import (
	"archive/zip"
	"bytes"
	"encoding/json"
	"io"
	"mime/multipart"
	"net/http"
	"testing"
)

func buildTestXlsx(t *testing.T) []byte {
	t.Helper()
	var buf bytes.Buffer
	zw := zip.NewWriter(&buf)
	writeEntry := func(name, content string) {
		w, err := zw.Create(name)
		if err != nil {
			t.Fatalf("create zip entry %s: %v", name, err)
		}
		_, _ = io.WriteString(w, content)
	}
	writeEntry("xl/workbook.xml", `<?xml version="1.0" encoding="UTF-8"?>
<workbook xmlns="http://schemas.openxmlformats.org/spreadsheetml/2006/main" xmlns:r="http://schemas.openxmlformats.org/officeDocument/2006/relationships">
  <sheets><sheet name="Orders" sheetId="1" r:id="rId1"/></sheets>
</workbook>`)
	writeEntry("xl/_rels/workbook.xml.rels", `<?xml version="1.0" encoding="UTF-8"?>
<Relationships xmlns="http://schemas.openxmlformats.org/package/2006/relationships">
  <Relationship Id="rId1" Type="http://schemas.openxmlformats.org/officeDocument/2006/relationships/worksheet" Target="worksheets/sheet1.xml"/>
</Relationships>`)
	writeEntry("xl/sharedStrings.xml", `<?xml version="1.0" encoding="UTF-8"?>
<sst xmlns="http://schemas.openxmlformats.org/spreadsheetml/2006/main" count="3" uniqueCount="3">
  <si><t>id</t></si>
  <si><t>status</t></si>
  <si><t>PAID</t></si>
</sst>`)
	writeEntry("xl/worksheets/sheet1.xml", `<?xml version="1.0" encoding="UTF-8"?>
<worksheet xmlns="http://schemas.openxmlformats.org/spreadsheetml/2006/main">
  <sheetData>
    <row r="1"><c r="A1" t="s"><v>0</v></c><c r="B1" t="s"><v>1</v></c></row>
    <row r="2"><c r="A2"><v>101</v></c><c r="B2" t="s"><v>2</v></c></row>
  </sheetData>
</worksheet>`)
	if err := zw.Close(); err != nil {
		t.Fatalf("close zip: %v", err)
	}
	return buf.Bytes()
}

func TestParseImportFileFormats(t *testing.T) {
	ts, _, _ := setupTestServerWithMock(t, nil)
	client := ts.Client()

	resp, raw := doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/auth/bootstrap", "", map[string]any{
		"username": "admin", "displayName": "Admin", "email": "admin@quesail.io", "password": "AdminPass123!",
	})
	if resp.StatusCode != 201 {
		t.Fatalf("bootstrap failed (%d): %s", resp.StatusCode, string(raw))
	}
	var boot struct {
		AccessToken string `json:"accessToken"`
	}
	_ = json.Unmarshal(raw, &boot)

	postMultipart := func(filename string, data []byte) ParsedImportFileResponse {
		var body bytes.Buffer
		mw := multipart.NewWriter(&body)
		fw, err := mw.CreateFormFile("file", filename)
		if err != nil {
			t.Fatalf("CreateFormFile: %v", err)
		}
		_, _ = fw.Write(data)
		_ = mw.Close()

		req, err := http.NewRequest(http.MethodPost, ts.URL+"/api/v1/workbench/import/parse", &body)
		if err != nil {
			t.Fatalf("NewRequest: %v", err)
		}
		req.Header.Set("Content-Type", mw.FormDataContentType())
		req.Header.Set("Authorization", "Bearer "+boot.AccessToken)
		r, err := client.Do(req)
		if err != nil {
			t.Fatalf("Do: %v", err)
		}
		defer r.Body.Close()
		b, _ := io.ReadAll(r.Body)
		if r.StatusCode != 200 {
			t.Fatalf("parse %s failed (%d): %s", filename, r.StatusCode, string(b))
		}
		var parsed ParsedImportFileResponse
		if err := json.Unmarshal(b, &parsed); err != nil {
			t.Fatalf("unmarshal %s: %v", filename, err)
		}
		return parsed
	}

	// 1. XLSX
	xlsxRes := postMultipart("orders.xlsx", buildTestXlsx(t))
	if xlsxRes.Format != "xlsx" || xlsxRes.SelectedSheet != "Orders" || len(xlsxRes.Columns) != 2 || len(xlsxRes.Rows) != 1 || xlsxRes.Rows[0][0] != "101" || xlsxRes.Rows[0][1] != "PAID" {
		t.Fatalf("unexpected xlsx parsed response: %+v", xlsxRes)
	}

	// 2. CSV with UTF-8 BOM
	csvBytes := append([]byte{0xEF, 0xBB, 0xBF}, []byte("id,name\n1,Alice\n2,Bob\n")...)
	csvRes := postMultipart("users.csv", csvBytes)
	if csvRes.Format != "csv" || len(csvRes.Rows) != 2 || csvRes.Rows[1][1] != "Bob" {
		t.Fatalf("unexpected csv parsed response: %+v", csvRes)
	}

	// 3. SQL script
	sqlRes := postMultipart("seed.sql", []byte("-- header comment\nINSERT INTO t VALUES ('a;b');\nUPDATE t SET c = 2 WHERE id = 1;\n"))
	if sqlRes.Format != "sql" || len(sqlRes.Statements) != 2 {
		t.Fatalf("unexpected sql parsed response: %+v", sqlRes)
	}
}
