package httpapi

import (
	"bytes"
	"encoding/csv"
	"encoding/json"
	"fmt"
	"math"
	"net/http"
	"sort"
	"strconv"
	"strings"
)

const (
	maxProfileRows = 100000
	maxProfileCols = 512
	maxTopLimit    = 100
	maxHistBins    = 64
)

type ProfileRequest struct {
	Title         string   `json:"title"`
	Columns       []string `json:"columns"`
	ColumnTypes   []string `json:"columnTypes"`
	Rows          [][]any  `json:"rows"`
	TopLimit      int      `json:"topLimit"`
	HistogramBins int      `json:"histogramBins"`
}

type ProfileQualityFlag struct {
	Code     string `json:"code"`
	Label    string `json:"label"`
	Detail   string `json:"detail"`
	Severity string `json:"severity"` // info | warning | critical
}

type ProfileHistogramBin struct {
	Lower       float64 `json:"lower"`
	Upper       float64 `json:"upper"`
	Count       int     `json:"count"`
	Percent     float64 `json:"percent"`
	HasOutliers bool    `json:"hasOutliers"`
	Label       string  `json:"label"`
}

type ProfileTopValue struct {
	Value   string  `json:"value"`
	Count   int     `json:"count"`
	Percent float64 `json:"percent"`
}

type ColumnProfileDTO struct {
	ColumnIndex         int                   `json:"columnIndex"`
	ColumnName          string                `json:"columnName"`
	DeclaredType        string                `json:"declaredType"`
	InferredKind        string                `json:"inferredKind"`
	TotalRows           int                   `json:"totalRows"`
	NonNullCount        int                   `json:"nonNullCount"`
	NullCount           int                   `json:"nullCount"`
	EmptyStringCount    int                   `json:"emptyStringCount"`
	WhitespaceOnlyCount int                   `json:"whitespaceOnlyCount"`
	ValidNonEmptyCount  int                   `json:"validNonEmptyCount"`
	FillRatePercent     float64               `json:"fillRatePercent"`
	NullRatePercent     float64               `json:"nullRatePercent"`
	EmptyRatePercent    float64               `json:"emptyRatePercent"`
	DistinctCount       int                   `json:"distinctCount"`
	CardinalityPercent  float64               `json:"cardinalityPercent"`
	CardinalityTag      string                `json:"cardinalityTag"`
	HasNumeric          bool                  `json:"hasNumeric"`
	NumericCount        int                   `json:"numericCount"`
	ZeroCount           int                   `json:"zeroCount"`
	NegativeCount       int                   `json:"negativeCount"`
	PositiveCount       int                   `json:"positiveCount"`
	MinNum              float64               `json:"minNum"`
	P05                 float64               `json:"p05"`
	Q1                  float64               `json:"q1"`
	Median              float64               `json:"median"`
	Q3                  float64               `json:"q3"`
	P95                 float64               `json:"p95"`
	MaxNum              float64               `json:"maxNum"`
	Mean                float64               `json:"mean"`
	StdDev              float64               `json:"stdDev"`
	IQR                 float64               `json:"iqr"`
	OutlierLowerFence   float64               `json:"outlierLowerFence"`
	OutlierUpperFence   float64               `json:"outlierUpperFence"`
	LowOutlierCount     int                   `json:"lowOutlierCount"`
	HighOutlierCount    int                   `json:"highOutlierCount"`
	Histogram           []ProfileHistogramBin `json:"histogram"`
	HasTextLength       bool                  `json:"hasTextLength"`
	MinLength           int                   `json:"minLength"`
	MaxLength           int                   `json:"maxLength"`
	AvgLength           float64               `json:"avgLength"`
	TopValues           []ProfileTopValue     `json:"topValues"`
	QualityFlags        []ProfileQualityFlag  `json:"qualityFlags"`
	MaxSeverity         string                `json:"maxSeverity"`
	HasQualityWarning   bool                  `json:"hasQualityWarning"`
}

type DatasetProfileReportDTO struct {
	Title               string             `json:"title"`
	TotalRows           int                `json:"totalRows"`
	SampledRows         int                `json:"sampledRows"`
	ColumnCount         int                `json:"columnCount"`
	AvgFillRatePercent  float64            `json:"avgFillRatePercent"`
	AlertColumnCount    int                `json:"alertColumnCount"`
	HighNullColumnCount int                `json:"highNullColumnCount"`
	OutlierColumnCount  int                `json:"outlierColumnCount"`
	Truncated           bool               `json:"truncated"`
	Columns             []ColumnProfileDTO `json:"columns"`
	Markdown            string             `json:"markdown"`
	CSV                 string             `json:"csv"`
}

