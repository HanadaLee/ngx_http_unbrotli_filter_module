# Name
ngx_http_unbrotli_filter_module is a filter that decompresses responses with “Content-Encoding: br” for clients that do not support “brotli” encoding method. The module will be useful when it is desirable to store data compressed to save space and reduce I/O costs.

# Table of Content

- [Name](#name)
- [Table of Content](#table-of-content)
- [Status](#status)
- [Synopsis](#synopsis)
- [Installation](#installation)
- [Directives](#directives)
  - [unbrotli](#unbrotli)
  - [unbrotli\_force](#unbrotli_force)
  - [unbrotli\_buffers](#unbrotli_buffers)
- [Author](#author)

# Status

This Nginx module is currently considered experimental.

# Synopsis

```nginx
server {
    listen 127.0.0.1:8080;
    server_name localhost;

    location / {
        # enable brotli decompression for clients that do not support brotli compression
        unbrotli on;

        proxy_pass http://foo.com;
    }
}
```

# Installation

To use theses modules, configure your nginx branch with `--add-module=/path/to/ngx_http_unbrotli_filter_module`. Additionally, you need to pre-build the brotli decompression library. Set `BROTLI_DIR` to its installation prefix; the default is `/usr/local/brotli`.

# Directives

## unbrotli

**Syntax:** *unbrotli on | off;*

**Default:** *unbrotli off;*

**Context:** *http, server, location, when*

Enables or disables decompression of brotli compressed responses for clients that lack brotli support.
When built with `ngx_expr_module`, this directive can also be configured
inside a `when` block.

## unbrotli_force

**Syntax:** *unbrotli_force on | off;*

**Default:** *unbrotli_force off;*

**Context:** *http, server, location, when*

When enabled, decompresses brotli responses without checking whether the
client accepts brotli. Responses without `Content-Encoding: br` are not
affected. When built with `ngx_expr_module`, this directive can also be
configured inside a `when` block.

## unbrotli_buffers

**Syntax:** *unbrotli_buffers number size;*

**Default:** *unbrotli_buffers 32 4k | 16 8k;*

**Context:** *http, server, location*

Sets the number and size of buffers used to decompress a response. By default, the buffer size is equal to one memory page. This is either 4K or 8K, depending on a platform.

# Author

[clyfish](https://github.com/clyfish)

This module is forked from [ngx_unbrotli](https://github.com/clyfish/ngx_unbrotli)


# Compatibility

Decompression respects the core `gzip_http_version`, `gzip_proxied`, and `gzip_disable` settings when determining whether to preserve an accepted encoding. `unbrotli_force on` bypasses that client check.

Responses with `Cache-Control: no-transform`, partial responses, and stacked content encodings are passed through. Invalid or incomplete streams terminate the response. Trailing data and concatenated Brotli streams are rejected.

The filter runs before content filters such as `sub_filter` and supports both proxy buffering modes. The decoder is released when processing finishes or the request is cancelled.

# Testing

`util/run-tests.sh` runs the existing suite and `t/parity/` using [nginx-tests](https://github.com/nginx/nginx-tests). Tests cover slow clients, cancellation, partial responses, malformed streams, and decompression followed by content replacement and gzip compression.
