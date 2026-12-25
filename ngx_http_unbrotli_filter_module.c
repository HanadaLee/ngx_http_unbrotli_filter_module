/*
 * Copyright (C) Cheng Liangyu
 * Copyright (C) Igor Sysoev
 * Copyright (C) Maxim Dounin
 * Copyright (C) Nginx, Inc.
 * Copyright (C) Hanada
 * Copyright (C) Google Inc.
 * Copyright (C) Alex Zhang
 */


#include <ngx_config.h>
#include <ngx_core.h>
#include <ngx_http.h>
#include <brotli/decode.h>

#if (NGX_EXPR)
#include <ngx_http_expr_module.h>
#endif


#define NGX_HTTP_UNBROTLI_PROCESS    0
#define NGX_HTTP_UNBROTLI_FLUSH      1
#define NGX_HTTP_UNBROTLI_FINISH     2
#define NGX_HTTP_UNBROTLI_CHUNK      (64 * 1024)


typedef struct {
#if (NGX_EXPR)
    ngx_array_t  *enable;
    ngx_array_t  *force;
#else
    ngx_flag_t    enable;
    ngx_flag_t    force;
#endif
    ngx_bufs_t    bufs;
} ngx_http_unbrotli_conf_t;


typedef struct {
    ngx_http_request_t        *request;
    ngx_http_unbrotli_conf_t  *conf;
    ngx_chain_t               *in;
    ngx_chain_t               *out;
    ngx_chain_t              **last_out;
    ngx_chain_t               *free;
    ngx_chain_t               *busy;
    ngx_buf_t                 *in_buf;
    ngx_buf_t                 *out_buf;
    BrotliDecoderState        *state;
    off_t                      bytes_in;
    off_t                      bytes_out;
    ngx_uint_t                 bufs;
    ngx_uint_t                 operation;
    unsigned                   initialized:1;
    unsigned                   complete:1;
    unsigned                   done:1;
} ngx_http_unbrotli_ctx_t;


static ngx_int_t ngx_http_unbrotli_header_filter(ngx_http_request_t *r);
static ngx_int_t ngx_http_unbrotli_body_filter(ngx_http_request_t *r,
    ngx_chain_t *in);
static ngx_int_t ngx_http_unbrotli_get_buffer(ngx_http_unbrotli_ctx_t *ctx);
static ngx_buf_t *ngx_http_unbrotli_control_buf(ngx_pool_t *pool,
    ngx_buf_t *src);
static ngx_int_t ngx_http_unbrotli_output(ngx_http_unbrotli_ctx_t *ctx);
static ngx_int_t ngx_http_unbrotli_result(ngx_http_unbrotli_ctx_t *ctx,
    ngx_flag_t  more);
static void ngx_http_unbrotli_cleanup(void *data);
static ngx_int_t ngx_http_unbrotli_init(ngx_http_unbrotli_ctx_t *ctx);
static ngx_int_t ngx_http_unbrotli_process(ngx_http_unbrotli_ctx_t *ctx);
static void ngx_http_unbrotli_close(ngx_http_unbrotli_ctx_t *ctx);
static ngx_int_t ngx_http_unbrotli_ok(ngx_http_request_t *r);
static ngx_int_t ngx_http_unbrotli_accept_encoding(ngx_str_t *ae);
static ngx_uint_t ngx_http_unbrotli_quantity(u_char *p, u_char *last);
static ngx_int_t ngx_http_unbrotli_cache_control(ngx_http_request_t *r);
static ngx_int_t ngx_http_unbrotli_policy(ngx_http_request_t *r);
static void *ngx_http_unbrotli_create_conf(ngx_conf_t *cf);
static char *ngx_http_unbrotli_merge_conf(ngx_conf_t *cf, void *parent,
    void *child);
static ngx_int_t ngx_http_unbrotli_filter_init(ngx_conf_t *cf);