type ProfileDiffRequest struct {
	Left  ProfileRequest `json:"left"`
	Right ProfileRequest `json:"right"`
}

type ColumnDriftDTO struct {
	ColumnName       string  `json:"columnName"`
	DriftKind        string  `json:"driftKind"` // unchanged | drifted | added | removed
	SignificantDrift bool    `json:"significantDrift"`
	LeftFillRate     float64 `json:"leftFillRate"`
	RightFillRate    float64 `json:"rightFillRate"`
	FillRateDelta    float64 `json:"fillRateDelta"`
	LeftDistinct     int     `json:"leftDistinct"`
	RightDistinct    int     `json:"rightDistinct"`
	LeftCardinality  float64 `json:"leftCardinality"`
	RightCardinality float64 `json:"rightCardinality"`
	CardinalityDelta float64 `json:"cardinalityDelta"`
	HasNumericMean   bool    `json:"hasNumericMean"`
	LeftMean         float64 `json:"leftMean"`
	RightMean        float64 `json:"rightMean"`
	MeanDeltaPercent float64 `json:"meanDeltaPercent"`
	LeftTop1         string  `json:"leftTop1"`
	RightTop1        string  `json:"rightTop1"`
	TopValueChanged  bool    `json:"topValueChanged"`
	Summary          string  `json:"summary"`
}

type DatasetProfileDiffDTO struct {
	LeftTitle    string           `json:"leftTitle"`
	RightTitle   string           `json:"rightTitle"`
	LeftRows     int              `json:"leftRows"`
	RightRows    int              `json:"rightRows"`
	DriftedCount int              `json:"driftedCount"`
	AddedCount   int              `json:"addedCount"`
	RemovedCount int              `json:"removedCount"`
	Columns      []ColumnDriftDTO `json:"columns"`
	Markdown     string           `json:"markdown"`
}

func (s *Server) handleQueryProfile(w http.ResponseWriter, r *http.Request) {
	var req ProfileRequest
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	if len(req.Columns) == 0 {
		writeError(w, http.StatusBadRequest, "empty_columns", "columns 不能为空")
		return
	}
	if len(req.Columns) > maxProfileCols {
		writeError(w, http.StatusBadRequest, "too_many_columns", fmt.Sprintf("列数超过上限 %d", maxProfileCols))
		return
	}
	report := computeDatasetProfileDTO(req)
	writeJSON(w, http.StatusOK, report)
}

func (s *Server) handleQueryProfileDiff(w http.ResponseWriter, r *http.Request) {
	var req ProfileDiffRequest
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	if len(req.Left.Columns) == 0 || len(req.Right.Columns) == 0 {
		writeError(w, http.StatusBadRequest, "empty_columns", "left.columns 与 right.columns 不能为空")
		return
	}
	if len(req.Left.Columns) > maxProfileCols || len(req.Right.Columns) > maxProfileCols {
		writeError(w, http.StatusBadRequest, "too_many_columns", fmt.Sprintf("列数超过上限 %d", maxProfileCols))
		return
	}
	left := computeDatasetProfileDTO(req.Left)
	right := computeDatasetProfileDTO(req.Right)
	diff := compareDatasetProfilesDTO(left, right)
	writeJSON(w, http.StatusOK, diff)
}

func round2(v float64) float64 {
	if math.IsNaN(v) || math.IsInf(v, 0) {
		return 0
	}
	return math.Round(v*100) / 100
}

func quantileSorted(sorted []float64, q float64) float64 {
	n := len(sorted)
	if n == 0 {
		return 0
	}
	if n == 1 {
		return sorted[0]
	}
	pos := q * float64(n-1)
	lo := int(math.Floor(pos))
	hi := int(math.Ceil(pos))
	if lo == hi {
		return sorted[lo]
	}
	frac := pos - float64(lo)
	return sorted[lo] + frac*(sorted[hi]-sorted[lo])
}

