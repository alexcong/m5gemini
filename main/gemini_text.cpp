#include "gemini_text.h"

#include <string>
#include <vector>
#include <memory>
#include <algorithm>
#include <string.h>
#include <stdio.h>
#include <errno.h>
#include "esp_log.h"
#include "esp_http_client.h"
#include "esp_crt_bundle.h"
#include "cJSON.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"

static const char* TAG = "gemini_text";

static constexpr size_t MAX_SSE_LINE_BYTES       = 131072;  // 128 KB cap on single SSE line
static constexpr size_t MAX_CODE_OUT_DISPLAY     = 6144;    // Per-block display cap for code output
static constexpr size_t MAX_HISTORY_PARTS_BYTES  = 16384;   // Cap stored structured parts per model turn
static constexpr size_t MAX_HISTORY_CODE_OUT     = 4096;    // Cap stored code output per block in history
static constexpr int    MAX_HEADER_IDLE_WAITS    = 80;      // 80 * 1.5s = ~120s for Neon high thinking / Search
static constexpr int    MAX_STREAM_IDLE_WAITS    = 240;     // 240 * 0.5s = ~120s silent thinking tolerance

struct ChatTurn {
    std::string role;                       // "user" or "model"
    std::string text;                       // Fallback plain text (used for user turns)
    std::vector<std::string> raw_parts_json; // Structured model parts (text, code, output, thoughtSignature)
};

struct TextRequestJob {
    uint32_t req_id = 0;
    std::string model_id;
    std::string thinking_level;
    std::string api_key;
    std::string system_instruction;
    std::string prompt;
    bool enable_google_search  = true;
    bool enable_url_context    = true;
    bool enable_code_execution = true;
};

static gemini_text_cb_t s_cb = nullptr;
static void* s_cb_arg = nullptr;
static SemaphoreHandle_t s_mutex = nullptr;
static std::vector<ChatTurn> s_history;
static uint32_t s_history_gen = 0;
static uint32_t s_next_req_id = 0;
static volatile uint32_t s_active_req_id = 0;
static volatile uint32_t s_cancel_req_id = 0;

static std::string trim_whitespace(const char* s)
{
    if (!s) return "";
    std::string out(s);
    size_t start = out.find_first_not_of(" \t\r\n");
    if (start == std::string::npos) return "";
    size_t end = out.find_last_not_of(" \t\r\n");
    return out.substr(start, end - start + 1);
}

static bool is_req_cancelled(uint32_t req_id)
{
    return req_id != 0 && s_cancel_req_id == req_id;
}

static void release_req_owner(uint32_t req_id)
{
    if (!s_mutex || req_id == 0) return;
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    if (s_active_req_id == req_id) {
        s_active_req_id = 0;
    }
    xSemaphoreGive(s_mutex);
}

static void emit(uint32_t req_id, gemini_text_evt_type_t evt, const char* text)
{
    if (s_cb) {
        s_cb(req_id, evt, text ? text : "", s_cb_arg);
    }
}

struct StreamCtx {
    uint32_t req_id = 0;
    std::string line_buf;
    bool line_overflow = false;
    std::string full_reply;
    std::string display_reply;
    std::string pending_plain_text;          // Coalesces consecutive plain text parts for structured history
    std::vector<std::string> history_parts;  // Serialized non-thought JSON part objects
    size_t history_parts_bytes = 0;
    std::string err_body;
    std::string finish_reason;
    std::string block_reason;
    std::vector<std::string> sources;
    std::vector<std::string> fetched_urls;
    int status_code = 0;
    bool notified_thinking = false;
    bool has_stream_error = false;
};

static void add_unique(std::vector<std::string>& vec, const char* item, size_t max_items)
{
    if (!item || !item[0] || vec.size() >= max_items) return;
    std::string s(item);
    if (std::find(vec.begin(), vec.end(), s) == vec.end()) {
        vec.push_back(std::move(s));
    }
}

static std::string utf8_prefix_safe(const char* s, size_t max_bytes)
{
    if (!s || max_bytes == 0) return "";
    size_t len = strnlen(s, max_bytes);
    if (s[len] != '\0' && len > 0) {
        while (len > 0 && (static_cast<unsigned char>(s[len]) & 0xC0) == 0x80) {
            len--;
        }
    }
    return std::string(s, len);
}