static ngx_command_t  ngx_http_unbrotli_commands[] = {

    { ngx_string("unbrotli"),
      NGX_HTTP_MAIN_CONF|NGX_HTTP_SRV_CONF|NGX_HTTP_LOC_CONF
#if (NGX_EXPR)
                        |NGX_HTTP_MAIN_WHEN_CONF|NGX_HTTP_SRV_WHEN_CONF
                        |NGX_HTTP_LOC_WHEN_CONF
#endif
                        |NGX_CONF_FLAG,
#if (NGX_EXPR)
      ngx_conf_set_conditional_flag_slot,
#else
      ngx_conf_set_flag_slot,
#endif
      NGX_HTTP_LOC_CONF_OFFSET,
      offsetof(ngx_http_unbrotli_conf_t, enable),
      NULL },

    { ngx_string("unbrotli_force"),
      NGX_HTTP_MAIN_CONF|NGX_HTTP_SRV_CONF|NGX_HTTP_LOC_CONF
#if (NGX_EXPR)
                        |NGX_HTTP_MAIN_WHEN_CONF|NGX_HTTP_SRV_WHEN_CONF
                        |NGX_HTTP_LOC_WHEN_CONF
#endif
                        |NGX_CONF_FLAG,
#if (NGX_EXPR)
      ngx_conf_set_conditional_flag_slot,
#else
      ngx_conf_set_flag_slot,
#endif
      NGX_HTTP_LOC_CONF_OFFSET,
      offsetof(ngx_http_unbrotli_conf_t, force),
      NULL },

    { ngx_string("unbrotli_buffers"),
      NGX_HTTP_MAIN_CONF|NGX_HTTP_SRV_CONF|NGX_HTTP_LOC_CONF|NGX_CONF_TAKE2,
      ngx_conf_set_bufs_slot,
      NGX_HTTP_LOC_CONF_OFFSET,
      offsetof(ngx_http_unbrotli_conf_t, bufs),
      NULL },

      ngx_null_command
};


static ngx_http_module_t  ngx_http_unbrotli_module_ctx = {
    NULL, /* preconfiguration */
    ngx_http_unbrotli_filter_init, /* postconfiguration */

    NULL, /* create main configuration */
    NULL, /* init main configuration */

    NULL, /* create server configuration */
    NULL, /* merge server configuration */

    ngx_http_unbrotli_create_conf, /* create location configuration */
    ngx_http_unbrotli_merge_conf /* merge location configuration */
};


ngx_module_t  ngx_http_unbrotli_filter_module = {
    NGX_MODULE_V1,
    &ngx_http_unbrotli_module_ctx, /* module context */
    ngx_http_unbrotli_commands, /* module directives */
    NGX_HTTP_MODULE, /* module type */
    NULL, /* init master */
    NULL, /* init module */
    NULL, /* init process */
    NULL, /* init thread */
    NULL, /* exit thread */
    NULL, /* exit process */
    NULL, /* exit master */
    NGX_MODULE_V1_PADDING
};


static ngx_http_output_header_filter_pt  ngx_http_next_header_filter;
static ngx_http_output_body_filter_pt    ngx_http_next_body_filter;
static ngx_buf_t                        ngx_http_unbrotli_empty_buf;