func parseProfileNumber(v any) (float64, bool) {
	switch x := v.(type) {
	case float64:
		if math.IsNaN(x) || math.IsInf(x, 0) {
			return 0, false
		}
		return x, true
	case json.Number:
		f, err := x.Float64()
		if err != nil || math.IsNaN(f) || math.IsInf(f, 0) {
			return 0, false
		}
		return f, true
	case string:
		s := strings.TrimSpace(x)
		if s == "" {
			return 0, false
		}
		f, err := strconv.ParseFloat(s, 64)
		if err != nil || math.IsNaN(f) || math.IsInf(f, 0) {
			return 0, false
		}
		return f, true
	case bool:
		return 0, false
	default:
		return 0, false
	}
}

func cellToString(v any) string {
	switch x := v.(type) {
	case string:
		return x
	case float64:
		return strconv.FormatFloat(x, 'f', -1, 64)
	case json.Number:
		return x.String()
	case bool:
		return strconv.FormatBool(x)
	default:
		b, err := json.Marshal(x)
		if err != nil {
			return fmt.Sprint(x)
		}
		return string(b)
	}
}

func bumpSeverity(cur, next string) string {
	rank := func(s string) int {
		switch s {
		case "critical":
			return 2
		case "warning":
			return 1
		default:
			return 0
		}
	}
	if rank(next) > rank(cur) {
		return next
	}
	return cur
}

