package main

import (
	"bytes"
	"encoding/json"
	"fmt"
	"io"
	"net/http"
	"strings"

	"github.com/quesail/quesail/services/web-api/internal/sqlkernel"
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

func formatConvertReport(resp *sqlkernel.ConvertResponse) string {
	if resp == nil {
		return "No conversion result\n"
	}
	var buf bytes.Buffer
	grade := resp.FidelityGrade
	if grade == "" {
		grade = "N/A"
	}
	_, _ = fmt.Fprintf(&buf, "Quesail SQL Convert (%s -> %s) | Portable: %v | Grade: %s | IR Pipeline: %v\n",
		resp.SourceDialect, resp.TargetDialect, resp.Portable, grade, resp.UsedIRPipeline)
	if resp.Engine != "" {
		_, _ = fmt.Fprintf(&buf, "  Engine: %s | OK: %v | Equivalent: %d | Degraded: %d | Manual: %d\n",
			resp.Engine, resp.OK, resp.EquivalentStatements, resp.DegradedStatements, resp.ManualStatements)
	}
	if len(resp.SemanticRisks) > 0 && string(resp.SemanticRisks) != "[]" {
		var risks []struct {
			Statement       int    `json:"statement"`
			Category        string `json:"category"`
			Level           string `json:"level"`
			SourceConstruct string `json:"sourceConstruct"`
			Detail          string `json:"detail"`
		}
		if json.Unmarshal(resp.SemanticRisks, &risks) == nil && len(risks) > 0 {
			_, _ = fmt.Fprintf(&buf, "  Semantic Risks (%d):\n", len(risks))
			for _, rk := range risks {
				_, _ = fmt.Fprintf(&buf, "    - [%s] stmt#%d %s (%s): %s\n",
					strings.ToUpper(rk.Level), rk.Statement, rk.SourceConstruct, rk.Category, rk.Detail)
			}
		}
	}
	if len(resp.ManualReviewItems) > 0 && string(resp.ManualReviewItems) != "[]" {
		var items []struct {
			Statement       int    `json:"statement"`
			Category        string `json:"category"`
			SourceConstruct string `json:"sourceConstruct"`
			Detail          string `json:"detail"`
		}
		if json.Unmarshal(resp.ManualReviewItems, &items) == nil && len(items) > 0 {
			_, _ = fmt.Fprintf(&buf, "  Manual Review Items (%d):\n", len(items))
			for _, it := range items {
				_, _ = fmt.Fprintf(&buf, "    - stmt#%d %s (%s): %s\n",
					it.Statement, it.SourceConstruct, it.Category, it.Detail)
			}
		}
	}
	if resp.SQL != "" {
		_, _ = fmt.Fprintf(&buf, "\n%s\n", resp.SQL)
	}
	return buf.String()
}

func formatExplainCalibrateOutput(format string, resp *sqlkernel.ExplainFeedbackResponse) ([]byte, error) {
	if strings.EqualFold(strings.TrimSpace(format), "json") {
		return json.MarshalIndent(resp, "", "  ")
	}
	var buf bytes.Buffer
	beforeCost := 0.0
	afterCost := 0.0
	if resp.BeforeTotalCost != nil {
		beforeCost = *resp.BeforeTotalCost
	} else if resp.BeforeCost != nil {
		beforeCost = *resp.BeforeCost
	}
	if resp.AfterTotalCost != nil {
		afterCost = *resp.AfterTotalCost
	} else if resp.AfterCost != nil {
		afterCost = *resp.AfterCost
	}
	_, _ = fmt.Fprintf(&buf, "Quesail EXPLAIN Calibrate (%s | engine=%s)\n", resp.Dialect, resp.Engine)
	_, _ = fmt.Fprintf(&buf, "  Parsed: %v | Analyze: %v | BeforeCost: %.2f | AfterCost: %.2f | CalibratedNodes: %d\n",
		resp.Parsed, resp.AnalyzeData, beforeCost, afterCost, resp.CalibratedNodes)
	if resp.Summary != "" {
		_, _ = fmt.Fprintf(&buf, "  Summary: %s\n", resp.Summary)
	}
	if len(resp.Drifts) > 0 && string(resp.Drifts) != "[]" {
		var drifts []struct {
			Object         string  `json:"object"`
			Kind           string  `json:"kind"`
			Severity       string  `json:"severity"`
			LocalDetail    string  `json:"localDetail"`
			LiveDetail     string  `json:"liveDetail"`
			Recommendation string  `json:"recommendation"`
			Ratio          float64 `json:"ratio"`
		}
		if json.Unmarshal(resp.Drifts, &drifts) == nil && len(drifts) > 0 {
			_, _ = fmt.Fprintf(&buf, "  Drifts (%d):\n", len(drifts))
			for _, d := range drifts {
				_, _ = fmt.Fprintf(&buf, "    - [%s] %s (%s): %s vs %s\n",
					strings.ToUpper(d.Severity), d.Object, d.Kind, d.LocalDetail, d.LiveDetail)
			}
		}
	}
	if len(resp.Suggestions) > 0 {
		_, _ = fmt.Fprintf(&buf, "  Suggestions:\n")
		for _, sg := range resp.Suggestions {
			_, _ = fmt.Fprintf(&buf, "    * %s\n", sg)
		}
	}
	return buf.Bytes(), nil
}

func formatRefactorOutput(format string, resp *sqlkernel.RefactorResponse) ([]byte, error) {
	if strings.EqualFold(strings.TrimSpace(format), "json") {
		return json.MarshalIndent(resp, "", "  ")
	}
	var buf bytes.Buffer
	_, _ = fmt.Fprintf(&buf, "Quesail SQL Refactor (%s | action=%s | engine=%s) - %d plan(s)\n",
		resp.Dialect, resp.Action, resp.Engine, len(resp.Plans))
	for _, p := range resp.Plans {
		_, _ = fmt.Fprintf(&buf, "  [%s] %s (applicable=%v safe=%v conflicts=%d)\n",
			p.Kind, p.Title, p.Applicable, p.SafeToApply, len(p.Conflicts))
		for _, fe := range p.FileEdits {
			if fe.PreviewAfter != "" {
				_, _ = fmt.Fprintf(&buf, "    Preview (%s):\n%s\n", fe.URI, fe.PreviewAfter)
			}
		}
	}
	if resp.Error != "" {
		_, _ = fmt.Fprintf(&buf, "  Note: %s\n", resp.Error)
	}
	return buf.Bytes(), nil
}