static ngx_int_t
ngx_http_unbrotli_header_filter(ngx_http_request_t *r)
{
    ngx_str_t                 *value;
    ngx_flag_t                 enabled, force;
    ngx_pool_cleanup_t        *cln;
    ngx_http_unbrotli_ctx_t   *ctx;
    ngx_http_unbrotli_conf_t  *conf;

    conf = ngx_http_get_module_loc_conf(r,
                                        ngx_http_unbrotli_filter_module);

#if (NGX_EXPR)
    enabled = ngx_http_get_expr_flag_value(r, conf->enable);
#else
    enabled = conf->enable;
#endif

    if (!enabled || r->headers_out.content_encoding == NULL
        || r->headers_out.content_range != NULL
        || r->headers_out.status == NGX_HTTP_PARTIAL_CONTENT
        || ngx_http_unbrotli_cache_control(r) != NGX_OK)
    {
        return ngx_http_next_header_filter(r);
    }

#if (NGX_EXPR)
    force = ngx_http_get_expr_flag_value(r, conf->force);
#else
    force = conf->force;
#endif

    value = &r->headers_out.content_encoding->value;
    if (value->len != sizeof("br") - 1
        || ngx_strncasecmp(value->data, (u_char *) "br", value->len) != 0)
    {
        return ngx_http_next_header_filter(r);
    }

    if (!force) {
        r->gzip_vary = 1;

        if (ngx_http_unbrotli_ok(r) == NGX_OK
            && ngx_http_unbrotli_policy(r) == NGX_OK)
        {
            return ngx_http_next_header_filter(r);
        }
    }

    ctx = ngx_pcalloc(r->pool, sizeof(ngx_http_unbrotli_ctx_t));
    if (ctx == NULL) {
        return NGX_ERROR;
    }

    cln = ngx_pool_cleanup_add(r->pool, 0);
    if (cln == NULL) {
        return NGX_ERROR;
    }

    ctx->request = r;
    ctx->conf = conf;
    ctx->last_out = &ctx->out;
    cln->handler = ngx_http_unbrotli_cleanup;
    cln->data = ctx;

    ngx_http_set_ctx(r, ctx, ngx_http_unbrotli_filter_module);
    r->filter_need_in_memory = 1;
    r->headers_out.content_encoding->hash = 0;
    r->headers_out.content_encoding = NULL;

    ngx_http_clear_content_length(r);
    ngx_http_clear_accept_ranges(r);
    ngx_http_weak_etag(r);

    return ngx_http_next_header_filter(r);
}