func computeDatasetProfileDTO(req ProfileRequest) DatasetProfileReportDTO {
	topLimit := req.TopLimit
	if topLimit <= 0 {
		topLimit = 20
	}
	if topLimit > maxTopLimit {
		topLimit = maxTopLimit
	}
	histBins := req.HistogramBins
	if histBins <= 0 {
		histBins = 12
	}
	if histBins > maxHistBins {
		histBins = maxHistBins
	}

	rows := req.Rows
	truncated := false
	if len(rows) > maxProfileRows {
		rows = rows[:maxProfileRows]
		truncated = true
	}
	totalRows := len(req.Rows)
	sampledRows := len(rows)

	cols := make([]ColumnProfileDTO, 0, len(req.Columns))
	fillSum := 0.0
	alertCols := 0
	highNullCols := 0
	outlierCols := 0

	for ci, colName := range req.Columns {
		declType := ""
		if ci < len(req.ColumnTypes) {
			declType = req.ColumnTypes[ci]
		}
		cp := ColumnProfileDTO{
			ColumnIndex:  ci,
			ColumnName:   colName,
			DeclaredType: declType,
			TotalRows:    sampledRows,
			MaxSeverity:  "info",
			Histogram:    []ProfileHistogramBin{},
			TopValues:    []ProfileTopValue{},
			QualityFlags: []ProfileQualityFlag{},
		}

		freq := make(map[string]int)
		nums := make([]float64, 0, sampledRows)
		textLenSum := 0
		textCount := 0
		minLen := -1
		maxLen := 0
		leadTrailSpaces := 0

		for _, row := range rows {
			var v any
			if ci < len(row) {
				v = row[ci]
			}
			if v == nil {
				cp.NullCount++
				continue
			}
			cp.NonNullCount++
			str := cellToString(v)
			if str == "" {
				cp.EmptyStringCount++
				continue
			}
			trimmed := strings.TrimSpace(str)
			if trimmed == "" {
				cp.WhitespaceOnlyCount++
				continue
			}
			if trimmed != str {
				leadTrailSpaces++
			}
			cp.ValidNonEmptyCount++
			freq[str]++

			rLen := len([]rune(str))
			if minLen < 0 || rLen < minLen {
				minLen = rLen
			}
			if rLen > maxLen {
				maxLen = rLen
			}
			textLenSum += rLen
			textCount++

			if f, ok := parseProfileNumber(v); ok {
				nums = append(nums, f)
			}
		}

		if sampledRows > 0 {
			cp.FillRatePercent = round2(float64(cp.ValidNonEmptyCount) * 100.0 / float64(sampledRows))
			cp.NullRatePercent = round2(float64(cp.NullCount) * 100.0 / float64(sampledRows))
			cp.EmptyRatePercent = round2(float64(cp.EmptyStringCount+cp.WhitespaceOnlyCount) * 100.0 / float64(sampledRows))
		}
		cp.DistinctCount = len(freq)
		if cp.ValidNonEmptyCount > 0 {
			cp.CardinalityPercent = round2(float64(cp.DistinctCount) * 100.0 / float64(cp.ValidNonEmptyCount))
		}
		switch {
		case cp.ValidNonEmptyCount == 0:
			cp.CardinalityTag = "empty"
		case cp.DistinctCount == 1:
			cp.CardinalityTag = "constant"
		case cp.DistinctCount == cp.ValidNonEmptyCount:
			cp.CardinalityTag = "unique"
		case cp.CardinalityPercent >= 50:
			cp.CardinalityTag = "high"
		case cp.CardinalityPercent <= 10:
			cp.CardinalityTag = "low"
		default:
			cp.CardinalityTag = "medium"
		}

		if textCount > 0 {
			cp.HasTextLength = true
			cp.MinLength = minLen
			cp.MaxLength = maxLen
			cp.AvgLength = round2(float64(textLenSum) / float64(textCount))
		}

		if cp.NonNullCount == 0 {
			cp.InferredKind = "all_null"
		} else if len(nums) > 0 && len(nums) == cp.ValidNonEmptyCount {
			cp.InferredKind = "numeric"
			cp.HasNumeric = true
		} else if len(nums) > 0 && float64(len(nums)) >= float64(cp.ValidNonEmptyCount)*0.8 {
			cp.InferredKind = "mixed"
			cp.HasNumeric = true
		} else {
			cp.InferredKind = "string"
		}

		if cp.HasNumeric && len(nums) > 0 {
			sort.Float64s(nums)
			cp.NumericCount = len(nums)
			cp.MinNum = nums[0]
			cp.MaxNum = nums[len(nums)-1]
			sum := 0.0
			for _, x := range nums {
				sum += x
				if x == 0 {
					cp.ZeroCount++
				} else if x < 0 {
					cp.NegativeCount++
				} else {
					cp.PositiveCount++
				}
			}
			mean := sum / float64(len(nums))
			cp.Mean = round2(mean)
			varSq := 0.0
			for _, x := range nums {
				d := x - mean
				varSq += d * d
			}
			cp.StdDev = round2(math.Sqrt(varSq / float64(len(nums))))
			cp.P05 = round2(quantileSorted(nums, 0.05))
			cp.Q1 = round2(quantileSorted(nums, 0.25))
			cp.Median = round2(quantileSorted(nums, 0.50))
			cp.Q3 = round2(quantileSorted(nums, 0.75))
			cp.P95 = round2(quantileSorted(nums, 0.95))
			cp.IQR = round2(cp.Q3 - cp.Q1)
			cp.OutlierLowerFence = round2(cp.Q1 - 1.5*cp.IQR)
			cp.OutlierUpperFence = round2(cp.Q3 + 1.5*cp.IQR)
			if cp.IQR > 0 || len(nums) >= 4 {
				for _, x := range nums {
					if x < cp.OutlierLowerFence {
						cp.LowOutlierCount++
					} else if x > cp.OutlierUpperFence {
						cp.HighOutlierCount++
					}
				}
			}

			bins := make([]ProfileHistogramBin, histBins)
			span := cp.MaxNum - cp.MinNum
			if span <= 0 {
				bins[0] = ProfileHistogramBin{
					Lower:   cp.MinNum,
					Upper:   cp.MaxNum,
					Count:   len(nums),
					Percent: 100.0,
					Label:   fmt.Sprintf("%.2g", cp.MinNum),
				}
				cp.Histogram = bins[:1]
			} else {
				step := span / float64(histBins)
				for b := 0; b < histBins; b++ {
					lo := cp.MinNum + float64(b)*step
					hi := lo + step
					if b == histBins-1 {
						hi = cp.MaxNum
					}
					bins[b] = ProfileHistogramBin{
						Lower: round2(lo),
						Upper: round2(hi),
						Label: fmt.Sprintf("%.2g~%.2g", lo, hi),
					}
				}
				for _, x := range nums {
					bi := int((x - cp.MinNum) / step)
					if bi >= histBins {
						bi = histBins - 1
					}
					if bi < 0 {
						bi = 0
					}
					bins[bi].Count++
					if x < cp.OutlierLowerFence || x > cp.OutlierUpperFence {
						bins[bi].HasOutliers = true
					}
				}
				for b := range bins {
					bins[b].Percent = round2(float64(bins[b].Count) * 100.0 / float64(len(nums)))
				}
				cp.Histogram = bins
			}
		}

		// Top values
		type kv struct {
			k string
			v int
		}
		pairs := make([]kv, 0, len(freq))
		for k, v := range freq {
			pairs = append(pairs, kv{k: k, v: v})
		}
		sort.Slice(pairs, func(i, j int) bool {
			if pairs[i].v != pairs[j].v {
				return pairs[i].v > pairs[j].v
			}
			return pairs[i].k < pairs[j].k
		})
		if len(pairs) > topLimit {
			pairs = pairs[:topLimit]
		}
		for _, p := range pairs {
			pct := 0.0
			if sampledRows > 0 {
				pct = round2(float64(p.v) * 100.0 / float64(sampledRows))
			}
			cp.TopValues = append(cp.TopValues, ProfileTopValue{Value: p.k, Count: p.v, Percent: pct})
		}

		// Quality alerts
		addFlag := func(code, label, detail, sev string) {
			cp.QualityFlags = append(cp.QualityFlags, ProfileQualityFlag{
				Code:     code,
				Label:    label,
				Detail:   detail,
				Severity: sev,
			})
			cp.MaxSeverity = bumpSeverity(cp.MaxSeverity, sev)
			if sev == "warning" || sev == "critical" {
				cp.HasQualityWarning = true
			}
		}

		if sampledRows > 0 && cp.NullCount == sampledRows {
			addFlag("all_null", "全空列", "所有采样行均为 NULL", "critical")
			highNullCols++
		} else if cp.NullRatePercent >= 50.0 {
			addFlag("high_null", "高空值率", fmt.Sprintf("NULL 占比 %.1f%%", cp.NullRatePercent), "warning")
			highNullCols++
		}
		if cp.ValidNonEmptyCount >= 2 && cp.DistinctCount == 1 {
			addFlag("constant", "常量列", "有效非空值仅有一种取值", "warning")
		}
		if cp.NullCount > 0 && (cp.EmptyStringCount > 0 || cp.WhitespaceOnlyCount > 0) {
			addFlag("empty_null_mix", "空值混用", "同时包含 NULL 与空字符串/空白串", "warning")
		}
		if cp.WhitespaceOnlyCount > 0 || leadTrailSpaces > 0 {
			addFlag("dirty_whitespace", "空白字符", fmt.Sprintf("空白串 %d 行，首尾空白 %d 行", cp.WhitespaceOnlyCount, leadTrailSpaces), "warning")
		}
		if cp.LowOutlierCount+cp.HighOutlierCount > 0 {
			addFlag("outliers", "存在离群值", fmt.Sprintf("IQR 离群值 %d 个", cp.LowOutlierCount+cp.HighOutlierCount), "warning")
			outlierCols++
		}
		if cp.HasQualityWarning {
			alertCols++
		}
		fillSum += cp.FillRatePercent
		cols = append(cols, cp)
	}

	avgFill := 0.0
	if len(cols) > 0 {
		avgFill = round2(fillSum / float64(len(cols)))
	}
	report := DatasetProfileReportDTO{
		Title:               req.Title,
		TotalRows:           totalRows,
		SampledRows:         sampledRows,
		ColumnCount:         len(cols),
		AvgFillRatePercent:  avgFill,
		AlertColumnCount:    alertCols,
		HighNullColumnCount: highNullCols,
		OutlierColumnCount:  outlierCols,
		Truncated:           truncated,
		Columns:             cols,
	}
	report.Markdown = formatProfileMarkdown(report)
	report.CSV = formatProfileCSV(report)
	return report
}

