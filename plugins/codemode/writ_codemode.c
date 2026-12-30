/* QuickJS Code Mode driver for writ.
 *
 * The shim is cooperative: JS host calls return pending Promises and record a request; Blood
 * drives writ_cm_step() -> dispatch -> writ_cm_resolve() -> writ_cm_step() until the script's
 * top-level Promise settles. This avoids C->Blood callbacks while still supporting async/await.
 */
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "quickjs.h"

#define CM_MAX_RESULT 32768u
#define CM_DEFAULT_MEM (64u * 1024u * 1024u)
#define CM_MAX_PENDING 64u

typedef struct {
    char *op;
    size_t op_len;
    char *payload;
    size_t payload_len;
    JSValue resolve;
    JSValue reject;
    int resolved;
} CmPending;

typedef struct {
    JSRuntime *rt;
    JSContext *ctx;
    JSValue promise;
    int has_promise;
    int finished; /* 0 running, 1 ok, 2 error */
    char *result;
    size_t result_len;
    CmPending pending[CM_MAX_PENDING];
    size_t pending_n;
    uint64_t deadline_ms;
    int timed_out;
    int64_t started_ms;
} CmState;

static int64_t cm_now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + (int64_t)(ts.tv_nsec / 1000000);
}

static void cm_free_result(CmState *s) {
    if (s->result) { free(s->result); s->result = NULL; }
    s->result_len = 0;
}

static void cm_set_result(CmState *s, const char *prefix, const char *body, size_t body_len, int64_t elapsed_ms) {
    cm_free_result(s);
    char head[128];
    int n = snprintf(head, sizeof(head), "%s in %lldms\n", prefix, (long long)elapsed_ms);
    if (n < 0) n = 0;
    size_t total = (size_t)n + body_len;
    if (total > CM_MAX_RESULT) {
        size_t head_keep = CM_MAX_RESULT / 2;
        size_t tail_keep = CM_MAX_RESULT - head_keep - 40;
        char *buf = malloc(CM_MAX_RESULT + 1);
        if (!buf) { s->finished = 2; return; }
        size_t p = 0;
        size_t hn = (size_t)n < head_keep ? (size_t)n : head_keep;
        memcpy(buf + p, head, hn); p += hn;
        if (head_keep > hn && body_len) {
            size_t extra = head_keep - hn;
            if (extra > body_len) extra = body_len;
            memcpy(buf + p, body, extra); p += extra;
        }
        p += (size_t)snprintf(buf + p, 48, "\n[... %zu bytes omitted ...]\n", total - head_keep - tail_keep);
        if (tail_keep > body_len) tail_keep = body_len;
        memcpy(buf + p, body + body_len - tail_keep, tail_keep); p += tail_keep;
        buf[p] = 0;
        s->result = buf; s->result_len = p;
        return;
    }
    char *buf = malloc(total + 1);
    if (!buf) { s->finished = 2; return; }
    memcpy(buf, head, (size_t)n);
    if (body_len) memcpy(buf + n, body, body_len);
    buf[total] = 0;
    s->result = buf;
    s->result_len = total;
}

static void cm_format_exception(CmState *s, JSValue exc, int64_t started) {
    int64_t elapsed = cm_now_ms() - started;
    if (s->timed_out) {
        cm_set_result(s, "Script failed", "Script error: timed out", 25, elapsed);
    } else {
        const char *msg = JS_ToCString(s->ctx, exc);
        size_t mlen = msg ? strlen(msg) : 0;
        JSValue stack = JS_GetPropertyStr(s->ctx, exc, "stack");
        const char *st = NULL;
        if (!JS_IsUndefined(stack) && !JS_IsException(stack)) st = JS_ToCString(s->ctx, stack);
        size_t slen = st ? strlen(st) : 0;
        const char *prefix = "Script error: ";
        size_t plen = strlen(prefix);
        char *body = malloc(plen + mlen + (slen ? slen + 12 : 0));
        if (body) {
            size_t p = 0;
            memcpy(body + p, prefix, plen); p += plen;
            if (msg) { memcpy(body + p, msg, mlen); p += mlen; }
            if (st && slen) { body[p++] = '\n'; memcpy(body + p, st, slen); p += slen; }
            cm_set_result(s, "Script failed", body, p, elapsed);
            free(body);
        }
        if (st) JS_FreeCString(s->ctx, st);
        if (msg) JS_FreeCString(s->ctx, msg);
        JS_FreeValue(s->ctx, stack);
    }
    JS_FreeValue(s->ctx, exc);
    s->finished = 2;
}