static ngx_int_t
ngx_http_unbrotli_body_filter(ngx_http_request_t *r, ngx_chain_t *in)
{
    off_t                     before_in, before_out;
    ngx_int_t                 rc;
    ngx_buf_t                *b;
    ngx_uint_t                blocked;
    ngx_chain_t              *cl, **ll;
    ngx_http_unbrotli_ctx_t  *ctx;

    ctx = ngx_http_get_module_ctx(r, ngx_http_unbrotli_filter_module);

    if (ctx == NULL || ctx->done || r->header_only) {
        return ngx_http_next_body_filter(r, in);
    }

    ngx_log_debug0(NGX_LOG_DEBUG_HTTP, r->connection->log, 0,
                   "http unbrotli filter");

    for (ll = &ctx->in; *ll; ll = &(*ll)->next) { /* void */ }

    for ( /* void */ ; in; in = in->next) {
        b = in->buf;

        if (ngx_buf_size(b) == 0) {
            if (!b->flush && !b->last_buf
                && (r == r->main || !b->last_in_chain))
            {
                continue;
            }

            b = ngx_http_unbrotli_control_buf(r->pool, b);
            if (b == NULL) {
                goto failed;
            }

        } else if (!ngx_buf_in_memory(b)) {
            ngx_log_error(NGX_LOG_ALERT, r->connection->log, 0,
                          "unbrotli filter received a file buffer");
            goto failed;
        }

        cl = ngx_alloc_chain_link(r->pool);
        if (cl == NULL) {
            goto failed;
        }

        cl->buf = b;
        cl->next = NULL;
        *ll = cl;
        ll = &cl->next;
    }

    if (!ctx->initialized) {
        if (ngx_http_unbrotli_init(ctx) != NGX_OK) {
            goto failed;
        }

        ctx->initialized = 1;
    }

    for ( ;; ) {
        blocked = 0;

        for ( ;; ) {
            if (ctx->in_buf == NULL) {
                if (ctx->in == NULL) {
                    break;
                }

                cl = ctx->in;
                ctx->in = cl->next;
                ctx->in_buf = cl->buf;
                ngx_free_chain(r->pool, cl);

                if (ctx->in_buf->last_buf
                    || (r != r->main && ctx->in_buf->last_in_chain))
                {
                    ctx->operation = NGX_HTTP_UNBROTLI_FINISH;

                } else if (ctx->in_buf->flush) {
                    ctx->operation = NGX_HTTP_UNBROTLI_FLUSH;

                } else {
                    ctx->operation = NGX_HTTP_UNBROTLI_PROCESS;
                }

                if (ngx_buf_size(ctx->in_buf) == 0
                    && ctx->operation == NGX_HTTP_UNBROTLI_PROCESS)
                {
                    ctx->in_buf = NULL;
                    continue;
                }
            }

            rc = ngx_http_unbrotli_get_buffer(ctx);
            if (rc == NGX_ERROR) {
                goto failed;
            }

            if (rc == NGX_AGAIN) {
                blocked = 1;
                break;
            }

            before_in = ctx->bytes_in;
            before_out = ctx->bytes_out;
            rc = ngx_http_unbrotli_process(ctx);

            if (rc == NGX_ERROR) {
                goto failed;
            }

            if (rc == NGX_OK
                && ctx->operation != NGX_HTTP_UNBROTLI_PROCESS)
            {
                if (ctx->operation == NGX_HTTP_UNBROTLI_FINISH) {
                    ctx->out_buf->last_buf = (r == r->main);
                    ctx->out_buf->last_in_chain = 1;
                    ctx->done = 1;
                    ngx_http_unbrotli_cleanup(ctx);

                } else {
                    ctx->out_buf->flush = 1;
                }

                if (ngx_http_unbrotli_output(ctx) != NGX_OK) {
                    goto failed;
                }

            } else if (ctx->out_buf->last == ctx->out_buf->end) {
                if (ngx_http_unbrotli_output(ctx) != NGX_OK) {
                    goto failed;
                }
            }

            if (rc == NGX_OK) {
                ctx->in_buf = NULL;

            } else if (before_in == ctx->bytes_in
                       && before_out == ctx->bytes_out)
            {
                ngx_log_error(NGX_LOG_ERR, r->connection->log, 0,
                              "unbrotli decoder made no progress");
                goto failed;
            }

            if (rc == NGX_AGAIN && ngx_buf_size(ctx->in_buf) == 0) {
                ctx->in_buf = &ngx_http_unbrotli_empty_buf;
            }

            if (ctx->done) {
                break;
            }
        }

        if (ctx->out_buf && ctx->out_buf->last != ctx->out_buf->pos) {
            if (ngx_http_unbrotli_output(ctx) != NGX_OK) {
                goto failed;
            }
        }

        rc = NGX_OK;

        if (ctx->out || ctx->busy) {
            rc = ngx_http_next_body_filter(r, ctx->out);
            if (rc == NGX_ERROR) {
                goto failed;
            }

            ngx_chain_update_chains(r->pool, &ctx->free, &ctx->busy, &ctx->out,
                         (ngx_buf_tag_t) &ngx_http_unbrotli_filter_module);
            ctx->last_out = &ctx->out;
        }

        if (ctx->done || !blocked) {
            return rc;
        }

        if (ctx->free == NULL) {
            return NGX_AGAIN;
        }
    }

failed:

    ctx->done = 1;
    ngx_http_unbrotli_cleanup(ctx);

    return NGX_ERROR;
}