func formatProfileMarkdown(r DatasetProfileReportDTO) string {
	var b strings.Builder
	title := r.Title
	if strings.TrimSpace(title) == "" {
		title = "数据集画像报告"
	}
	fmt.Fprintf(&b, "# %s\n\n", title)
	fmt.Fprintf(&b, "- 采样行数: **%d** / 总行数: **%d**\n", r.SampledRows, r.TotalRows)
	fmt.Fprintf(&b, "- 列数: **%d** | 平均完整率: **%.2f%%** | 告警列: **%d**\n\n", r.ColumnCount, r.AvgFillRatePercent, r.AlertColumnCount)
	b.WriteString("| 列名 | 类型 | 完整率% | 空值率% | 唯一值 | 基数% | 均值 | 最小 | 最大 | 质量告警 |\n")
	b.WriteString("| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |\n")
	for _, c := range r.Columns {
		alerts := make([]string, 0, len(c.QualityFlags))
		for _, f := range c.QualityFlags {
			alerts = append(alerts, f.Label)
		}
		meanStr, minStr, maxStr := "-", "-", "-"
		if c.HasNumeric {
			meanStr = fmt.Sprintf("%.2f", c.Mean)
			minStr = fmt.Sprintf("%.2f", c.MinNum)
			maxStr = fmt.Sprintf("%.2f", c.MaxNum)
		}
		fmt.Fprintf(&b, "| %s | %s | %.2f | %.2f | %d | %.2f | %s | %s | %s | %s |\n",
			c.ColumnName, c.InferredKind, c.FillRatePercent, c.NullRatePercent,
			c.DistinctCount, c.CardinalityPercent, meanStr, minStr, maxStr, strings.Join(alerts, ", "))
	}
	return b.String()
}