static bool push_history_part_json(StreamCtx* ctx, const std::string& json_part)
{
    if (json_part.empty()) return true;
    if (ctx->history_parts_bytes + json_part.size() > MAX_HISTORY_PARTS_BYTES) return false;
    ctx->history_parts_bytes += json_part.size();
    ctx->history_parts.push_back(json_part);
    return true;
}

static void flush_pending_plain_text(StreamCtx* ctx)
{
    if (ctx->pending_plain_text.empty()) return;
    std::string text = ctx->pending_plain_text;
    ctx->pending_plain_text.clear();

    // Ensure final text part fits within remaining history budget (UTF-8 safe) instead of dropping it
    size_t budget = (MAX_HISTORY_PARTS_BYTES > ctx->history_parts_bytes + 32)
                        ? (MAX_HISTORY_PARTS_BYTES - ctx->history_parts_bytes - 32)
                        : 0;
    if (budget == 0) {
        // Reclaim budget by keeping fallback text if structured parts already filled the cap
        ctx->history_parts.clear();
        ctx->history_parts_bytes = 0;
        return;
    }
    if (text.size() > budget) {
        text = utf8_prefix_safe(text.c_str(), budget);
    }
    if (text.empty()) return;

    cJSON* p = cJSON_CreateObject();
    if (p) {
        cJSON_AddStringToObject(p, "text", text.c_str());
        char* s = cJSON_PrintUnformatted(p);
        if (s) {
            if (!push_history_part_json(ctx, s)) {
                // JSON escaping expanded past budget; halve and retry once
                std::string shorter = utf8_prefix_safe(text.c_str(), budget / 2);
                cJSON_ReplaceItemInObject(p, "text", cJSON_CreateString(shorter.c_str()));
                cJSON_free(s);
                s = cJSON_PrintUnformatted(p);
                if (s) push_history_part_json(ctx, s);
            }
            if (s) cJSON_free(s);
        }
        cJSON_Delete(p);
    }
}

static void record_structured_part(StreamCtx* ctx, cJSON* part)
{
    if (!part || !cJSON_IsObject(part)) return;

    cJSON* text_obj = cJSON_GetObjectItem(part, "text");
    cJSON* exec_code = cJSON_GetObjectItem(part, "executableCode");
    cJSON* exec_res = cJSON_GetObjectItem(part, "codeExecutionResult");
    cJSON* sig = cJSON_GetObjectItem(part, "thoughtSignature");

    // Plain text part without code/signature: coalesce into a single text part
    if (cJSON_IsString(text_obj) && text_obj->valuestring && !exec_code && !exec_res && !sig) {
        size_t add_len = strlen(text_obj->valuestring);
        if (ctx->pending_plain_text.size() + add_len <= MAX_HISTORY_PARTS_BYTES) {
            ctx->pending_plain_text.append(text_obj->valuestring);
        } else if (ctx->pending_plain_text.size() < MAX_HISTORY_PARTS_BYTES) {
            size_t rem = MAX_HISTORY_PARTS_BYTES - ctx->pending_plain_text.size();
            ctx->pending_plain_text.append(utf8_prefix_safe(text_obj->valuestring, rem));
        }
        return;
    }

    flush_pending_plain_text(ctx);

    // Clone part with a UTF-8 safe size cap on codeExecutionResult.output so follow-up bodies stay valid
    cJSON* copy = cJSON_Duplicate(part, true);
    if (!copy) return;

    cJSON* copy_res = cJSON_GetObjectItem(copy, "codeExecutionResult");
    if (cJSON_IsObject(copy_res)) {
        cJSON* out = cJSON_GetObjectItem(copy_res, "output");
        if (cJSON_IsString(out) && out->valuestring && strlen(out->valuestring) > MAX_HISTORY_CODE_OUT) {
            std::string trunc = utf8_prefix_safe(out->valuestring, MAX_HISTORY_CODE_OUT);
            trunc += "\n... [truncated]";
            cJSON_ReplaceItemInObject(copy_res, "output", cJSON_CreateString(trunc.c_str()));
        }
    }

    char* printed = cJSON_PrintUnformatted(copy);
    if (printed) {
        push_history_part_json(ctx, printed);
        cJSON_free(printed);
    }
    cJSON_Delete(copy);
}

