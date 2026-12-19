package httpapi

import (
	"bytes"
	"context"
	"encoding/json"
	"fmt"
	"io"
	"net/http"
	"strings"
	"time"

	"github.com/quesail/quesail/services/web-api/internal/rbac"
)

var aiAgentAllowedTools = map[string]bool{
	"quesail_search":       true,
	"quesail_table_detail": true,
	"quesail_dependencies": true,
	"quesail_sample":       true,
	"quesail_explain":      true,
	"quesail_query":        true,
}

func aiAgentOpenAITools() []map[string]any {
	out := make([]map[string]any, 0, 7)
	for _, spec := range mcpToolCatalog {
		if !aiAgentAllowedTools[spec.Name] {
			continue
		}
		out = append(out, map[string]any{
			"type": "function",
			"function": map[string]any{
				"name":        spec.Name,
				"description": spec.Description,
				"parameters":  spec.InputSchema,
			},
		})
	}
	out = append(out, map[string]any{
		"type": "function",
		"function": map[string]any{
			"name":        "propose_sql_change",
			"description": "当需要执行 DML/DDL 变更时调用此工具生成人工确认卡片（绝不直接修改数据库）。",
			"parameters": objSchema(map[string]any{
				"title":  map[string]any{"type": "string"},
				"sql":    map[string]any{"type": "string"},
				"reason": map[string]any{"type": "string"},
			}, "title", "sql"),
		},
	})
	return out
}

func aiAgentAnthropicTools() []map[string]any {
	out := make([]map[string]any, 0, 7)
	for _, spec := range mcpToolCatalog {
		if !aiAgentAllowedTools[spec.Name] {
			continue
		}
		out = append(out, map[string]any{
			"name":         spec.Name,
			"description":  spec.Description,
			"input_schema": spec.InputSchema,
		})
	}
	out = append(out, map[string]any{
		"name":        "propose_sql_change",
		"description": "当需要执行 DML/DDL 变更时调用此工具生成人工确认卡片（绝不直接修改数据库）。",
		"input_schema": objSchema(map[string]any{
			"title":  map[string]any{"type": "string"},
			"sql":    map[string]any{"type": "string"},
			"reason": map[string]any{"type": "string"},
		}, "title", "sql"),
	})
	return out
}

type agentToolCall struct {
	ID   string
	Name string
	Args map[string]any
}

func (s *Server) callOpenAIAgentRound(
	ctx context.Context,
	prof AIModelProfile,
	apiKey string,
	customHeaders map[string]string,
	messages []map[string]any,
	tools []map[string]any,
) (content string, calls []agentToolCall, rawMsg map[string]any, err error) {
	endpoint := normalizeLLMRequestURL(prof.BaseURL, "chat_completions")
	payload := map[string]any{
		"model":    firstString(prof.Model, "gpt-4o-mini"),
		"messages": messages,
		"tools":    tools,
	}
	maxTok := prof.OutputTokens
	if effort := strings.TrimSpace(prof.ReasoningEffort); effort != "" {
		payload["reasoning_effort"] = effort
		if maxTok > 0 && maxTok < 8192 {
			maxTok = 8192
		}
	} else {
		payload["temperature"] = prof.Temperature
	}
	if maxTok > 0 {
		payload["max_tokens"] = maxTok
	}
	b, _ := json.Marshal(payload)
	req, err := http.NewRequestWithContext(ctx, http.MethodPost, endpoint, bytes.NewReader(b))
	if err != nil {
		return "", nil, nil, err
	}
	applyLLMHeaders(req, "chat_completions", apiKey, prof.SendAPIKey, customHeaders)
	resp, err := buildLLMHTTPClient(prof.ProxyURL, 40*time.Second).Do(req)
	if err != nil {
		return "", nil, nil, err
	}
	defer resp.Body.Close()
	body, _ := io.ReadAll(io.LimitReader(resp.Body, 1024*1024))
	if resp.StatusCode < 200 || resp.StatusCode >= 300 {
		return "", nil, nil, &llmHTTPError{StatusCode: resp.StatusCode, Body: string(body)}
	}
	var parsed struct {
		Choices []struct {
			Message struct {
				Role      string `json:"role"`
				Content   string `json:"content"`
				ToolCalls []struct {
					ID       string `json:"id"`
					Type     string `json:"type"`
					Function struct {
						Name      string `json:"name"`
						Arguments string `json:"arguments"`
					} `json:"function"`
				} `json:"tool_calls"`
			} `json:"message"`
		} `json:"choices"`
	}
	if err := json.Unmarshal(body, &parsed); err != nil || len(parsed.Choices) == 0 {
		return "", nil, nil, fmt.Errorf("解析 Agent 响应失败")
	}
	msg := parsed.Choices[0].Message
	rawToolCalls := make([]map[string]any, 0, len(msg.ToolCalls))
	for _, tc := range msg.ToolCalls {
		args := map[string]any{}
		if strings.TrimSpace(tc.Function.Arguments) != "" {
			_ = json.Unmarshal([]byte(tc.Function.Arguments), &args)
		}
		calls = append(calls, agentToolCall{ID: tc.ID, Name: tc.Function.Name, Args: args})
		rawToolCalls = append(rawToolCalls, map[string]any{
			"id": tc.ID, "type": "function",
			"function": map[string]any{"name": tc.Function.Name, "arguments": tc.Function.Arguments},
		})
	}
	rawMsg = map[string]any{"role": "assistant", "content": msg.Content}
	if len(rawToolCalls) > 0 {
		rawMsg["tool_calls"] = rawToolCalls
	}
	return msg.Content, calls, rawMsg, nil
}