static ngx_int_t
ngx_http_unbrotli_get_buffer(ngx_http_unbrotli_ctx_t *ctx)
{
    ngx_buf_t    *b;
    ngx_chain_t  *cl;

    if (ctx->out_buf) {
        return NGX_OK;
    }

    if (ctx->free) {
        cl = ctx->free;
        ctx->free = cl->next;
        b = cl->buf;
        ngx_free_chain(ctx->request->pool, cl);

    } else if (ctx->bufs < (ngx_uint_t) ctx->conf->bufs.num) {
        b = ngx_create_temp_buf(ctx->request->pool, ctx->conf->bufs.size);
        if (b == NULL) {
            return NGX_ERROR;
        }

        ctx->bufs++;

    } else {
        return NGX_AGAIN;
    }

    b->pos = b->start;
    b->last = b->start;
    b->tag = (ngx_buf_tag_t) &ngx_http_unbrotli_filter_module;
    b->temporary = 1;
    b->recycled = 1;
    b->flush = 0;
    b->sync = 0;
    b->last_buf = 0;
    b->last_in_chain = 0;

    ctx->out_buf = b;

    return NGX_OK;
}


/* A tagged empty buffer can be recycled while its control flags are pending. */

static ngx_buf_t *
ngx_http_unbrotli_control_buf(ngx_pool_t *pool, ngx_buf_t *src)
{
    ngx_buf_t  *b;

    b = ngx_calloc_buf(pool);
    if (b == NULL) {
        return NULL;
    }

    b->sync = 1;
    b->flush = src->flush;
    b->last_buf = src->last_buf;
    b->last_in_chain = src->last_in_chain;

    return b;
}


static ngx_int_t
ngx_http_unbrotli_output(ngx_http_unbrotli_ctx_t *ctx)
{
    ngx_chain_t  *cl;

    cl = ngx_alloc_chain_link(ctx->request->pool);
    if (cl == NULL) {
        return NGX_ERROR;
    }

    if (ctx->out_buf->pos == ctx->out_buf->last) {
        cl->buf = ngx_http_unbrotli_control_buf(ctx->request->pool,
                                                ctx->out_buf);
        if (cl->buf == NULL) {
            return NGX_ERROR;
        }

        ctx->out_buf->flush = 0;
        ctx->out_buf->last_buf = 0;
        ctx->out_buf->last_in_chain = 0;

    } else {
        cl->buf = ctx->out_buf;
        ctx->out_buf = NULL;
    }

    cl->next = NULL;
    *ctx->last_out = cl;
    ctx->last_out = &cl->next;

    return NGX_OK;
}


static ngx_int_t
ngx_http_unbrotli_result(ngx_http_unbrotli_ctx_t *ctx,
    ngx_flag_t more)
{
    if (ngx_buf_size(ctx->in_buf) || more) {
        return NGX_AGAIN;
    }

    if (ctx->operation == NGX_HTTP_UNBROTLI_FINISH && !ctx->complete) {
        ngx_log_error(NGX_LOG_ERR, ctx->request->connection->log, 0,
                      "truncated br response");
        return NGX_ERROR;
    }

    return NGX_OK;
}


static void
ngx_http_unbrotli_cleanup(void *data)
{
    ngx_http_unbrotli_ctx_t  *ctx = data;

    ngx_http_unbrotli_close(ctx);
    ctx->initialized = 0;
}


static ngx_int_t
ngx_http_unbrotli_init(ngx_http_unbrotli_ctx_t *ctx)
{
    ctx->state = BrotliDecoderCreateInstance(NULL, NULL, NULL);

    return ctx->state ? NGX_OK : NGX_ERROR;
}


