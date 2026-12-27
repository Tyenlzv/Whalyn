/* Whalyn jsapi —— 自编的 bridge 模块（提供 Fetch.fetch / Fetch.fetchStream）
 *
 * 目前实现本应用用到的：
 *   Fetch.fetch(url, opts)        -> Promise<{ok,status,text,url}>   （同步 curl）
 *   Fetch.fetchStream(url, opts)  -> 流对象 {poll,isFinished,abort,destroy}（pthread + curl）
 *
 * 不链接 libc（-nostdlib）：so 里只留未定义的符号（JS_*、curl_*、pthread_*、malloc 等），
 * 运行时由笔上已加载的 libquickjs / libcurl / libc 提供，避免带 glibc 2.34+ 版本要求。
 */
#include <stddef.h>
#include <string.h>
#include <stdlib.h>
#include <pthread.h>
#include "quickjs/quickjs.h"

typedef JSModuleDef *(*LoadCModuleFunction)(JSContext *context, const char *moduleName);
void registerCModuleLoader(const char *moduleName, LoadCModuleFunction loader);

/* ---------------------------------------------------------------- libcurl
 * 笔上是 /usr/lib/libcurl.so.4.7.0（7.x），符号运行时全局解析。
 * CURLOPT 编号取自 curl.h，ABI 固定，不受版本影响。
 */
typedef struct CurlEasy CURL;
typedef struct CurlSlist CurlSlist;

extern CURL *curl_easy_init(void);
extern int curl_easy_setopt(CURL *curl, int option, ...);
extern int curl_easy_perform(CURL *curl);
extern void curl_easy_cleanup(CURL *curl);
extern int curl_easy_getinfo(CURL *curl, int info, ...);
extern const char *curl_easy_strerror(int code);
extern CurlSlist *curl_slist_append(CurlSlist *list, const char *data);
extern void curl_slist_free_all(CurlSlist *list);

#define C_URL                10002
#define C_WRITEDATA          10001
#define C_WRITEFUNCTION      20011
#define C_HEADERFUNCTION     20079
#define C_HEADERDATA         10029
#define C_POSTFIELDS         10015
#define C_POSTFIELDSIZE      60
#define C_HTTPHEADER         10023
#define C_TIMEOUT            13
#define C_FOLLOWLOCATION     52
#define C_CUSTOMREQUEST      10036
#define C_POST               47
#define C_NOSIGNAL           99
#define C_NOPROGRESS         43
#define C_XFERINFOFUNCTION   20219
#define C_XFERINFODATA       10057
#define C_ACCEPT_ENCODING    10102
#define C_INFO_RESPONSE_CODE 2097154
#define C_INFO_CONTENT_TYPE  1048594   /* CURLINFO_STRING + 18 */
#define CURLE_OK_            0

/* ---------------------------------------------------------------- 小工具 */

typedef struct {
    char *buf;
    size_t len;
    size_t cap;
} DynBuf;

static int dyn_append(DynBuf *d, const char *p, size_t n)
{
    if (d->len + n + 1 > d->cap) {
        size_t nc = d->cap ? d->cap : 4096;
        char *nb;
        while (nc < d->len + n + 1) nc *= 2;
        nb = (char *)realloc(d->buf, nc);
        if (!nb) return -1;
        d->buf = nb;
        d->cap = nc;
    }
    memcpy(d->buf + d->len, p, n);
    d->len += n;
    d->buf[d->len] = 0;
    return 0;
}

static int str_eq(const char *a, const char *b)
{
    if (!a || !b) return 0;
    while (*a && *b) { if (*a != *b) return 0; a++; b++; }
    return *a == 0 && *b == 0;
}

static void promise_reject(JSContext *ctx, JSValue *funcs, const char *msg)
{
    JSValue e = JS_NewError(ctx);
    JS_SetPropertyStr(ctx, e, "message", JS_NewString(ctx, msg ? msg : "fetch failed"));
    JSValue r = JS_Call(ctx, funcs[1], JS_UNDEFINED, 1, &e);
    JS_FreeValue(ctx, r);
    JS_FreeValue(ctx, e);
}

static void promise_resolve(JSContext *ctx, JSValue *funcs, JSValue obj)
{
    JSValue r = JS_Call(ctx, funcs[0], JS_UNDEFINED, 1, &obj);
    JS_FreeValue(ctx, r);
}