func (s *Server) callAnthropicAgentRound(
	ctx context.Context,
	prof AIModelProfile,
	apiKey string,
	customHeaders map[string]string,
	sysPrompt string,
	messages []map[string]any,
	tools []map[string]any,
) (content string, calls []agentToolCall, rawBlocks []map[string]any, err error) {
	endpoint := normalizeLLMRequestURL(prof.BaseURL, "anthropic_messages")
	maxTok := prof.OutputTokens
	if maxTok <= 0 {
		maxTok = 1024
	}
	payload := map[string]any{
		"model":      firstString(prof.Model, "claude-sonnet-4"),
		"max_tokens": maxTok,
		"system":     sysPrompt,
		"messages":   messages,
		"tools":      tools,
	}
	b, _ := json.Marshal(payload)
	req, err := http.NewRequestWithContext(ctx, http.MethodPost, endpoint, bytes.NewReader(b))
	if err != nil {
		return "", nil, nil, err
	}
	applyLLMHeaders(req, "anthropic_messages", apiKey, prof.SendAPIKey, customHeaders)
	resp, err := buildLLMHTTPClient(prof.ProxyURL, 40*time.Second).Do(req)
	if err != nil {
		return "", nil, nil, err
	}
	defer resp.Body.Close()
	body, _ := io.ReadAll(io.LimitReader(resp.Body, 1024*1024))
	if resp.StatusCode < 200 || resp.StatusCode >= 300 {
		return "", nil, nil, &llmHTTPError{StatusCode: resp.StatusCode, Body: string(body)}
	}
	var parsed struct {
		Content []map[string]any `json:"content"`
	}
	if err := json.Unmarshal(body, &parsed); err != nil {
		return "", nil, nil, err
	}
	var textParts []string
	for _, blk := range parsed.Content {
		t, _ := blk["type"].(string)
		if t == "text" {
			if txt, ok := blk["text"].(string); ok && txt != "" {
				textParts = append(textParts, txt)
			}
		} else if t == "tool_use" {
			id, _ := blk["id"].(string)
			name, _ := blk["name"].(string)
			input, _ := blk["input"].(map[string]any)
			if input == nil {
				input = map[string]any{}
			}
			calls = append(calls, agentToolCall{ID: id, Name: name, Args: input})
		}
	}
	return strings.Join(textParts, "\n"), calls, parsed.Content, nil
}