static ngx_int_t
ngx_http_unbrotli_process(ngx_http_unbrotli_ctx_t *ctx)
{
    size_t          input, output, available_in;
    size_t          available_out;
    uint8_t        *next_out;
    const uint8_t  *next_in;
    BrotliDecoderResult                   rc;

    if (ctx->complete) {
        if (ngx_buf_size(ctx->in_buf)) {
            ngx_log_error(NGX_LOG_ERR, ctx->request->connection->log, 0,
                          "trailing data in br response");
            return NGX_ERROR;
        }

        return NGX_OK;
    }

    input = ngx_min(ngx_buf_size(ctx->in_buf), NGX_HTTP_UNBROTLI_CHUNK);
    output = ngx_min(ctx->out_buf->end - ctx->out_buf->last,
                     NGX_HTTP_UNBROTLI_CHUNK);
    available_in = input;
    available_out = output;
    next_in = input ? ctx->in_buf->pos : NULL;
    next_out = ctx->out_buf->last;

    rc = BrotliDecoderDecompressStream(ctx->state, &available_in, &next_in,
                                       &available_out, &next_out, NULL);
    if (input != available_in) {
        ctx->in_buf->pos += input - available_in;
        ctx->bytes_in += input - available_in;
    }

    ctx->out_buf->last += output - available_out;
    ctx->bytes_out += output - available_out;

    if (rc == BROTLI_DECODER_RESULT_ERROR) {
        ngx_log_error(NGX_LOG_ERR, ctx->request->connection->log, 0,
                      "BrotliDecoderDecompressStream() failed: %s",
                      BrotliDecoderErrorString(BrotliDecoderGetErrorCode(
                                                                 ctx->state)));
        return NGX_ERROR;
    }

    ctx->complete = (rc == BROTLI_DECODER_RESULT_SUCCESS);

    return ngx_http_unbrotli_result(ctx,
                                 rc == BROTLI_DECODER_RESULT_NEEDS_MORE_OUTPUT);
}


static void
ngx_http_unbrotli_close(ngx_http_unbrotli_ctx_t *ctx)
{
    if (ctx->state) {
        BrotliDecoderDestroyInstance(ctx->state);
        ctx->state = NULL;
    }
}


static ngx_int_t
ngx_http_unbrotli_ok(ngx_http_request_t *r)
{
    ngx_table_elt_t  *ae;

    if (r != r->main) {
        return NGX_DECLINED;
    }

    ae = r->headers_in.accept_encoding;
    if (ae == NULL) {
        return NGX_DECLINED;
    }

    if (ae->value.len < sizeof("br") - 1) {
        return NGX_DECLINED;
    }

    if (ngx_memcmp(ae->value.data, "br,", 3) != 0
        && ngx_http_unbrotli_accept_encoding(&ae->value) != NGX_OK)
    {
        return NGX_DECLINED;
    }

    return NGX_OK;
}


static ngx_int_t
ngx_http_unbrotli_accept_encoding(ngx_str_t *ae)
{
    u_char  *p, *start, *last;

    start = ae->data;
    last = start + ae->len;

    for ( ;; ) {
        p = ngx_strcasestrn(start, "br", 2 - 1);
        if (p == NULL) {
            return NGX_DECLINED;
        }

        if (p == start || (*(p - 1) == ',' || *(p - 1) == ' ')) {
            break;
        }

        start = p + 2;
    }

    p += 2;

    while (p < last) {
        switch (*p++) {
        case ',':
            return NGX_OK;
        case ';':
            goto quantity;
        case ' ':
            continue;
        default:
            return NGX_DECLINED;
        }
    }

    return NGX_OK;

quantity:

    while (p < last) {
        switch (*p++) {
        case 'q':
        case 'Q':
            goto equal;
        case ' ':
            continue;
        default:
            return NGX_DECLINED;
        }
    }

    return NGX_OK;

equal:

    if (p + 2 > last || *p++ != '=') {
        return NGX_DECLINED;
    }

    if (ngx_http_unbrotli_quantity(p, last) == 0) {
        return NGX_DECLINED;
    }

    return NGX_OK;
}


static ngx_uint_t
ngx_http_unbrotli_quantity(u_char *p, u_char *last)
{
    u_char      c;
    ngx_uint_t  n, q;

    c = *p++;

    if (c != '0' && c != '1') {
        return 0;
    }

    q = (c - '0') * 100;

    if (p == last) {
        return q;
    }

    c = *p++;

    if (c == ',' || c == ' ') {
        return q;
    }

    if (c != '.') {
        return 0;
    }

    n = 0;

    while (p < last) {
        c = *p++;

        if (c == ',' || c == ' ') {
            break;
        }

        if (c >= '0' && c <= '9') {
            q += c - '0';
            n++;
            continue;
        }

        return 0;
    }

    if (q > 100 || n > 3) {
        return 0;
    }

    return q;
}