static int cm_interrupt(JSContext *ctx, void *opaque) {
    (void)ctx;
    CmState *s = (CmState *)opaque;
    if (s && s->deadline_ms && (uint64_t)cm_now_ms() >= s->deadline_ms) {
        s->timed_out = 1;
        return 1;
    }
    return 0;
}

static JSValue cm_host(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val;
    if (argc < 1) return JS_ThrowTypeError(ctx, "__writ_host requires op");
    JSRuntime *rt = JS_GetRuntime(ctx);
    CmState *s = (CmState *)JS_GetRuntimeOpaque(rt);
    if (!s) return JS_ThrowInternalError(ctx, "code mode state missing");
    if (s->pending_n >= CM_MAX_PENDING) return JS_ThrowInternalError(ctx, "too many pending host calls");
    size_t op_len = 0, payload_len = 0;
    const char *op = JS_ToCStringLen(ctx, &op_len, argv[0]);
    if (!op) return JS_EXCEPTION;
    const char *payload = "";
    if (argc >= 2) {
        payload = JS_ToCStringLen(ctx, &payload_len, argv[1]);
        if (!payload) { JS_FreeCString(ctx, op); return JS_EXCEPTION; }
    }
    JSValue funcs[2];
    JSValue promise = JS_NewPromiseCapability(ctx, funcs);
    if (JS_IsException(promise)) {
        JS_FreeCString(ctx, op);
        if (argc >= 2) JS_FreeCString(ctx, payload);
        return JS_EXCEPTION;
    }
    CmPending *p = &s->pending[s->pending_n++];
    p->op = malloc(op_len + 1);
    p->payload = malloc(payload_len + 1);
    if (!p->op || !p->payload) {
        free(p->op); free(p->payload);
        JS_FreeValue(ctx, funcs[0]); JS_FreeValue(ctx, funcs[1]); JS_FreeValue(ctx, promise);
        JS_FreeCString(ctx, op);
        if (argc >= 2) JS_FreeCString(ctx, payload);
        return JS_ThrowOutOfMemory(ctx);
    }
    memcpy(p->op, op, op_len); p->op[op_len] = 0; p->op_len = op_len;
    memcpy(p->payload, payload, payload_len); p->payload[payload_len] = 0; p->payload_len = payload_len;
    p->resolve = funcs[0];
    p->reject = funcs[1];
    p->resolved = 0;
    JS_FreeCString(ctx, op);
    if (argc >= 2) JS_FreeCString(ctx, payload);
    return promise;
}

static const char *CM_PRELUDE =
    "(async () => {\n"
    "const __w = { texts: [], logs: [] };\n"
    "const __fmt = (v) => typeof v === 'string' ? v : JSON.stringify(v);\n"
    "const __host = async (op, payload) => await __writ_host(op, JSON.stringify(payload ?? {}));\n"
    "const text = (v) => { __w.texts.push(__fmt(v)); };\n"
    "const exit = () => { const e = new Error('exit'); e.__writ_exit = true; throw e; };\n"
    "const __log = (...a) => __w.logs.push(a.map(__fmt).join(' '));\n"
    "const console = { log: __log, info: __log, warn: __log, error: __log, debug: __log };\n"
    "const tools = new Proxy({}, { get: (_, name) => {\n"
    "  if (typeof name !== 'string') return undefined;\n"
    "  return async (...args) => {\n"
    "    const a = args.length === 0 ? {} : (args.length === 1 ? args[0] : args);\n"
    "    const raw = await __host('call', { name, args: JSON.stringify(a) });\n"
    "    const r = JSON.parse(raw);\n"
    "    if (r.error) throw new Error(r.error);\n"
    "    return r.value;\n"
    "  };\n"
    "} });\n"
    "const searchTools = async (query, opts) => JSON.parse(await __host('search', { query: String(query ?? ''), namespace: (opts && opts.namespace) ?? '', limit: (opts && opts.limit) ?? 8 }));\n"
    "const describeTool = async (name, opts) => { const r = JSON.parse(await __host('describe', { name: String(name), full: !!(opts && opts.full) })); return r.error ? undefined : r; };\n"
    "const describeNamespace = async (name, opts) => { const r = JSON.parse(await __host('namespace', { name: String(name), query: (opts && opts.query) ?? '', limit: (opts && opts.limit) ?? 40 })); return r.error ? undefined : r; };\n"
    "const api = async (...args) => await __host('api', { args });\n"
    "let __allCache = null;\n"
    "const loadAllTools = async () => { if (__allCache === null) __allCache = JSON.parse(await __host('list', {})); return __allCache; };\n"
    "const ALL_TOOLS = await loadAllTools();\n"
    "const store = async (k, v) => { await __host('store_set', { key: String(k), value: JSON.stringify(v) }); };\n"
    "const load = async (k) => { const r = JSON.parse(await __host('store_get', { key: String(k) })); return r.value === null ? undefined : JSON.parse(r.value); };\n"
    "let __ret;\n"
    "try { __ret = await (async () => {\n";