static void process_sse_line(StreamCtx* ctx, const std::string& line)
{
    if (is_req_cancelled(ctx->req_id)) return;
    if (line.rfind("data:", 0) != 0) return;

    const char* json_str = line.c_str() + 5;
    while (*json_str == ' ' || *json_str == '\t') json_str++;
    if (*json_str == '\0' || strcmp(json_str, "[DONE]") == 0) return;

    cJSON* root = cJSON_Parse(json_str);
    if (!root) return;

    // Check prompt-level safety/policy block
    cJSON* pf = cJSON_GetObjectItem(root, "promptFeedback");
    if (cJSON_IsObject(pf)) {
        cJSON* br = cJSON_GetObjectItem(pf, "blockReason");
        if (cJSON_IsString(br) && br->valuestring && br->valuestring[0]) {
            ctx->block_reason = br->valuestring;
        }
    }

    cJSON* candidates = cJSON_GetObjectItem(root, "candidates");
    if (cJSON_IsArray(candidates) && cJSON_GetArraySize(candidates) > 0) {
        cJSON* cand = cJSON_GetArrayItem(candidates, 0);

        cJSON* fr = cJSON_GetObjectItem(cand, "finishReason");
        if (cJSON_IsString(fr) && fr->valuestring && fr->valuestring[0]) {
            ctx->finish_reason = fr->valuestring;
        }

        cJSON* content = cJSON_GetObjectItem(cand, "content");
        cJSON* parts = content ? cJSON_GetObjectItem(content, "parts") : nullptr;
        if (cJSON_IsArray(parts)) {
            int n = cJSON_GetArraySize(parts);
            for (int i = 0; i < n; ++i) {
                cJSON* part = cJSON_GetArrayItem(parts, i);
                if (!part) continue;
                cJSON* thought = cJSON_GetObjectItem(part, "thought");
                if (cJSON_IsBool(thought) && cJSON_IsTrue(thought)) {
                    if (!ctx->notified_thinking) {
                        ctx->notified_thinking = true;
                        emit(ctx->req_id, GEMINI_TEXT_EVT_THINKING, "Thinking...");
                    }
                    continue;
                }

                bool has_replayable = false;

                // Code execution: generated code block
                cJSON* exec_code = cJSON_GetObjectItem(part, "executableCode");
                if (cJSON_IsObject(exec_code)) {
                    cJSON* lang = cJSON_GetObjectItem(exec_code, "language");
                    cJSON* code = cJSON_GetObjectItem(exec_code, "code");
                    if (cJSON_IsString(code) && code->valuestring && code->valuestring[0]) {
                        has_replayable = true;
                        std::string blk = "\n[Code";
                        if (cJSON_IsString(lang) && lang->valuestring && lang->valuestring[0]) {
                            blk += " (";
                            blk += lang->valuestring;
                            blk += ")";
                        }
                        blk += "]\n";
                        blk += code->valuestring;
                        if (blk.back() != '\n') blk.push_back('\n');
                        ctx->display_reply.append(blk);
                        emit(ctx->req_id, GEMINI_TEXT_EVT_DELTA, blk.c_str());
                    }
                }

                // Code execution: execution output
                cJSON* exec_res = cJSON_GetObjectItem(part, "codeExecutionResult");
                if (cJSON_IsObject(exec_res)) {
                    cJSON* out = cJSON_GetObjectItem(exec_res, "output");
                    cJSON* outcome = cJSON_GetObjectItem(exec_res, "outcome");
                    if (cJSON_IsString(out) && out->valuestring && out->valuestring[0]) {
                        has_replayable = true;
                        std::string blk = "[Output";
                        if (cJSON_IsString(outcome) && outcome->valuestring &&
                            strcmp(outcome->valuestring, "OUTCOME_OK") != 0) {
                            blk += " - ";
                            blk += outcome->valuestring;
                        }
                        blk += "]\n";
                        size_t out_len = strlen(out->valuestring);
                        if (out_len > MAX_CODE_OUT_DISPLAY) {
                            blk += utf8_prefix_safe(out->valuestring, MAX_CODE_OUT_DISPLAY);
                            blk += "\n... [output truncated]\n\n";
                        } else {
                            blk += out->valuestring;
                            if (blk.back() != '\n') blk.push_back('\n');
                            blk.push_back('\n');
                        }
                        ctx->display_reply.append(blk);
                        emit(ctx->req_id, GEMINI_TEXT_EVT_DELTA, blk.c_str());
                    }
                }

                // Standard text response
                cJSON* text = cJSON_GetObjectItem(part, "text");
                if (cJSON_IsString(text) && text->valuestring && text->valuestring[0] != '\0') {
                    has_replayable = true;
                    ctx->full_reply.append(text->valuestring);
                    ctx->display_reply.append(text->valuestring);
                    emit(ctx->req_id, GEMINI_TEXT_EVT_DELTA, text->valuestring);
                }

                // Also preserve non-thought parts that carry a thoughtSignature (even with empty text)
                cJSON* sig = cJSON_GetObjectItem(part, "thoughtSignature");
                if (cJSON_IsString(sig) && sig->valuestring && sig->valuestring[0] != '\0') {
                    has_replayable = true;
                }

                if (has_replayable) {
                    record_structured_part(ctx, part);
                }
            }
        }

        // Google Search grounding metadata
        cJSON* gm = cJSON_GetObjectItem(cand, "groundingMetadata");
        if (cJSON_IsObject(gm)) {
            cJSON* chunks = cJSON_GetObjectItem(gm, "groundingChunks");
            if (cJSON_IsArray(chunks)) {
                int cn = cJSON_GetArraySize(chunks);
                for (int i = 0; i < cn; ++i) {
                    cJSON* ch = cJSON_GetArrayItem(chunks, i);
                    cJSON* web = ch ? cJSON_GetObjectItem(ch, "web") : nullptr;
                    cJSON* title = web ? cJSON_GetObjectItem(web, "title") : nullptr;
                    if (cJSON_IsString(title) && title->valuestring) {
                        add_unique(ctx->sources, title->valuestring, 5);
                    }
                }
            }
        }

        // URL Context metadata (only list successfully retrieved URLs)
        cJSON* um = cJSON_GetObjectItem(cand, "urlContextMetadata");
        if (cJSON_IsObject(um)) {
            cJSON* meta = cJSON_GetObjectItem(um, "urlMetadata");
            if (cJSON_IsArray(meta)) {
                int un = cJSON_GetArraySize(meta);
                for (int i = 0; i < un; ++i) {
                    cJSON* item = cJSON_GetArrayItem(meta, i);
                    if (!item) continue;
                    cJSON* status = cJSON_GetObjectItem(item, "urlRetrievalStatus");
                    if (cJSON_IsString(status) && status->valuestring &&
                        strcmp(status->valuestring, "URL_RETRIEVAL_STATUS_SUCCESS") != 0) {
                        continue;
                    }
                    cJSON* rurl = cJSON_GetObjectItem(item, "retrievedUrl");
                    if (cJSON_IsString(rurl) && rurl->valuestring) {
                        add_unique(ctx->fetched_urls, rurl->valuestring, 4);
                    }
                }
            }
        }
    }

    cJSON* error = cJSON_GetObjectItem(root, "error");
    if (error) {
        ctx->has_stream_error = true;
        cJSON* msg = cJSON_GetObjectItem(error, "message");
        if (cJSON_IsString(msg) && msg->valuestring) {
            ctx->err_body = msg->valuestring;
        } else {
            ctx->err_body = "Stream returned an API error";
        }
    }

    cJSON_Delete(root);
}