func (s *Server) handleAIAgentStream(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	prep, errStatus, errCode, errMsg := s.prepareAIChatExecution(r, p)
	if errStatus != 0 {
		writeError(w, errStatus, errCode, errMsg)
		return
	}
	w.Header().Set("Content-Type", "text/event-stream; charset=utf-8")
	w.Header().Set("Cache-Control", "no-cache")
	w.Header().Set("Connection", "keep-alive")
	w.Header().Set("X-Accel-Buffering", "no")
	flusher, _ := w.(http.Flusher)

	pol := s.loadMCPPolicy(r.Context())
	authCtx := mcpAuthContext{principal: p}
	stepIndex := 0
	execReadTool := func(name string, args map[string]any) (map[string]any, bool) {
		if prep.asset != nil && name != "propose_sql_change" {
			if _, ok := args["connection"]; !ok {
				args["connection"] = prep.asset.ID
			}
			if _, ok := args["database"]; !ok && prep.req.Database != "" {
				args["database"] = prep.req.Database
			}
		}
		if name == "propose_sql_change" {
			writeSSEEvent(w, flusher, "proposal", map[string]any{
				"title":    firstString(mcpArgStr(args, "title"), "AI 建议变更"),
				"sql":      mcpArgStr(args, "sql"),
				"reason":   mcpArgStr(args, "reason"),
				"assetId":  prep.req.AssetID,
				"database": prep.req.Database,
				"schema":   prep.req.Schema,
			})
			stepIndex++
			writeSSEEvent(w, flusher, "step", map[string]any{
				"stepIndex": stepIndex, "tool": name, "args": args, "ok": true,
				"summary": "已生成变更审批确认卡片", "elapsedMs": 1,
			})
			return map[string]any{"ok": true, "message": "已向用户展示变更确认卡片，等待人工审批"}, false
		}
		if !aiAgentAllowedTools[name] {
			return map[string]any{"ok": false, "error": "Agent 模式仅允许调用只读探查工具"}, true
		}
		t0 := time.Now()
		res, isErr := s.executeMCPTool(r, authCtx, pol, "ai-agent", name, args)
		stepIndex++
		summary := "调用成功"
		if isErr {
			summary = firstString(fmt.Sprint(res["error"]), "调用失败")
		} else if cnt, ok := res["rowCount"]; ok {
			summary = fmt.Sprintf("返回 %v 行", cnt)
		} else if cnt, ok := res["count"]; ok {
			summary = fmt.Sprintf("命中 %v 项", cnt)
		}
		writeSSEEvent(w, flusher, "step", map[string]any{
			"stepIndex": stepIndex, "tool": name, "args": args, "ok": !isErr,
			"summary": truncateStr(summary, 160), "elapsedMs": time.Since(t0).Milliseconds(),
		})
		return res, isErr
	}

	if prof, ok := s.resolveUsableAIModel(r.Context(), p, prep.req.ModelID); ok && prof.BaseURL != "" && (prof.APIStyle == "chat_completions" || prof.APIStyle == "anthropic_messages") {
		hasModelOverride := strings.TrimSpace(prep.req.ModelName) != ""
		prof = applyAIRuntimeOverrides(prof, prep.req.ModelName, prep.req.ReasoningEffort)
		providerName := formatAIProviderLabel(prof, hasModelOverride)
		writeSSEEvent(w, flusher, "meta", map[string]any{"provider": providerName, "modelId": prof.ID, "context": prep.ctxMeta})
		var apiKey string
		if prof.APIKeyEnc != "" {
			if dec, err := s.vault.Decrypt(prof.APIKeyEnc); err == nil {
				apiKey = string(dec)
			}
		}
		customH := s.decryptModelCustomHeaders(prof)
		agentSys := prep.sysPrompt + "\n你现在处于 Agent 自主探查模式：可调用只读工具（搜索表、查看结构、依赖血缘、抽样数据、EXPLAIN、只读查询）验证后再输出结论；涉及 DML/DDL 变更必须调用 propose_sql_change 生成确认卡。"

		if prof.APIStyle == "anthropic_messages" {
			msgs := make([]map[string]any, 0, len(prep.messages)+8)
			for _, m := range prep.messages {
				msgs = append(msgs, map[string]any{"role": m["role"], "content": m["content"]})
			}
			tools := aiAgentAnthropicTools()
			finalText := ""
			for round := 0; round < 5; round++ {
				txt, calls, rawBlocks, err := s.callAnthropicAgentRound(r.Context(), prof, apiKey, customH, agentSys, msgs, tools)
				if err != nil {
					if finalText == "" {
						finalText = "Agent 调用远端模型失败：" + err.Error()
					}
					break
				}
				if txt != "" {
					finalText = txt
					writeSSEEvent(w, flusher, "delta", map[string]any{"text": txt})
				}
				if len(calls) == 0 {
					break
				}
				msgs = append(msgs, map[string]any{"role": "assistant", "content": rawBlocks})
				toolResults := make([]map[string]any, 0, len(calls))
				for _, c := range calls {
					res, isErr := execReadTool(c.Name, c.Args)
					rawRes, _ := json.Marshal(res)
					toolResults = append(toolResults, map[string]any{
						"type": "tool_result", "tool_use_id": c.ID, "is_error": isErr, "content": truncateStr(string(rawRes), 4000),
					})
				}
				msgs = append(msgs, map[string]any{"role": "user", "content": toolResults})
			}
			s.recordAIChatAudit(r.Context(), p, prep, prof.ID, providerName, "ok", "", finalText)
			writeSSEEvent(w, flusher, "done", map[string]any{"reply": finalText, "suggestedSql": extractSQLBlock(finalText), "provider": providerName, "modelId": prof.ID, "context": prep.ctxMeta})
			return
		}

		// OpenAI Chat Completions Tool Calling Loop
		msgs := make([]map[string]any, 0, len(prep.messages)+8)
		msgs = append(msgs, map[string]any{"role": "system", "content": agentSys})
		for _, m := range prep.messages {
			msgs = append(msgs, map[string]any{"role": m["role"], "content": m["content"]})
		}
		tools := aiAgentOpenAITools()
		finalText := ""
		for round := 0; round < 5; round++ {
			txt, calls, rawMsg, err := s.callOpenAIAgentRound(r.Context(), prof, apiKey, customH, msgs, tools)
			if err != nil {
				if finalText == "" {
					finalText = "Agent 调用远端模型失败：" + err.Error()
				}
				break
			}
			if txt != "" {
				finalText = txt
				writeSSEEvent(w, flusher, "delta", map[string]any{"text": txt})
			}
			if len(calls) == 0 {
				break
			}
			msgs = append(msgs, rawMsg)
			for _, c := range calls {
				res, _ := execReadTool(c.Name, c.Args)
				rawRes, _ := json.Marshal(res)
				msgs = append(msgs, map[string]any{
					"role": "tool", "tool_call_id": c.ID, "content": truncateStr(string(rawRes), 4000),
				})
			}
		}
		s.recordAIChatAudit(r.Context(), p, prep, prof.ID, providerName, "ok", "", finalText)
		writeSSEEvent(w, flusher, "done", map[string]any{"reply": finalText, "suggestedSql": extractSQLBlock(finalText), "provider": providerName, "modelId": prof.ID, "context": prep.ctxMeta})
		return
	}

	// Built-in Agent fallback: run real read-only probe(s) before synthesizing answer.
	writeSSEEvent(w, flusher, "meta", map[string]any{"provider": "quesail-builtin-agent", "context": prep.ctxMeta})
	if prep.asset != nil {
		if isReadOnlySQLPrefix(prep.req.CurrentSQL) {
			execReadTool("quesail_explain", map[string]any{"sql": prep.req.CurrentSQL})
		} else {
			kw := "id"
			if fields := strings.Fields(prep.req.Prompt); len(fields) > 0 {
				kw = fields[0]
			}
			execReadTool("quesail_search", map[string]any{"keyword": kw})
		}
	}
	reply, suggestedSQL := buildLocalCopilotReply(prep.req.Mode, prep.ctxMeta.Dialect, prep.req.Prompt, prep.req.CurrentSQL, prep.req.ErrorText, prep.enrichedSummary, prep.enrichedExplain)
	if isWriteStatement(suggestedSQL) || isDDLStatement(suggestedSQL) {
		execReadTool("propose_sql_change", map[string]any{
			"title": "Agent 建议变更", "sql": suggestedSQL, "reason": prep.req.Prompt,
		})
	}
	writeSSEEvent(w, flusher, "delta", map[string]any{"text": reply})
	s.recordAIChatAudit(r.Context(), p, prep, "", "quesail-builtin-agent", "builtin", "", reply)
	writeSSEEvent(w, flusher, "done", map[string]any{"reply": reply, "suggestedSql": suggestedSQL, "provider": "quesail-builtin-agent", "context": prep.ctxMeta})
}