static const char *CM_TAIL =
    "\n})(); } catch (e) { if (e && e.__writ_exit) { __ret = undefined; } else { throw e; } }\n"
    "if (__ret !== undefined) __w.texts.push(__fmt(__ret));\n"
    "const __out = [];\n"
    "if (__w.texts.length === 1) __out.push(__w.texts[0]);\n"
    "else for (let i = 0; i < __w.texts.length; i++) __out.push('==> text ' + (i + 1) + '/' + __w.texts.length + ' <==\\n' + __w.texts[i]);\n"
    "if (__w.logs.length) __out.push('<console_output>\\n' + __w.logs.join('\\n') + '\\n</console_output>');\n"
    "return __out.join('\\n');\n"
    "})()\n";

typedef struct {
    int64_t started;
} CmTimerOpaque;

static void cm_pump(CmState *s) {
    JSRuntime *rt = s->rt;
    JSContext *ctx = s->ctx;
    for (int i = 0; i < 200000; i++) {
        JSContext *job_ctx = NULL;
        int r = JS_ExecutePendingJob(rt, &job_ctx);
        if (r < 0) {
            JSValue exc = JS_GetException(ctx);
            cm_format_exception(s, exc, s->started_ms);
            return;
        }
        if (r == 0) break;
    }
}

uint64_t writ_cm_start(const uint8_t *code, size_t code_len, uint64_t mem_limit, uint64_t timeout_ms) {
    CmState *s = calloc(1, sizeof(CmState));
    if (!s) return 0;
    s->rt = JS_NewRuntime();
    if (!s->rt) { free(s); return 0; }
    JS_SetRuntimeOpaque(s->rt, s);
    JS_SetMemoryLimit(s->rt, mem_limit ? (size_t)mem_limit : CM_DEFAULT_MEM);
    s->ctx = JS_NewContext(s->rt);
    if (!s->ctx) { JS_FreeRuntime(s->rt); free(s); return 0; }
    if (timeout_ms) {
        s->deadline_ms = (uint64_t)cm_now_ms() + timeout_ms;
        JS_SetInterruptHandler(s->rt, cm_interrupt, s);
    }
    JSValue global = JS_GetGlobalObject(s->ctx);
    JS_SetPropertyStr(s->ctx, global, "__writ_host", JS_NewCFunction(s->ctx, cm_host, "__writ_host", 2));
    JS_FreeValue(s->ctx, global);
    size_t pre_len = strlen(CM_PRELUDE), tail_len = strlen(CM_TAIL);
    size_t full_len = pre_len + code_len + tail_len;
    char *src = malloc(full_len + 1);
    if (!src) { JS_FreeContext(s->ctx); JS_FreeRuntime(s->rt); free(s); return 0; }
    memcpy(src, CM_PRELUDE, pre_len);
    memcpy(src + pre_len, code, code_len);
    memcpy(src + pre_len + code_len, CM_TAIL, tail_len);
    src[full_len] = 0;
    s->started_ms = cm_now_ms();
    JSValue val = JS_Eval(s->ctx, src, full_len, "<codemode>", JS_EVAL_TYPE_GLOBAL);
    free(src);
    if (JS_IsException(val)) {
        JSValue exc = JS_GetException(s->ctx);
        cm_format_exception(s, exc, s->started_ms);
    } else {
        s->promise = val;
        s->has_promise = 1;
    }
    return (uint64_t)(uintptr_t)s;
}