static std::string build_request_body(const TextRequestJob& job)
{
    cJSON* root = cJSON_CreateObject();

    // Optional custom system instruction (trimmed; omitted when blank)
    if (!job.system_instruction.empty()) {
        cJSON* sys = cJSON_AddObjectToObject(root, "systemInstruction");
        cJSON* sys_parts = cJSON_AddArrayToObject(sys, "parts");
        cJSON* sys_part = cJSON_CreateObject();
        cJSON_AddStringToObject(sys_part, "text", job.system_instruction.c_str());
        cJSON_AddItemToArray(sys_parts, sys_part);
    }

    cJSON* contents = cJSON_AddArrayToObject(root, "contents");
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    for (const auto& turn : s_history) {
        cJSON* item = cJSON_CreateObject();
        cJSON_AddStringToObject(item, "role", turn.role.c_str());
        cJSON* parts = cJSON_AddArrayToObject(item, "parts");
        bool added_any = false;
        if (!turn.raw_parts_json.empty()) {
            for (const auto& pj : turn.raw_parts_json) {
                cJSON* parsed = cJSON_Parse(pj.c_str());
                if (parsed) {
                    cJSON_AddItemToArray(parts, parsed);
                    added_any = true;
                }
            }
        }
        if (!added_any) {
            cJSON* p = cJSON_CreateObject();
            cJSON_AddStringToObject(p, "text", turn.text.c_str());
            cJSON_AddItemToArray(parts, p);
        }
        cJSON_AddItemToArray(contents, item);
    }
    xSemaphoreGive(s_mutex);

    // Built-in Gemini 4 tools: Google Search Grounding, URL Context, Code Execution
    if (job.enable_google_search || job.enable_url_context || job.enable_code_execution) {
        cJSON* tools = cJSON_AddArrayToObject(root, "tools");
        if (job.enable_google_search) {
            cJSON* t = cJSON_CreateObject();
            cJSON_AddObjectToObject(t, "googleSearch");
            cJSON_AddItemToArray(tools, t);
        }
        if (job.enable_url_context) {
            cJSON* t = cJSON_CreateObject();
            cJSON_AddObjectToObject(t, "urlContext");
            cJSON_AddItemToArray(tools, t);
        }
        if (job.enable_code_execution) {
            cJSON* t = cJSON_CreateObject();
            cJSON_AddObjectToObject(t, "codeExecution");
            cJSON_AddItemToArray(tools, t);
        }
    }

    // Disable configurable safety filters across all active Gemini harm categories
    // (HARM_CATEGORY_CIVIC_INTEGRITY is deprecated and omitted to avoid HTTP 400 rejections)
    static const char* kHarmCategories[] = {
        "HARM_CATEGORY_HARASSMENT",
        "HARM_CATEGORY_HATE_SPEECH",
        "HARM_CATEGORY_SEXUALLY_EXPLICIT",
        "HARM_CATEGORY_DANGEROUS_CONTENT",
    };
    cJSON* safety = cJSON_AddArrayToObject(root, "safetySettings");
    for (const char* cat : kHarmCategories) {
        cJSON* item = cJSON_CreateObject();
        cJSON_AddStringToObject(item, "category", cat);
        cJSON_AddStringToObject(item, "threshold", "OFF");
        cJSON_AddItemToArray(safety, item);
    }

    cJSON* gen_cfg = cJSON_AddObjectToObject(root, "generationConfig");
    if (!job.thinking_level.empty()) {
        cJSON* think_cfg = cJSON_AddObjectToObject(gen_cfg, "thinkingConfig");
        cJSON_AddStringToObject(think_cfg, "thinkingLevel", job.thinking_level.c_str());
    }

    char* printed = cJSON_PrintUnformatted(root);
    std::string out = printed ? printed : "{}";
    if (printed) cJSON_free(printed);
    cJSON_Delete(root);
    return out;
}

