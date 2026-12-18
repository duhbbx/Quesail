package main

import (
	"bytes"
	"encoding/json"
	"fmt"
	"io"
	"net/http"
	"strings"
)

type sarifReport struct {
	Version string     `json:"version"`
	Schema  string     `json:"$schema"`
	Runs    []sarifRun `json:"runs"`
}

type sarifRun struct {
	Tool    sarifTool     `json:"tool"`
	Results []sarifResult `json:"results"`
}

type sarifTool struct {
	Driver sarifDriver `json:"driver"`
}

type sarifDriver struct {
	Name    string `json:"name"`
	Version string `json:"version"`
}

type sarifResult struct {
	RuleID    string          `json:"ruleId"`
	Level     string          `json:"level"`
	Message   sarifMessage    `json:"message"`
	Locations []sarifLocation `json:"locations,omitempty"`
}

type sarifMessage struct {
	Text string `json:"text"`
}

type sarifLocation struct {
	PhysicalLocation struct {
		ArtifactLocation struct {
			URI string `json:"uri"`
		} `json:"artifactLocation"`
		Region struct {
			StartLine int `json:"startLine"`
		} `json:"region"`
	} `json:"physicalLocation"`
}

type lintFindingOut struct {
	RuleID   string `json:"ruleId"`
	Severity string `json:"severity"`
	Line     int    `json:"line"`
	Message  string `json:"message"`
}

func formatLintOutput(format, fileURI string, findings []lintFindingOut) ([]byte, error) {
	switch strings.ToLower(strings.TrimSpace(format)) {
	case "json":
		return json.MarshalIndent(map[string]any{"file": fileURI, "count": len(findings), "findings": findings}, "", "  ")
	case "sarif":
		rep := sarifReport{
			Version: "2.1.0",
			Schema:  "https://json.schemastore.org/sarif-2.1.0.json",
			Runs: []sarifRun{
				{
					Tool: sarifTool{Driver: sarifDriver{Name: "quesail-cli", Version: "0.62.0"}},
				},
			},
		}
		for _, f := range findings {
			lvl := "note"
			if strings.EqualFold(f.Severity, "error") {
				lvl = "error"
			} else if strings.EqualFold(f.Severity, "warning") {
				lvl = "warning"
			}
			var loc sarifLocation
			loc.PhysicalLocation.ArtifactLocation.URI = fileURI
			lineNo := f.Line
			if lineNo <= 0 {
				lineNo = 1
			}
			loc.PhysicalLocation.Region.StartLine = lineNo
			rep.Runs[0].Results = append(rep.Runs[0].Results, sarifResult{
				RuleID:    f.RuleID,
				Level:     lvl,
				Message:   sarifMessage{Text: f.Message},
				Locations: []sarifLocation{loc},
			})
		}
		return json.MarshalIndent(rep, "", "  ")
	default:
		var buf bytes.Buffer
		_, _ = fmt.Fprintf(&buf, "Quesail SQL Lint (%s) - %d finding(s)\n", fileURI, len(findings))
		for _, f := range findings {
			_, _ = fmt.Fprintf(&buf, "  [%s] L%d %s: %s\n", strings.ToUpper(f.Severity), f.Line, f.RuleID, f.Message)
		}
		return buf.Bytes(), nil
	}
}

func doJSONRequest(client *http.Client, method, url, token string, payload any, out any) (int, []byte, error) {
	var bodyReader io.Reader
	if payload != nil {
		raw, err := json.Marshal(payload)
		if err != nil {
			return 0, nil, err
		}
		bodyReader = bytes.NewReader(raw)
	}
	req, err := http.NewRequest(method, url, bodyReader)
	if err != nil {
		return 0, nil, err
	}
	if payload != nil {
		req.Header.Set("Content-Type", "application/json")
	}
	if token != "" {
		req.Header.Set("Authorization", "Bearer "+token)
	}
	resp, err := client.Do(req)
	if err != nil {
		return 0, nil, err
	}
	defer resp.Body.Close()
	rawResp, _ := io.ReadAll(io.LimitReader(resp.Body, 8*1024*1024))
	if out != nil && len(rawResp) > 0 && resp.StatusCode < 400 {
		_ = json.Unmarshal(rawResp, out)
	}
	return resp.StatusCode, rawResp, nil
}