static ngx_int_t
ngx_http_unbrotli_cache_control(ngx_http_request_t *r)
{
    u_char           *p, *last, *start;
    ngx_uint_t        i, quoted;
    ngx_list_part_t  *part;
    ngx_table_elt_t  *h;

    part = &r->headers_out.headers.part;
    h = part->elts;

    for (i = 0; /* void */; i++) {
        if (i >= part->nelts) {
            if (part->next == NULL) {
                break;
            }

            part = part->next;
            h = part->elts;
            i = 0;
        }

        if (h[i].hash == 0
            || h[i].key.len != sizeof("Cache-Control") - 1
            || ngx_strncasecmp(h[i].key.data, (u_char *) "Cache-Control",
                               sizeof("Cache-Control") - 1) != 0)
        {
            continue;
        }

        p = h[i].value.data;
        last = p + h[i].value.len;

        while (p < last) {
            while (p < last && (*p == ' ' || *p == '\t' || *p == ',')) {
                p++;
            }

            start = p;

            while (p < last && *p != ' ' && *p != '\t'
                   && *p != ',' && *p != '=')
            {
                p++;
            }

            if (p - start == sizeof("no-transform") - 1
                && ngx_strncasecmp(start, (u_char *) "no-transform",
                                   sizeof("no-transform") - 1) == 0)
            {
                return NGX_DECLINED;
            }

            quoted = 0;

            while (p < last) {
                if (*p == ',' && !quoted) {
                    p++;
                    break;
                }

                if (*p == '"') {
                    quoted = !quoted;

                } else if (*p == '\\' && quoted && p + 1 < last) {
                    p++;
                }

                p++;
            }
        }
    }

    return NGX_OK;
}


static ngx_int_t
ngx_http_unbrotli_policy(ngx_http_request_t *r)
{
    time_t                     date, expires;
    ngx_uint_t                 p;
    ngx_table_elt_t           *e, *d, *cc;
    ngx_http_core_loc_conf_t  *clcf;

    static ngx_str_t  no_cache = ngx_string("no-cache");
    static ngx_str_t  no_store = ngx_string("no-store");
    static ngx_str_t  private = ngx_string("private");

    if (ngx_http_unbrotli_cache_control(r) != NGX_OK) {
        return NGX_DECLINED;
    }

    clcf = ngx_http_get_module_loc_conf(r, ngx_http_core_module);

    if (r->http_version < clcf->gzip_http_version
        || (r->headers_in.msie6 && clcf->gzip_disable_msie6))
    {
        return NGX_DECLINED;
    }

#if (NGX_HTTP_DEGRADATION)
    if (clcf->gzip_disable_degradation && ngx_http_degraded(r)) {
        return NGX_DECLINED;
    }

#endif

    if (r->headers_in.via == NULL) {
        goto ok;
    }

    p = clcf->gzip_proxied;

    if (p & NGX_HTTP_GZIP_PROXIED_OFF) {
        return NGX_DECLINED;
    }

    if (p & NGX_HTTP_GZIP_PROXIED_ANY) {
        goto ok;
    }

    if (r->headers_in.authorization && (p & NGX_HTTP_GZIP_PROXIED_AUTH)) {
        goto ok;
    }

    e = r->headers_out.expires;

    if (e) {
        if (!(p & NGX_HTTP_GZIP_PROXIED_EXPIRED)) {
            return NGX_DECLINED;
        }

        expires = ngx_parse_http_time(e->value.data, e->value.len);
        if (expires == NGX_ERROR) {
            return NGX_DECLINED;
        }

        d = r->headers_out.date;

        if (d) {
            date = ngx_parse_http_time(d->value.data, d->value.len);
            if (date == NGX_ERROR) {
                return NGX_DECLINED;
            }

        } else {
            date = ngx_time();
        }

        if (expires < date) {
            goto ok;
        }

        return NGX_DECLINED;
    }

    cc = r->headers_out.cache_control;

    if (cc) {
        if ((p & NGX_HTTP_GZIP_PROXIED_NO_CACHE)
            && ngx_http_parse_multi_header_lines(r, cc, &no_cache, NULL))
        {
            goto ok;
        }

        if ((p & NGX_HTTP_GZIP_PROXIED_NO_STORE)
            && ngx_http_parse_multi_header_lines(r, cc, &no_store, NULL))
        {
            goto ok;
        }

        if ((p & NGX_HTTP_GZIP_PROXIED_PRIVATE)
            && ngx_http_parse_multi_header_lines(r, cc, &private, NULL))
        {
            goto ok;
        }

        return NGX_DECLINED;
    }

    if ((p & NGX_HTTP_GZIP_PROXIED_NO_LM) && r->headers_out.last_modified) {
        return NGX_DECLINED;
    }

    if ((p & NGX_HTTP_GZIP_PROXIED_NO_ETAG) && r->headers_out.etag) {
        return NGX_DECLINED;
    }

ok:

#if (NGX_PCRE)
    if (clcf->gzip_disable && r->headers_in.user_agent
        && ngx_regex_exec_array(clcf->gzip_disable,
                                &r->headers_in.user_agent->value,
                                r->connection->log)
           != NGX_DECLINED)
    {
        return NGX_DECLINED;
    }

#endif

    return NGX_OK;
}