static int add_header_line(CurlSlist **plist, const char *k, const char *v)
{
    size_t a = strlen(k), b = strlen(v);
    char *line = (char *)malloc(a + b + 3);
    CurlSlist *nl;
    if (!line) return -1;
    memcpy(line, k, a);
    line[a] = ':';
    line[a + 1] = ' ';
    memcpy(line + a + 2, v, b);
    line[a + b + 2] = 0;
    nl = curl_slist_append(*plist, line);
    free(line);
    if (!nl) return -1;
    *plist = nl;
    return 0;
}

/* ---------------------------------------------------------------- 请求参数 */

typedef struct {
    const char *url;
    const char *method;
    char *method_c;
    char *body_c;
    size_t body_len;
    int timeout;
    int b64;
    CurlSlist *hdrs;
    char err[128];
} Req;

static int req_parse(JSContext *ctx, int argc, JSValueConst *argv, Req *r)
{
    JSValue v;

    memset(r, 0, sizeof(*r));
    r->method = "GET";
    r->timeout = 60;
    if (argc < 1 || !JS_IsString(argv[0])) {
        strcpy(r->err, "url must be a string");
        return -1;
    }
    r->url = JS_ToCString(ctx, argv[0]);
    if (!r->url) {
        strcpy(r->err, "bad url");
        return -1;
    }
    if (argc < 2 || !JS_IsObject(argv[1])) return 0;

    v = JS_GetPropertyStr(ctx, argv[1], "method");
    if (JS_IsString(v)) {
        r->method_c = (char *)JS_ToCString(ctx, v);
        if (r->method_c && r->method_c[0]) r->method = r->method_c;
    }
    JS_FreeValue(ctx, v);

    v = JS_GetPropertyStr(ctx, argv[1], "body");
    if (JS_IsString(v)) {
        r->body_c = (char *)JS_ToCStringLen(ctx, &r->body_len, v);
        if (!r->body_c) r->body_len = 0;
    }
    JS_FreeValue(ctx, v);

    v = JS_GetPropertyStr(ctx, argv[1], "timeout");
    if (JS_IsNumber(v)) JS_ToInt32(ctx, &r->timeout, v);
    JS_FreeValue(ctx, v);

    v = JS_GetPropertyStr(ctx, argv[1], "b64");
    r->b64 = JS_ToBool(ctx, v) > 0 ? 1 : 0;
    JS_FreeValue(ctx, v);

    v = JS_GetPropertyStr(ctx, argv[1], "headers");
    if (JS_IsObject(v)) {
        JSPropertyEnum *tab = NULL;
        uint32_t n = 0, i;
        if (JS_GetOwnPropertyNames(ctx, &tab, &n, v,
                                   JS_GPN_STRING_MASK | JS_GPN_ENUM_ONLY) == 0) {
            for (i = 0; i < n; i++) {
                const char *k = JS_AtomToCString(ctx, tab[i].atom);
                JSValue hv = JS_GetProperty(ctx, v, tab[i].atom);
                const char *hs = JS_ToCString(ctx, hv);
                int bad = 0;
                if (k && hs) {
                    if (add_header_line(&r->hdrs, k, hs) != 0) {
                        strcpy(r->err, "out of memory (headers)");
                        bad = 1;
                    }
                }
                if (k) JS_FreeCString(ctx, k);
                if (hs) JS_FreeCString(ctx, hs);
                JS_FreeValue(ctx, hv);
                JS_FreeAtom(ctx, tab[i].atom);
                if (bad) {
                    while (++i < n) JS_FreeAtom(ctx, tab[i].atom);
                    js_free(ctx, tab);
                    JS_FreeValue(ctx, v);
                    return -1;
                }
            }
            js_free(ctx, tab);
        }
    }
    JS_FreeValue(ctx, v);
    return 0;
}

static void req_apply_curl(CURL *c, Req *r)
{
    curl_easy_setopt(c, C_URL, r->url);
    curl_easy_setopt(c, C_TIMEOUT, (long)r->timeout);
    curl_easy_setopt(c, C_FOLLOWLOCATION, 1L);
    curl_easy_setopt(c, C_NOSIGNAL, 1L);
    curl_easy_setopt(c, C_ACCEPT_ENCODING, "");
    if (r->hdrs) curl_easy_setopt(c, C_HTTPHEADER, r->hdrs);
    if (str_eq(r->method, "POST")) {
        curl_easy_setopt(c, C_POST, 1L);
        curl_easy_setopt(c, C_POSTFIELDS, r->body_c ? r->body_c : "");
        curl_easy_setopt(c, C_POSTFIELDSIZE, (long)r->body_len);
    } else if (!str_eq(r->method, "GET")) {
        curl_easy_setopt(c, C_CUSTOMREQUEST, r->method);
    }
}