int32_t writ_cm_step(uint64_t handle) {
    CmState *s = (CmState *)(uintptr_t)handle;
    if (!s) return 2;
    if (s->finished != 0) return s->finished;
    if (!s->has_promise) return 2;
    cm_pump(s);
    if (s->finished != 0) return s->finished;
    JSPromiseStateEnum state = JS_PromiseState(s->ctx, s->promise);
    if (state == JS_PROMISE_FULFILLED) {
        JSValue res = JS_PromiseResult(s->ctx, s->promise);
        size_t len = 0;
        const char *text = JS_ToCStringLen(s->ctx, &len, res);
        if (text) {
            cm_set_result(s, "Script completed", text, len, cm_now_ms() - s->started_ms);
            JS_FreeCString(s->ctx, text);
        } else {
            cm_set_result(s, "Script completed", "", 0, cm_now_ms() - s->started_ms);
        }
        JS_FreeValue(s->ctx, res);
        s->finished = 1;
        return 1;
    }
    if (state == JS_PROMISE_REJECTED) {
        JSValue res = JS_PromiseResult(s->ctx, s->promise);
        cm_format_exception(s, res, s->started_ms);
        return 2;
    }
    for (size_t i = 0; i < s->pending_n; i++) {
        if (!s->pending[i].resolved) return 0; /* call writ_cm_resolve next */
    }
    if (s->timed_out) {
        cm_set_result(s, "Script failed", "Script error: timed out", 25, cm_now_ms() - s->started_ms);
    } else {
        cm_set_result(s, "Script failed", "Script error: promise did not settle", 33, cm_now_ms() - s->started_ms);
    }
    s->finished = 2;
    return 2;
}

static CmPending *cm_first_unresolved(CmState *s) {
    for (size_t i = 0; i < s->pending_n; i++) {
        if (!s->pending[i].resolved) return &s->pending[i];
    }
    return NULL;
}

uint64_t writ_cm_op_len(uint64_t handle) {
    CmState *s = (CmState *)(uintptr_t)handle;
    if (!s) return 0;
    CmPending *p = cm_first_unresolved(s);
    return p ? (uint64_t)p->op_len : 0;
}

uint64_t writ_cm_payload_len(uint64_t handle) {
    CmState *s = (CmState *)(uintptr_t)handle;
    if (!s) return 0;
    CmPending *p = cm_first_unresolved(s);
    return p ? (uint64_t)p->payload_len : 0;
}

uint64_t writ_cm_op_copy(uint64_t handle, uint8_t *out, size_t cap) {
    CmState *s = (CmState *)(uintptr_t)handle;
    if (!s) return 0;
    CmPending *p = cm_first_unresolved(s);
    if (!p) return 0;
    size_t n = p->op_len < cap ? p->op_len : cap;
    if (out && n) memcpy(out, p->op, n);
    return (uint64_t)p->op_len;
}

uint64_t writ_cm_payload_copy(uint64_t handle, uint8_t *out, size_t cap) {
    CmState *s = (CmState *)(uintptr_t)handle;
    if (!s) return 0;
    CmPending *p = cm_first_unresolved(s);
    if (!p) return 0;
    size_t n = p->payload_len < cap ? p->payload_len : cap;
    if (out && n) memcpy(out, p->payload, n);
    return (uint64_t)p->payload_len;
}

void writ_cm_resolve(uint64_t handle, const uint8_t *resp, size_t resp_len) {
    CmState *s = (CmState *)(uintptr_t)handle;
    if (!s) return;
    CmPending *p = cm_first_unresolved(s);
    if (!p) return;
    JSValue val = JS_NewStringLen(s->ctx, (const char *)resp, resp_len);
    JSValue ret = JS_Call(s->ctx, p->resolve, JS_UNDEFINED, 1, &val);
    if (JS_IsException(ret)) {
        JSValue exc = JS_GetException(s->ctx);
        cm_format_exception(s, exc, s->started_ms);
    } else {
        JS_FreeValue(s->ctx, ret);
    }
    JS_FreeValue(s->ctx, val);
    JS_FreeValue(s->ctx, p->resolve);
    JS_FreeValue(s->ctx, p->reject);
    free(p->op); free(p->payload);
    p->op = NULL; p->payload = NULL;
    p->resolved = 1;
}

uint64_t writ_cm_result_copy(uint64_t handle, uint8_t *out, size_t cap) {
    CmState *s = (CmState *)(uintptr_t)handle;
    if (!s) return 0;
    size_t n = s->result_len < cap ? s->result_len : cap;
    if (out && n) memcpy(out, s->result, n);
    return (uint64_t)s->result_len;
}

void writ_cm_free(uint64_t handle) {
    CmState *s = (CmState *)(uintptr_t)handle;
    if (!s) return;
    for (size_t i = 0; i < s->pending_n; i++) {
        if (!s->pending[i].resolved) {
            JS_FreeValue(s->ctx, s->pending[i].resolve);
            JS_FreeValue(s->ctx, s->pending[i].reject);
        }
        free(s->pending[i].op);
        free(s->pending[i].payload);
    }
    if (s->has_promise) JS_FreeValue(s->ctx, s->promise);
    cm_free_result(s);
    JS_FreeContext(s->ctx);
    JS_FreeRuntime(s->rt);
    free(s);
}