func formatProfileCSV(r DatasetProfileReportDTO) string {
	var buf bytes.Buffer
	w := csv.NewWriter(&buf)
	_ = w.Write([]string{"column", "kind", "totalRows", "validCount", "nullCount", "emptyCount", "whitespaceCount", "fillRatePct", "nullRatePct", "distinctCount", "cardinalityPct", "min", "q1", "median", "q3", "max", "mean", "stdDev", "outliers", "alerts"})
	for _, c := range r.Columns {
		alerts := make([]string, 0, len(c.QualityFlags))
		for _, f := range c.QualityFlags {
			alerts = append(alerts, f.Code)
		}
		minS, q1S, medS, q3S, maxS, meanS, sdS := "", "", "", "", "", "", ""
		if c.HasNumeric {
			minS = fmt.Sprintf("%.4g", c.MinNum)
			q1S = fmt.Sprintf("%.4g", c.Q1)
			medS = fmt.Sprintf("%.4g", c.Median)
			q3S = fmt.Sprintf("%.4g", c.Q3)
			maxS = fmt.Sprintf("%.4g", c.MaxNum)
			meanS = fmt.Sprintf("%.4g", c.Mean)
			sdS = fmt.Sprintf("%.4g", c.StdDev)
		}
		_ = w.Write([]string{
			c.ColumnName,
			c.InferredKind,
			strconv.Itoa(c.TotalRows),
			strconv.Itoa(c.ValidNonEmptyCount),
			strconv.Itoa(c.NullCount),
			strconv.Itoa(c.EmptyStringCount),
			strconv.Itoa(c.WhitespaceOnlyCount),
			fmt.Sprintf("%.2f", c.FillRatePercent),
			fmt.Sprintf("%.2f", c.NullRatePercent),
			strconv.Itoa(c.DistinctCount),
			fmt.Sprintf("%.2f", c.CardinalityPercent),
			minS, q1S, medS, q3S, maxS, meanS, sdS,
			strconv.Itoa(c.LowOutlierCount + c.HighOutlierCount),
			strings.Join(alerts, ";"),
		})
	}
	w.Flush()
	return buf.String()
}