static void req_free(JSContext *ctx, Req *r)
{
    if (r->url) JS_FreeCString(ctx, r->url);
    if (r->method_c) JS_FreeCString(ctx, r->method_c);
    if (r->body_c) JS_FreeCString(ctx, r->body_c);
    if (r->hdrs) curl_slist_free_all(r->hdrs);
}

/* ---------------------------------------------------------- base64 / 图片尺寸 */

static void b64_encode(const unsigned char *in, size_t n, char *out)
{
    static const char tb[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    size_t i = 0, o = 0;
    while (i + 3 <= n) {
        unsigned int v = ((unsigned int)in[i] << 16) | ((unsigned int)in[i + 1] << 8) | in[i + 2];
        out[o++] = tb[(v >> 18) & 63];
        out[o++] = tb[(v >> 12) & 63];
        out[o++] = tb[(v >> 6) & 63];
        out[o++] = tb[v & 63];
        i += 3;
    }
    if (i + 1 == n) {
        unsigned int v = ((unsigned int)in[i] << 16);
        out[o++] = tb[(v >> 18) & 63];
        out[o++] = tb[(v >> 12) & 63];
        out[o++] = '=';
        out[o++] = '=';
    } else if (i + 2 == n) {
        unsigned int v = ((unsigned int)in[i] << 16) | ((unsigned int)in[i + 1] << 8);
        out[o++] = tb[(v >> 18) & 63];
        out[o++] = tb[(v >> 12) & 63];
        out[o++] = tb[(v >> 6) & 63];
        out[o++] = '=';
    }
}

static int img_dims(const unsigned char *b, size_t n, int *w, int *h)
{
    if (n >= 24 && b[0] == 0x89 && b[1] == 0x50 && b[2] == 0x4E && b[3] == 0x47) {
        *w = ((int)b[16] << 24) | ((int)b[17] << 16) | ((int)b[18] << 8) | b[19];
        *h = ((int)b[20] << 24) | ((int)b[21] << 16) | ((int)b[22] << 8) | b[23];
        return (*w > 0 && *h > 0);
    }
    if (n >= 10 && b[0] == 'G' && b[1] == 'I' && b[2] == 'F') {
        *w = b[6] | (b[7] << 8);
        *h = b[8] | (b[9] << 8);
        return (*w > 0 && *h > 0);
    }
    if (n >= 4 && b[0] == 0xFF && b[1] == 0xD8) {
        size_t i = 2;
        while (i + 9 < n) {
            if (b[i] != 0xFF) { i++; continue; }
            {
                unsigned char m = b[i + 1];
                if (m == 0xD8 || m == 0x01 || (m >= 0xD0 && m <= 0xD7)) { i += 2; continue; }
                {
                    int seg = (b[i + 2] << 8) | b[i + 3];
                    if ((m >= 0xC0 && m <= 0xC3) || (m >= 0xC5 && m <= 0xC7) ||
                        (m >= 0xC9 && m <= 0xCB) || (m >= 0xCD && m <= 0xCF)) {
                        *h = (b[i + 5] << 8) | b[i + 6];
                        *w = (b[i + 7] << 8) | b[i + 8];
                        return (*w > 0 && *h > 0);
                    }
                    if (seg < 2) return 0;
                    i += 2 + (size_t)seg;
                }
            }
        }
    }
    return 0;
}

/* ---------------------------------------------------------------- fetch */

static size_t wr_cb(char *ptr, size_t size, size_t nmemb, void *ud)
{
    DynBuf *d = (DynBuf *)ud;
    size_t n = size * nmemb;
    if (dyn_append(d, ptr, n) != 0) return 0;
    return n;
}

static JSValue js_fetch(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    JSValue funcs[2];
    JSValue promise;
    Req r;
    CURL *c = NULL;
    DynBuf out = { 0, 0, 0 };
    long status = 0;
    int rc;

    (void)this_val;
    promise = JS_NewPromiseCapability(ctx, funcs);
    if (JS_IsException(promise)) return promise;

    if (req_parse(ctx, argc, argv, &r) != 0) {
        promise_reject(ctx, funcs, r.err);
        req_free(ctx, &r);
        goto done;
    }

    c = curl_easy_init();
    if (!c) {
        promise_reject(ctx, funcs, "curl_easy_init failed");
        goto done;
    }
    req_apply_curl(c, &r);
    curl_easy_setopt(c, C_WRITEFUNCTION, wr_cb);
    curl_easy_setopt(c, C_WRITEDATA, &out);

    rc = curl_easy_perform(c);
    if (rc != 0) {
        const char *es = curl_easy_strerror(rc);
        char msg[256];
        strcpy(msg, "fetch: ");
        if (es) strcat(msg, es);
        promise_reject(ctx, funcs, msg);
        goto done;
    }

    curl_easy_getinfo(c, C_INFO_RESPONSE_CODE, &status);
    {
        JSValue ret = JS_NewObject(ctx);
        JS_SetPropertyStr(ctx, ret, "ok",
                          JS_NewBool(ctx, status >= 200 && status < 300));
        JS_SetPropertyStr(ctx, ret, "status", JS_NewInt32(ctx, (int)status));
        JS_SetPropertyStr(ctx, ret, "text",
                          JS_NewStringLen(ctx, out.buf ? out.buf : "", r.b64 ? 0 : out.len));
        if (r.b64 && out.len) {
            size_t blen = ((out.len + 2) / 3) * 4;
            char *bb = (char *)malloc(blen + 1);
            if (bb) {
                b64_encode((const unsigned char *)out.buf, out.len, bb);
                bb[blen] = 0;
                JS_SetPropertyStr(ctx, ret, "b64", JS_NewStringLen(ctx, bb, blen));
                free(bb);
            }
            {
                int iw = 0, ih = 0;
                if (img_dims((const unsigned char *)out.buf, out.len, &iw, &ih)) {
                    JS_SetPropertyStr(ctx, ret, "w", JS_NewInt32(ctx, iw));
                    JS_SetPropertyStr(ctx, ret, "h", JS_NewInt32(ctx, ih));
                }
            }
            {
                char *ct = NULL;
                if (curl_easy_getinfo(c, C_INFO_CONTENT_TYPE, &ct) == CURLE_OK_ && ct)
                    JS_SetPropertyStr(ctx, ret, "type", JS_NewString(ctx, ct));
            }
        }
        JS_SetPropertyStr(ctx, ret, "url", JS_NewString(ctx, r.url));
        promise_resolve(ctx, funcs, ret);
        JS_FreeValue(ctx, ret);
    }

done:
    if (c) curl_easy_cleanup(c);
    if (out.buf) free(out.buf);
    req_free(ctx, &r);
    JS_FreeValue(ctx, funcs[0]);
    JS_FreeValue(ctx, funcs[1]);
    return promise;
}

/* ---------------------------------------------------------------- fetchStream
 *
 * 后台线程跑 curl_easy_perform，回调里把事件塞进链表；JS 侧 poll() 排干。
 * 事件：1=header 2=data 3=error 4=end
 */

#define EV_HEADER 1
#define EV_DATA   2
#define EV_ERROR  3
#define EV_END    4

typedef struct Event {
    int type;
    int status;
    char *data;
    size_t len;
    struct Event *next;
} Event;

typedef struct Stream {
    pthread_mutex_t mu;
    Event *head, *tail;
    CURL *curl;
    int finished;
    volatile int aborted;
    int refs;                 /* JS 对象 1 + 线程 1 */
    char pend[4];
    size_t pendlen;
    /* curl 传输期间要一直活着的：JS 字符串 req_free 之后就不在了 */
    char *body;
    size_t body_len;
    char *method;
    CurlSlist *hdrs;
} Stream;

static JSClassID stream_class_id = 0;

static void stream_unref(Stream *st)
{
    if (--st->refs == 0) {
        Event *e = st->head;
        while (e) { Event *nx = e->next; if (e->data) free(e->data); free(e); e = nx; }
        pthread_mutex_destroy(&st->mu);
        free(st);
    }
}

static void push_event(Stream *st, int type, int status, const char *data, size_t len)
{
    Event *e = (Event *)malloc(sizeof(Event));
    if (!e) return;
    e->type = type;
    e->status = status;
    e->data = NULL;
    e->len = len;
    e->next = NULL;
    if (data && len) {
        e->data = (char *)malloc(len + 1);
        if (!e->data) { free(e); return; }
        memcpy(e->data, data, len);
        e->data[len] = 0;
    }
    pthread_mutex_lock(&st->mu);
    if (st->tail) st->tail->next = e; else st->head = e;
    st->tail = e;
    pthread_mutex_unlock(&st->mu);
}

/* 最后一个完整 utf8 字符的结束位置 */
static size_t utf8_cut(const unsigned char *s, size_t n)
{
    size_t i = n;
    int tail = 0;
    unsigned char c;
    size_t need = 1;
    while (i > 0 && (s[i - 1] & 0xC0) == 0x80 && tail < 3) { i--; tail++; }
    if (i == 0) return 0;
    c = s[i - 1];
    if (c >= 0xF0) need = 4;
    else if (c >= 0xE0) need = 3;
    else if (c >= 0xC0) need = 2;
    if (n - (i - 1) >= need) return n;
    return i - 1;
}

static size_t stream_wr_cb(char *ptr, size_t size, size_t nmemb, void *ud)
{
    Stream *st = (Stream *)ud;
    size_t n = size * nmemb;
    unsigned char *data;
    unsigned char *tmp = NULL;
    size_t total, cut, rest;

    if (n == 0) return 0;
    total = st->pendlen + n;
    if (st->pendlen > 0) {
        tmp = (unsigned char *)malloc(total);
        if (!tmp) return 0;
        memcpy(tmp, st->pend, st->pendlen);
        memcpy(tmp + st->pendlen, ptr, n);
        data = tmp;
    } else {
        data = (unsigned char *)ptr;
    }
    cut = utf8_cut(data, total);
    if (cut > 0) push_event(st, EV_DATA, 0, (const char *)data, cut);
    rest = total - cut;
    if (rest > 3) rest = 3;
    if (rest > 0) memcpy(st->pend, data + cut, rest);
    st->pendlen = rest;
    if (tmp) free(tmp);
    return n;
}

static size_t stream_hd_cb(char *ptr, size_t size, size_t nmemb, void *ud)
{
    Stream *st = (Stream *)ud;
    size_t n = size * nmemb;
    if (n > 5 && (ptr[0] == 'H' && ptr[1] == 'T' && ptr[2] == 'T' && ptr[3] == 'P' && ptr[4] == '/')) {
        size_t i = 5;
        int code = 0;
        while (i < n && ptr[i] != ' ') i++;
        i++;
        while (i < n && ptr[i] >= '0' && ptr[i] <= '9') { code = code * 10 + (ptr[i] - '0'); i++; }
        if (code > 0) push_event(st, EV_HEADER, code, NULL, 0);
    }
    return n;
}

static int stream_xfer_cb(void *clientp, long long dlt, long long dln,
                          long long ult, long long uln)
{
    Stream *st = (Stream *)clientp;
    (void)dlt; (void)dln; (void)ult; (void)uln;
    return st->aborted ? 1 : 0;
}

static void *stream_thread(void *arg)
{
    Stream *st = (Stream *)arg;
    int rc = curl_easy_perform(st->curl);

    if (rc != 0 && !st->aborted) {
        const char *es = curl_easy_strerror(rc);
        char msg[128];
        strcpy(msg, "stream: ");
        if (es) strncat(msg, es, sizeof(msg) - 9);
        push_event(st, EV_ERROR, 0, msg, strlen(msg));
    }
    /* 先排 END 再置 finished：JS 侧在事件为空时看到 finished 才收尾，
       顺序反了会丢掉还没被 poll 的 END 事件 */
    push_event(st, EV_END, 0, NULL, 0);
    pthread_mutex_lock(&st->mu);
    st->finished = 1;
    pthread_mutex_unlock(&st->mu);
    curl_easy_cleanup(st->curl);
    st->curl = NULL;
    if (st->body) { free(st->body); st->body = NULL; }
    if (st->method) { free(st->method); st->method = NULL; }
    if (st->hdrs) { curl_slist_free_all(st->hdrs); st->hdrs = NULL; }
    stream_unref(st);
    return NULL;
}

static JSValue js_stream_poll(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    Stream *st = (Stream *)JS_GetOpaque(this_val, stream_class_id);
    JSValue arr = JS_NewArray(ctx);
    Event *ev = NULL;
    uint32_t idx = 0;

    (void)argc; (void)argv;
    if (!st) return arr;
    pthread_mutex_lock(&st->mu);
    ev = st->head;
    st->head = st->tail = NULL;
    pthread_mutex_unlock(&st->mu);

    while (ev) {
        Event *nx = ev->next;
        JSValue o = JS_NewObject(ctx);
        if (ev->type == EV_HEADER) {
            JS_SetPropertyStr(ctx, o, "type", JS_NewString(ctx, "header"));
            JS_SetPropertyStr(ctx, o, "status", JS_NewInt32(ctx, ev->status));
        } else if (ev->type == EV_DATA) {
            JS_SetPropertyStr(ctx, o, "type", JS_NewString(ctx, "data"));
            JS_SetPropertyStr(ctx, o, "data",
                              JS_NewStringLen(ctx, ev->data ? ev->data : "", ev->len));
        } else if (ev->type == EV_ERROR) {
            JS_SetPropertyStr(ctx, o, "type", JS_NewString(ctx, "error"));
            JS_SetPropertyStr(ctx, o, "message",
                              JS_NewStringLen(ctx, ev->data ? ev->data : "", ev->len));
        } else {
            JS_SetPropertyStr(ctx, o, "type", JS_NewString(ctx, "end"));
        }
        JS_SetPropertyUint32(ctx, arr, idx++, o);
        if (ev->data) free(ev->data);
        free(ev);
        ev = nx;
    }
    return arr;
}

static JSValue js_stream_is_finished(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    Stream *st = (Stream *)JS_GetOpaque(this_val, stream_class_id);
    int fin = 1;
    (void)argc; (void)argv;
    if (st) {
        pthread_mutex_lock(&st->mu);
        fin = st->finished;
        pthread_mutex_unlock(&st->mu);
    }
    return JS_NewBool(ctx, fin);
}

static JSValue js_stream_abort(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    Stream *st = (Stream *)JS_GetOpaque(this_val, stream_class_id);
    (void)ctx; (void)argc; (void)argv;
    if (st) st->aborted = 1;
    return JS_UNDEFINED;
}

static void stream_finalizer(JSRuntime *rt, JSValue val)
{
    Stream *st = (Stream *)JS_GetOpaque(val, stream_class_id);
    (void)rt;
    if (st) stream_unref(st);
}

static const JSClassDef stream_class_def = {
    "PenaiStream", stream_finalizer, NULL, NULL, NULL
};

static JSValue js_fetch_stream(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    Req r;
    Stream *st = NULL;
    CURL *c = NULL;
    pthread_t th;
    JSValue obj;

    (void)this_val;
    if (req_parse(ctx, argc, argv, &r) != 0) {
        JSValue e = JS_NewError(ctx);
        JS_SetPropertyStr(ctx, e, "message", JS_NewString(ctx, r.err));
        req_free(ctx, &r);
        return JS_Throw(ctx, e);
    }

    c = curl_easy_init();
    if (!c) {
        req_free(ctx, &r);
        return JS_ThrowInternalError(ctx, "curl_easy_init failed");
    }
    st = (Stream *)malloc(sizeof(Stream));
    if (!st) {
        curl_easy_cleanup(c);
        req_free(ctx, &r);
        return JS_ThrowInternalError(ctx, "out of memory");
    }
    memset(st, 0, sizeof(*st));
    pthread_mutex_init(&st->mu, NULL);
    st->refs = 2;
    st->curl = c;

    if (r.body_len > 0) {
        st->body = (char *)malloc(r.body_len + 1);
        if (!st->body) {
            pthread_mutex_destroy(&st->mu);
            free(st);
            curl_easy_cleanup(c);
            req_free(ctx, &r);
            return JS_ThrowInternalError(ctx, "out of memory");
        }
        memcpy(st->body, r.body_c, r.body_len);
        st->body[r.body_len] = 0;
        st->body_len = r.body_len;
    }
    if (!str_eq(r.method, "GET") && !str_eq(r.method, "POST")) {
        size_t ml = strlen(r.method);
        st->method = (char *)malloc(ml + 1);
        if (st->method) memcpy(st->method, r.method, ml + 1);
    }
    st->hdrs = r.hdrs;
    r.hdrs = NULL;

    curl_easy_setopt(c, C_URL, r.url);
    curl_easy_setopt(c, C_TIMEOUT, (long)r.timeout);
    curl_easy_setopt(c, C_FOLLOWLOCATION, 1L);
    curl_easy_setopt(c, C_NOSIGNAL, 1L);
    curl_easy_setopt(c, C_ACCEPT_ENCODING, "");
    if (st->hdrs) curl_easy_setopt(c, C_HTTPHEADER, st->hdrs);
    if (str_eq(r.method, "POST")) {
        curl_easy_setopt(c, C_POST, 1L);
        curl_easy_setopt(c, C_POSTFIELDS, st->body ? st->body : "");
        curl_easy_setopt(c, C_POSTFIELDSIZE, (long)st->body_len);
    } else if (st->method) {
        curl_easy_setopt(c, C_CUSTOMREQUEST, st->method);
    }
    curl_easy_setopt(c, C_WRITEFUNCTION, stream_wr_cb);
    curl_easy_setopt(c, C_WRITEDATA, st);
    curl_easy_setopt(c, C_HEADERFUNCTION, stream_hd_cb);
    curl_easy_setopt(c, C_HEADERDATA, st);
    curl_easy_setopt(c, C_NOPROGRESS, 0L);
    curl_easy_setopt(c, C_XFERINFOFUNCTION, stream_xfer_cb);
    curl_easy_setopt(c, C_XFERINFODATA, st);

    req_free(ctx, &r);   /* curl 已经把需要的字符串都拷走了 */

    if (pthread_create(&th, NULL, stream_thread, st) != 0) {
        curl_easy_cleanup(c);
        if (st->body) free(st->body);
        if (st->method) free(st->method);
        if (st->hdrs) curl_slist_free_all(st->hdrs);
        pthread_mutex_destroy(&st->mu);
        free(st);
        return JS_ThrowInternalError(ctx, "pthread_create failed");
    }
    pthread_detach(th);

    if (!stream_class_id) JS_NewClassID(&stream_class_id);
    JS_NewClass(JS_GetRuntime(ctx), stream_class_id, &stream_class_def);

    {
        JSValue proto = JS_NewObject(ctx);
        obj = JS_NewObjectProtoClass(ctx, proto, stream_class_id);
        JS_FreeValue(ctx, proto);
    }
    JS_SetOpaque(obj, st);
    JS_SetPropertyStr(ctx, obj, "poll",
                      JS_NewCFunction(ctx, js_stream_poll, "poll", 0));
    JS_SetPropertyStr(ctx, obj, "isFinished",
                      JS_NewCFunction(ctx, js_stream_is_finished, "isFinished", 0));
    JS_SetPropertyStr(ctx, obj, "abort",
                      JS_NewCFunction(ctx, js_stream_abort, "abort", 0));
    JS_SetPropertyStr(ctx, obj, "destroy",
                      JS_NewCFunction(ctx, js_stream_abort, "destroy", 0));
    return obj;
}

/* ---------------------------------------------------------------- 模块 */

static JSValue js_hello(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    (void)this_val; (void)argc; (void)argv;
    return JS_NewString(ctx, "hello from penai bridge");
}

static int bridge_init(JSContext *ctx, JSModuleDef *m)
{
    JSValue fetch_obj = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, fetch_obj, "fetch",
                      JS_NewCFunction(ctx, js_fetch, "fetch", 2));
    JS_SetPropertyStr(ctx, fetch_obj, "fetchStream",
                      JS_NewCFunction(ctx, js_fetch_stream, "fetchStream", 2));
    JS_SetModuleExport(ctx, m, "Fetch", fetch_obj);
    JS_SetModuleExport(ctx, m, "hello",
                       JS_NewCFunction(ctx, js_hello, "hello", 0));
    return 0;
}

static JSModuleDef *bridge_module_load(JSContext *ctx, const char *moduleName)
{
    JSModuleDef *m;
    if (!str_eq(moduleName, "bridge")) return NULL;
    m = JS_NewCModule(ctx, moduleName, bridge_init);
    if (!m) return NULL;
    JS_AddModuleExport(ctx, m, "Fetch");
    JS_AddModuleExport(ctx, m, "hello");
    return m;
}

void custom_init_jsapis(void)
{
    registerCModuleLoader("bridge", bridge_module_load);
}
