# pgx-http

`pgx-http` is a PostgreSQL extension written in C with PGXS that sends HTTP/HTTPS requests from SQL using libcurl.

## Features

- General-purpose `http_request(...)` function for query strings, plain text bodies, and JSON bodies.
- Supports both `http` and `https`.
- Optional request headers via a `jsonb` object.
- Always returns `jsonb` with this structure:
  - `status_code`
  - `headers`
  - `body`

## Function Signatures

```sql
http_request(
    host text,
    port integer,
    endpoint text,
    method text,
    params_or_body text DEFAULT NULL,
    headers jsonb DEFAULT NULL,
    use_https boolean DEFAULT false,
    timeout_seconds integer DEFAULT 30
) returns jsonb

http_request(
    host text,
    port integer,
    endpoint text,
    method text,
    body jsonb DEFAULT NULL,
    headers jsonb DEFAULT NULL,
    use_https boolean DEFAULT false,
    timeout_seconds integer DEFAULT 30
) returns jsonb
```

Behavior notes:

- For `GET` and `HEAD`, `params_or_body` is appended to the URL as-is as a query string.
- For `POST`, `PUT`, `PATCH`, and `DELETE`, `params_or_body` is sent as the request body.
- The `jsonb` overload automatically adds `Content-Type: application/json` if it is not already provided.
- `headers` must be a `jsonb` object, for example `'{"Authorization":"Bearer abc"}'::jsonb`.
- The response `body` is returned as a raw string. If the endpoint returns binary or non-text content, it is not suitable for JSON text processing.

## Local Linux Build

1. Install PostgreSQL development headers and libcurl.

```bash
sudo apt update
sudo apt install -y build-essential curl libcurl4-openssl-dev postgresql-server-dev-16
```

2. Change to the project directory.

```bash
cd /path/to/codex-pgx
```

3. Build the extension.

```bash
make clean
make
```

4. Install it into PostgreSQL.

```bash
sudo make install
```

5. Enable the extension in the target database.

If the files have already been installed into the correct PostgreSQL directories, run:

```sql
CREATE EXTENSION pgx;
```

To replace an existing installation:

```sql
DROP EXTENSION IF EXISTS pgx CASCADE;
CREATE EXTENSION pgx;
```

## Troubleshooting `pg_config not found`

Common error:

```text
make: pg_config: No such file or directory
make: *** No targets. Stop.
```

Cause: PostgreSQL development packages are not installed, or `pg_config` is not in `PATH`.

Linux fix:

```bash
sudo apt install -y postgresql-server-dev-16
which pg_config
pg_config --version
```

If PostgreSQL is installed in a non-standard location, pass the path explicitly:

```bash
make PG_CONFIG=/usr/lib/postgresql/16/bin/pg_config
```

## Troubleshooting `MODULE_PATHNAME`

If you see this error:

```text
ERROR: could not access file "MODULE_PATHNAME": No such file or directory
```

The most common causes are:

- `pgx.control` does not contain `module_pathname = '$libdir/pgx'`
- `make install` has not been run after the build
- The `.so` file has not been copied into PostgreSQL's library directory

Fix:

1. Make sure the control file contains:

```text
module_pathname = '$libdir/pgx'
```

2. Rebuild and reinstall:

```bash
make clean
make
sudo make install
```

3. In PostgreSQL, drop and recreate the extension:

```sql
DROP EXTENSION IF EXISTS pgx CASCADE;
CREATE EXTENSION pgx;
```

## Quick Rebuild After Source Changes

On Linux or inside the PostgreSQL container:

```bash
make clean
make
sudo make install
```

If `CREATE EXTENSION` has already been run before:

```sql
DROP EXTENSION IF EXISTS pgx CASCADE;
CREATE EXTENSION pgx;
```

## HTTP Examples

GET with a query string:

```sql
SELECT http_request(
    'httpbin.org',
    80,
    '/get',
    'GET',
    'foo=bar&x=1',
    '{"Accept":"application/json"}'::jsonb,
    false,
    30
);
```

POST with a plain text body:

```sql
SELECT http_request(
    'httpbin.org',
    80,
    '/post',
    'POST',
    'name=codex&lang=c',
    '{"Content-Type":"application/x-www-form-urlencoded"}'::jsonb,
    false,
    30
);
```

## HTTPS Example

```sql
SELECT http_request(
    'httpbin.org',
    443,
    '/headers',
    'GET',
    NULL,
    '{"Authorization":"Bearer demo-token"}'::jsonb,
    true,
    30
);
```

## JSON Body Example

```sql
SELECT http_request(
    'httpbin.org',
    443,
    '/post',
    'POST',
    '{"message":"hello","source":"postgres"}'::jsonb,
    '{"Accept":"application/json"}'::jsonb,
    true,
    30
);
```

Example response:

```json
{
  "status_code": 200,
  "headers": {
    "content-type": "application/json"
  },
  "body": "{\"ok\":true}"
}
```