func compareDatasetProfilesDTO(left, right DatasetProfileReportDTO) DatasetProfileDiffDTO {
	leftMap := make(map[string]ColumnProfileDTO, len(left.Columns))
	rightMap := make(map[string]ColumnProfileDTO, len(right.Columns))
	order := make([]string, 0, len(left.Columns)+len(right.Columns))
	seen := make(map[string]bool)

	for _, c := range left.Columns {
		key := strings.ToLower(c.ColumnName)
		leftMap[key] = c
		if !seen[key] {
			seen[key] = true
			order = append(order, key)
		}
	}
	for _, c := range right.Columns {
		key := strings.ToLower(c.ColumnName)
		rightMap[key] = c
		if !seen[key] {
			seen[key] = true
			order = append(order, key)
		}
	}

	diff := DatasetProfileDiffDTO{
		LeftTitle:  left.Title,
		RightTitle: right.Title,
		LeftRows:   left.SampledRows,
		RightRows:  right.SampledRows,
		Columns:    make([]ColumnDriftDTO, 0, len(order)),
	}

	for _, key := range order {
		lc, hasL := leftMap[key]
		rc, hasR := rightMap[key]
		var cd ColumnDriftDTO
		if hasL && !hasR {
			cd = ColumnDriftDTO{
				ColumnName:       lc.ColumnName,
				DriftKind:        "removed",
				SignificantDrift: true,
				LeftFillRate:     lc.FillRatePercent,
				LeftDistinct:     lc.DistinctCount,
				LeftCardinality:  lc.CardinalityPercent,
				Summary:          "右侧数据集中缺失该列",
			}
			diff.RemovedCount++
		} else if !hasL && hasR {
			cd = ColumnDriftDTO{
				ColumnName:       rc.ColumnName,
				DriftKind:        "added",
				SignificantDrift: true,
				RightFillRate:    rc.FillRatePercent,
				RightDistinct:    rc.DistinctCount,
				RightCardinality: rc.CardinalityPercent,
				Summary:          "右侧数据集中新增该列",
			}
			diff.AddedCount++
		} else {
			cd = ColumnDriftDTO{
				ColumnName:       lc.ColumnName,
				DriftKind:        "unchanged",
				LeftFillRate:     lc.FillRatePercent,
				RightFillRate:    rc.FillRatePercent,
				FillRateDelta:    round2(rc.FillRatePercent - lc.FillRatePercent),
				LeftDistinct:     lc.DistinctCount,
				RightDistinct:    rc.DistinctCount,
				LeftCardinality:  lc.CardinalityPercent,
				RightCardinality: rc.CardinalityPercent,
				CardinalityDelta: round2(rc.CardinalityPercent - lc.CardinalityPercent),
			}
			if len(lc.TopValues) > 0 {
				cd.LeftTop1 = lc.TopValues[0].Value
			}
			if len(rc.TopValues) > 0 {
				cd.RightTop1 = rc.TopValues[0].Value
			}
			cd.TopValueChanged = cd.LeftTop1 != cd.RightTop1
			var reasons []string
			if math.Abs(cd.FillRateDelta) >= 5.0 {
				reasons = append(reasons, fmt.Sprintf("完整率变化 %+.1f%%", cd.FillRateDelta))
			}
			if math.Abs(cd.CardinalityDelta) >= 10.0 {
				reasons = append(reasons, fmt.Sprintf("基数变化 %+.1f%%", cd.CardinalityDelta))
			}
			if lc.HasNumeric && rc.HasNumeric {
				cd.HasNumericMean = true
				cd.LeftMean = lc.Mean
				cd.RightMean = rc.Mean
				if lc.Mean != 0 {
					cd.MeanDeltaPercent = round2((rc.Mean - lc.Mean) * 100.0 / math.Abs(lc.Mean))
					if math.Abs(cd.MeanDeltaPercent) >= 15.0 {
						reasons = append(reasons, fmt.Sprintf("均值变化 %+.1f%%", cd.MeanDeltaPercent))
					}
				} else if rc.Mean != 0 {
					cd.MeanDeltaPercent = 100.0
					reasons = append(reasons, "均值由 0 变为非 0")
				}
			}
			if cd.TopValueChanged {
				reasons = append(reasons, fmt.Sprintf("Top1 由 %q 变为 %q", cd.LeftTop1, cd.RightTop1))
			}
			if len(reasons) > 0 {
				cd.DriftKind = "drifted"
				cd.SignificantDrift = true
				cd.Summary = strings.Join(reasons, "；")
				diff.DriftedCount++
			} else {
				cd.Summary = "分布稳定"
			}
		}
		diff.Columns = append(diff.Columns, cd)
	}

	var md strings.Builder
	fmt.Fprintf(&md, "# 数据集分布漂移报告\n\n")
	fmt.Fprintf(&md, "- 基线: **%s** (%d 行) vs 当前: **%s** (%d 行)\n", diff.LeftTitle, diff.LeftRows, diff.RightTitle, diff.RightRows)
	fmt.Fprintf(&md, "- 漂移列: **%d** | 新增列: **%d** | 移除列: **%d**\n\n", diff.DriftedCount, diff.AddedCount, diff.RemovedCount)
	md.WriteString("| 列名 | 状态 | 完整率Δ% | 基数Δ% | 均值Δ% | Top1 变化 | 说明 |\n")
	md.WriteString("| --- | --- | --- | --- | --- | --- | --- |\n")
	for _, c := range diff.Columns {
		meanDelta := "-"
		if c.HasNumericMean {
			meanDelta = fmt.Sprintf("%+.2f", c.MeanDeltaPercent)
		}
		topShift := "-"
		if c.TopValueChanged {
			topShift = fmt.Sprintf("%s → %s", c.LeftTop1, c.RightTop1)
		}
		fmt.Fprintf(&md, "| %s | %s | %+.2f | %+.2f | %s | %s | %s |\n",
			c.ColumnName, c.DriftKind, c.FillRateDelta, c.CardinalityDelta, meanDelta, topShift, c.Summary)
	}
	diff.Markdown = md.String()
	return diff
}