static void rollback_user_turn_if_same_gen(uint32_t req_gen)
{
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    if (s_history_gen == req_gen && !s_history.empty() && s_history.back().role == "user") {
        s_history.pop_back();
    }
    xSemaphoreGive(s_mutex);
}

static void commit_model_turn_if_same_gen(uint32_t req_gen, const std::string& fallback_text,
                                          std::vector<std::string>&& raw_parts)
{
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    if (s_history_gen == req_gen) {
        ChatTurn turn;
        turn.role = "model";
        turn.text = fallback_text;
        turn.raw_parts_json = std::move(raw_parts);
        s_history.push_back(std::move(turn));
    }
    xSemaphoreGive(s_mutex);
}

struct ReqOwnerGuard {
    uint32_t req_id;
    ~ReqOwnerGuard() { release_req_owner(req_id); }
};

// Runs inside a normal C++ scope so all RAII objects destroy cleanly before vTaskDelete
static void run_text_request(TextRequestJob* raw_job)
{
    std::unique_ptr<TextRequestJob> job(raw_job);
    const uint32_t req_id = job->req_id;
    ReqOwnerGuard owner_guard{req_id};

    uint32_t req_gen = 0;
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    req_gen = s_history_gen;
    s_history.push_back({"user", job->prompt, {}});
    if (s_history.size() > 24) {
        s_history.erase(s_history.begin(), s_history.begin() + 2);
    }
    xSemaphoreGive(s_mutex);

    std::string body = build_request_body(*job);
    std::string url = "https://generativelanguage.googleapis.com/v1beta/models/" +
                      job->model_id + ":streamGenerateContent?alt=sse";

    StreamCtx ctx;
    ctx.req_id = req_id;
    esp_http_client_config_t cfg = {};
    cfg.url               = url.c_str();
    cfg.method            = HTTP_METHOD_POST;
    cfg.crt_bundle_attach = esp_crt_bundle_attach;
    cfg.timeout_ms        = 15000;  // Generous timeout for DNS + TLS handshake + POST write
    cfg.buffer_size       = 4096;
    cfg.buffer_size_tx    = 4096;

    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    if (!client) {
        rollback_user_turn_if_same_gen(req_gen);
        release_req_owner(req_id);
        emit(req_id, GEMINI_TEXT_EVT_ERROR, "Failed to create HTTP client");
        return;
    }

    esp_http_client_set_header(client, "Content-Type", "application/json");
    esp_http_client_set_header(client, "x-goog-api-key", job->api_key.c_str());

    ESP_LOGI(TAG, "POST %s (req=%lu, think=%s, tools=[S:%d U:%d C:%d], body=%u B)",
             url.c_str(), static_cast<unsigned long>(req_id), job->thinking_level.c_str(),
             job->enable_google_search, job->enable_url_context, job->enable_code_execution,
             static_cast<unsigned>(body.size()));

    esp_err_t err = esp_http_client_open(client, static_cast<int>(body.size()));
    int status = 0;
    bool stream_complete = false;

    if (err == ESP_OK && !is_req_cancelled(req_id)) {
        size_t written = 0;
        while (written < body.size() && !is_req_cancelled(req_id)) {
            int w = esp_http_client_write(client, body.c_str() + written, static_cast<int>(body.size() - written));
            if (w <= 0) {
                err = ESP_FAIL;
                break;
            }
            written += static_cast<size_t>(w);
        }
    }

    if (err == ESP_OK && !is_req_cancelled(req_id)) {
        // Short per-poll timeout while waiting for response headers so Cancel responds promptly
        esp_http_client_set_timeout_ms(client, 1500);
        int header_waits = 0;
        int64_t hdr_ret = -1;
        while (!is_req_cancelled(req_id) && header_waits < MAX_HEADER_IDLE_WAITS) {
            hdr_ret = esp_http_client_fetch_headers(client);
            if (hdr_ret >= 0) break;
            int e = esp_http_client_get_errno(client);
            if (hdr_ret == -ESP_ERR_HTTP_EAGAIN || e == EAGAIN || e == ETIMEDOUT) {
                header_waits++;
                continue;
            }
            ESP_LOGE(TAG, "fetch_headers failed: ret=%lld errno=%d", static_cast<long long>(hdr_ret), e);
            err = ESP_FAIL;
            break;
        }
        if (hdr_ret < 0 && err == ESP_OK && !is_req_cancelled(req_id)) {
            err = ESP_ERR_TIMEOUT;
        }
    }

    if (err == ESP_OK && !is_req_cancelled(req_id)) {
        status = esp_http_client_get_status_code(client);
        ctx.status_code = status;
        // 500 ms read poll for low-latency SSE token display and responsive Cancel
        esp_http_client_set_timeout_ms(client, 500);

        char read_buf[2048];
        int idle_timeouts = 0;
        while (!is_req_cancelled(req_id)) {
            int r = esp_http_client_read(client, read_buf, sizeof(read_buf));
            if (r > 0) {
                idle_timeouts = 0;
                if (status >= 400) {
                    if (ctx.err_body.size() < 2048) {
                        ctx.err_body.append(read_buf, static_cast<size_t>(r));
                    }
                } else {
                    for (int i = 0; i < r && !is_req_cancelled(req_id); ++i) {
                        char c = read_buf[i];
                        if (c == '\n') {
                            if (!ctx.line_overflow) {
                                if (!ctx.line_buf.empty() && ctx.line_buf.back() == '\r') {
                                    ctx.line_buf.pop_back();
                                }
                                if (!ctx.line_buf.empty()) {
                                    process_sse_line(&ctx, ctx.line_buf);
                                }
                            }
                            ctx.line_buf.clear();
                            ctx.line_overflow = false;
                        } else if (!ctx.line_overflow) {
                            if (ctx.line_buf.size() < MAX_SSE_LINE_BYTES) {
                                ctx.line_buf.push_back(c);
                            } else {
                                ESP_LOGW(TAG, "SSE line exceeded %u bytes; discarding line",
                                         static_cast<unsigned>(MAX_SSE_LINE_BYTES));
                                ctx.line_overflow = true;
                                ctx.line_buf.clear();
                            }
                        }
                    }
                }
            } else if (r == -ESP_ERR_HTTP_EAGAIN) {
                if (++idle_timeouts >= MAX_STREAM_IDLE_WAITS) {
                    err = ESP_ERR_TIMEOUT;
                    break;
                }
                continue;
            } else if (r == 0) {
                if (esp_http_client_is_complete_data_received(client)) {
                    stream_complete = true;
                    break;
                }
                int e = esp_http_client_get_errno(client);
                if (e == EAGAIN || e == ETIMEDOUT) {
                    if (++idle_timeouts >= MAX_STREAM_IDLE_WAITS) {
                        err = ESP_ERR_TIMEOUT;
                        break;
                    }
                    continue;
                }
                ESP_LOGW(TAG, "SSE stream closed early (errno=%d)", e);
                err = ESP_FAIL;
                break;
            } else {
                int e = esp_http_client_get_errno(client);
                if ((e == EAGAIN || e == ETIMEDOUT) && ++idle_timeouts < MAX_STREAM_IDLE_WAITS) {
                    continue;
                }
                ESP_LOGE(TAG, "SSE read failed: r=%d errno=%d", r, e);
                err = ESP_FAIL;
                break;
            }
        }
    }

    esp_http_client_close(client);
    esp_http_client_cleanup(client);

    if (!is_req_cancelled(req_id) && err == ESP_OK && !stream_complete && status >= 200 && status < 300) {
        err = ESP_FAIL;
    }

    if (!is_req_cancelled(req_id) && err == ESP_OK && status >= 200 && status < 300 &&
        !ctx.line_overflow && !ctx.line_buf.empty()) {
        process_sse_line(&ctx, ctx.line_buf);
    }

    flush_pending_plain_text(&ctx);

    // Append compact grounding / URL sources footer if any were used
    if (!is_req_cancelled(req_id) && err == ESP_OK && status >= 200 && status < 300 && !ctx.has_stream_error) {
        std::string footer;
        if (!ctx.sources.empty()) {
            footer += "\n\n[Google Search: ";
            for (size_t i = 0; i < ctx.sources.size(); ++i) {
                if (i > 0) footer += ", ";
                footer += ctx.sources[i];
            }
            footer += "]";
        }
        if (!ctx.fetched_urls.empty()) {
            footer += "\n[URL Context: ";
            for (size_t i = 0; i < ctx.fetched_urls.size(); ++i) {
                if (i > 0) footer += ", ";
                footer += ctx.fetched_urls[i];
            }
            footer += "]";
        }
        if (!footer.empty()) {
            emit(req_id, GEMINI_TEXT_EVT_DELTA, footer.c_str());
        }
    }

    const bool has_model_history = !ctx.history_parts.empty() || !ctx.full_reply.empty();

    if (is_req_cancelled(req_id)) {
        // On cancel, store only plain text (avoid dangling executableCode without result)
        if (!ctx.full_reply.empty()) {
            commit_model_turn_if_same_gen(req_gen, utf8_prefix_safe(ctx.full_reply.c_str(), MAX_HISTORY_PARTS_BYTES), {});
        } else {
            rollback_user_turn_if_same_gen(req_gen);
        }
        release_req_owner(req_id);
        emit(req_id, GEMINI_TEXT_EVT_DONE, "(cancelled)");
    } else if (err != ESP_OK || status < 200 || status >= 300 || ctx.has_stream_error) {
        std::string err_msg;
        if (ctx.has_stream_error && !ctx.err_body.empty()) {
            err_msg = std::string("API Error: ") + ctx.err_body;
        } else if (!ctx.err_body.empty()) {
            cJSON* eroot = cJSON_Parse(ctx.err_body.c_str());
            if (eroot) {
                cJSON* eobj = cJSON_GetObjectItem(eroot, "error");
                cJSON* emsg = eobj ? cJSON_GetObjectItem(eobj, "message") : nullptr;
                if (cJSON_IsString(emsg) && emsg->valuestring) {
                    err_msg = std::string("HTTP ") + std::to_string(status) + ": " + emsg->valuestring;
                }
                cJSON_Delete(eroot);
            }
            if (err_msg.empty()) {
                err_msg = std::string("HTTP ") + std::to_string(status) + ": " + ctx.err_body.substr(0, 220);
            }
        } else {
            err_msg = std::string("Request failed (") + esp_err_to_name(err) + ", HTTP " + std::to_string(status) + ")";
        }
        ESP_LOGE(TAG, "%s", err_msg.c_str());
        rollback_user_turn_if_same_gen(req_gen);
        release_req_owner(req_id);
        emit(req_id, GEMINI_TEXT_EVT_ERROR, err_msg.c_str());
    } else {
        if (has_model_history) {
            commit_model_turn_if_same_gen(req_gen, utf8_prefix_safe(ctx.full_reply.c_str(), MAX_HISTORY_PARTS_BYTES),
                                          std::move(ctx.history_parts));
        } else {
            rollback_user_turn_if_same_gen(req_gen);
        }

        std::string done_note;
        if (ctx.display_reply.empty()) {
            if (!ctx.block_reason.empty()) {
                done_note = std::string("(blocked: ") + ctx.block_reason + ")";
            } else if (!ctx.finish_reason.empty() && ctx.finish_reason != "STOP") {
                done_note = std::string("(stopped: ") + ctx.finish_reason + ")";
            }
        }
        release_req_owner(req_id);
        emit(req_id, GEMINI_TEXT_EVT_DONE, done_note.c_str());
    }
}

