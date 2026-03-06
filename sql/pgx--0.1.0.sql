CREATE FUNCTION http_request(
    host text,
    port integer,
    endpoint text,
    method text,
    params_or_body text DEFAULT NULL,
    headers jsonb DEFAULT NULL,
    use_https boolean DEFAULT false,
    timeout_seconds integer DEFAULT 30
)
RETURNS jsonb
AS 'MODULE_PATHNAME', 'http_request'
LANGUAGE C
VOLATILE
PARALLEL UNSAFE;

CREATE FUNCTION http_request(
    host text,
    port integer,
    endpoint text,
    method text,
    body jsonb DEFAULT NULL,
    headers jsonb DEFAULT NULL,
    use_https boolean DEFAULT false,
    timeout_seconds integer DEFAULT 30
)
RETURNS jsonb
AS 'MODULE_PATHNAME', 'http_request_json'
LANGUAGE C
VOLATILE
PARALLEL UNSAFE;