static void *
ngx_http_unbrotli_create_conf(ngx_conf_t *cf)
{
    ngx_http_unbrotli_conf_t  *conf;

    conf = ngx_pcalloc(cf->pool, sizeof(ngx_http_unbrotli_conf_t));
    if (conf == NULL) {
        return NULL;
    }

    /*
     * set by ngx_pcalloc():
     *
     *     conf->bufs.num = 0;
     */

#if (NGX_EXPR)
    conf->enable = NGX_CONF_UNSET_PTR;
    conf->force = NGX_CONF_UNSET_PTR;
#else
    conf->enable = NGX_CONF_UNSET;
    conf->force = NGX_CONF_UNSET;
#endif

    return conf;
}


static char *
ngx_http_unbrotli_merge_conf(ngx_conf_t *cf, void *parent, void *child)
{
    ngx_http_unbrotli_conf_t *prev = parent;
    ngx_http_unbrotli_conf_t *conf = child;

#if (NGX_EXPR)
    if (ngx_conf_merge_expr_flag_value(cf, &conf->enable,
                                       prev->enable, 0) != NGX_OK)
    {
        return NGX_CONF_ERROR;
    }

    if (ngx_conf_merge_expr_flag_value(cf, &conf->force,
                                       prev->force, 0) != NGX_OK)
    {
        return NGX_CONF_ERROR;
    }
#else
    ngx_conf_merge_value(conf->enable, prev->enable, 0);
    ngx_conf_merge_value(conf->force, prev->force, 0);
#endif

    ngx_conf_merge_bufs_value(conf->bufs, prev->bufs,
                              (128 * 1024) / ngx_pagesize, ngx_pagesize);

    return NGX_CONF_OK;
}


static ngx_int_t
ngx_http_unbrotli_filter_init(ngx_conf_t *cf)
{
    ngx_http_next_header_filter = ngx_http_top_header_filter;
    ngx_http_top_header_filter = ngx_http_unbrotli_header_filter;

    ngx_http_next_body_filter = ngx_http_top_body_filter;
    ngx_http_top_body_filter = ngx_http_unbrotli_body_filter;

    return NGX_OK;
}