static void text_request_task(void* arg)
{
    run_text_request(static_cast<TextRequestJob*>(arg));
    vTaskDelete(nullptr);
}

esp_err_t gemini_text_init(gemini_text_cb_t cb, void* user_data)
{
    s_cb = cb;
    s_cb_arg = user_data;
    // Silence noisy IDF warning logged on every 1.5s poll timeout while waiting for thinking headers
    esp_log_level_set("HTTP_CLIENT", ESP_LOG_ERROR);
    if (!s_mutex) s_mutex = xSemaphoreCreateMutex();
    return s_mutex ? ESP_OK : ESP_ERR_NO_MEM;
}

esp_err_t gemini_text_send(const gemini_text_opts_t* opts, const char* user_prompt, uint32_t* out_req_id)
{
    if (!s_mutex) return ESP_ERR_INVALID_STATE;
    if (!opts || !opts->model_id || !opts->api_key || !opts->api_key[0] || !user_prompt || !user_prompt[0]) {
        return ESP_ERR_INVALID_ARG;
    }

    auto* job = new (std::nothrow) TextRequestJob();
    if (!job) return ESP_ERR_NO_MEM;
    job->model_id              = opts->model_id;
    job->thinking_level        = (opts->thinking_level && opts->thinking_level[0]) ? opts->thinking_level : "medium";
    job->api_key               = opts->api_key;
    job->system_instruction    = trim_whitespace(opts->system_instruction);
    job->prompt                = user_prompt;
    job->enable_google_search  = opts->enable_google_search;
    job->enable_url_context    = opts->enable_url_context;
    job->enable_code_execution = opts->enable_code_execution;

    xSemaphoreTake(s_mutex, portMAX_DELAY);
    if (s_active_req_id != 0) {
        xSemaphoreGive(s_mutex);
        delete job;
        return ESP_ERR_INVALID_STATE;
    }
    uint32_t req_id = ++s_next_req_id;
    if (req_id == 0) req_id = ++s_next_req_id;
    job->req_id     = req_id;
    s_active_req_id = req_id;
    s_cancel_req_id = 0;
    xSemaphoreGive(s_mutex);

    if (out_req_id) *out_req_id = req_id;

    BaseType_t ok = xTaskCreatePinnedToCore(text_request_task, "gemini_txt", 16384, job, 5, nullptr, 0);
    if (ok != pdPASS) {
        delete job;
        release_req_owner(req_id);
        if (out_req_id) *out_req_id = 0;
        return ESP_FAIL;
    }
    return ESP_OK;
}

void gemini_text_cancel(void)
{
    if (!s_mutex) return;
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    if (s_active_req_id != 0) {
        s_cancel_req_id = s_active_req_id;
    }
    xSemaphoreGive(s_mutex);
}

bool gemini_text_is_busy(void)
{
    return s_active_req_id != 0;
}

void gemini_text_clear_history(void)
{
    if (!s_mutex) return;
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    s_history.clear();
    s_history_gen++;
    xSemaphoreGive(s_mutex);
}
