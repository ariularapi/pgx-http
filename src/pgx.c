#include "postgres.h"
#include "fmgr.h"
#include "utils/builtins.h"
#include "utils/jsonb.h"
#include "utils/numeric.h"
#include "lib/stringinfo.h"

#include <curl/curl.h>
#include <ctype.h>

PG_MODULE_MAGIC;

typedef struct CurlBuffer
{
    char   *data;
    size_t  len;
} CurlBuffer;

typedef struct ResponseHeader
{
    char                  *name;
    char                  *value;
    struct ResponseHeader *next;
} ResponseHeader;

static size_t pgx_curl_write_cb(void *contents, size_t size, size_t nmemb, void *userp);
static size_t pgx_curl_header_cb(char *buffer, size_t size, size_t nitems, void *userdata);
static void append_buffer(CurlBuffer *buffer, const char *data, size_t len);
static void add_response_header(ResponseHeader **headers, const char *name, size_t name_len, const char *value, size_t value_len);
static void free_response_headers(ResponseHeader *headers);
static char *trim_and_copy(const char *value, size_t len);
static char *build_request_url(const char *host, int32 port, const char *endpoint, const char *params_or_body, const char *method, bool use_https);
static struct curl_slist *build_request_headers(Jsonb *headers_jsonb, bool add_json_content_type);
static char *jsonb_to_cstring_value(Jsonb *jsonb);
static char *jsonb_value_to_text_cstring(const JsonbValue *value);
static Jsonb *build_result_jsonb(long status_code, ResponseHeader *headers, const char *body, size_t body_len);
static Jsonb *perform_http_request(const char *host, int32 port, const char *endpoint, const char *method, const char *params_or_body, Jsonb *headers_jsonb, bool use_https, int32 timeout_seconds, bool body_is_json);

PG_FUNCTION_INFO_V1(http_request);
PG_FUNCTION_INFO_V1(http_request_json);

Datum
http_request(PG_FUNCTION_ARGS)
{
    text   *host_text = PG_GETARG_TEXT_PP(0);
    int32   port = PG_GETARG_INT32(1);
    text   *endpoint_text = PG_GETARG_TEXT_PP(2);
    text   *method_text = PG_GETARG_TEXT_PP(3);
    text   *body_text = PG_ARGISNULL(4) ? NULL : PG_GETARG_TEXT_PP(4);
    Jsonb  *headers_jsonb = PG_ARGISNULL(5) ? NULL : PG_GETARG_JSONB_P(5);
    bool    use_https = PG_GETARG_BOOL(6);
    int32   timeout_seconds = PG_GETARG_INT32(7);
    char   *host = text_to_cstring(host_text);
    char   *endpoint = text_to_cstring(endpoint_text);
    char   *method = text_to_cstring(method_text);
    char   *params_or_body = body_text ? text_to_cstring(body_text) : NULL;
    Jsonb  *result;

    result = perform_http_request(host, port, endpoint, method, params_or_body,
                                  headers_jsonb, use_https, timeout_seconds, false);

    PG_RETURN_JSONB_P(result);
}

Datum
http_request_json(PG_FUNCTION_ARGS)
{
    text   *host_text = PG_GETARG_TEXT_PP(0);
    int32   port = PG_GETARG_INT32(1);
    text   *endpoint_text = PG_GETARG_TEXT_PP(2);
    text   *method_text = PG_GETARG_TEXT_PP(3);
    Jsonb  *body_jsonb = PG_ARGISNULL(4) ? NULL : PG_GETARG_JSONB_P(4);
    Jsonb  *headers_jsonb = PG_ARGISNULL(5) ? NULL : PG_GETARG_JSONB_P(5);
    bool    use_https = PG_GETARG_BOOL(6);
    int32   timeout_seconds = PG_GETARG_INT32(7);
    char   *host = text_to_cstring(host_text);
    char   *endpoint = text_to_cstring(endpoint_text);
    char   *method = text_to_cstring(method_text);
    char   *json_body = body_jsonb ? jsonb_to_cstring_value(body_jsonb) : NULL;
    Jsonb  *result;

    result = perform_http_request(host, port, endpoint, method, json_body,
                                  headers_jsonb, use_https, timeout_seconds, true);

    PG_RETURN_JSONB_P(result);
}

static Jsonb *
perform_http_request(const char *host, int32 port, const char *endpoint,
                     const char *method, const char *params_or_body,
                     Jsonb *headers_jsonb, bool use_https,
                     int32 timeout_seconds, bool body_is_json)
{
    CURL               *curl;
    CURLcode            curl_rc;
    CurlBuffer          response_body = {0};
    ResponseHeader     *response_headers = NULL;
    struct curl_slist  *request_headers = NULL;
    char               *url;
    Jsonb              *result;
    char                curl_error[CURL_ERROR_SIZE];
    bool                method_has_body = false;
    bool                method_uses_query = false;
    char               *method_upper;
    size_t              i;

    if (host == NULL || host[0] == '\0')
        ereport(ERROR, (errmsg("host must not be empty")));

    if (port <= 0 || port > 65535)
        ereport(ERROR, (errmsg("port must be between 1 and 65535")));

    if (timeout_seconds <= 0)
        ereport(ERROR, (errmsg("timeout_seconds must be greater than 0")));

    method_upper = pstrdup(method);
    for (i = 0; method_upper[i] != '\0'; i++)
        method_upper[i] = (char) toupper((unsigned char) method_upper[i]);

    method_has_body = (strcmp(method_upper, "POST") == 0 ||
                       strcmp(method_upper, "PUT") == 0 ||
                       strcmp(method_upper, "PATCH") == 0 ||
                       strcmp(method_upper, "DELETE") == 0);
    method_uses_query = (strcmp(method_upper, "GET") == 0 ||
                         strcmp(method_upper, "HEAD") == 0);

    url = build_request_url(host, port, endpoint,
                            method_uses_query ? params_or_body : NULL,
                            method_upper, use_https);

    if (curl_global_init(CURL_GLOBAL_DEFAULT) != CURLE_OK)
        ereport(ERROR, (errmsg("curl_global_init failed")));

    curl = curl_easy_init();
    if (curl == NULL)
    {
        curl_global_cleanup();
        ereport(ERROR, (errmsg("curl_easy_init failed")));
    }

    curl_error[0] = '\0';
    request_headers = build_request_headers(headers_jsonb, body_is_json);

    curl_easy_setopt(curl, CURLOPT_ERRORBUFFER, curl_error);
    curl_easy_setopt(curl, CURLOPT_URL, url);
    curl_easy_setopt(curl, CURLOPT_CUSTOMREQUEST, method_upper);
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, (long) timeout_seconds);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, (long) timeout_seconds);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, pgx_curl_write_cb);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, (void *) &response_body);
    curl_easy_setopt(curl, CURLOPT_HEADERFUNCTION, pgx_curl_header_cb);
    curl_easy_setopt(curl, CURLOPT_HEADERDATA, (void *) &response_headers);
    curl_easy_setopt(curl, CURLOPT_USERAGENT, "pgx/0.1.0");

    if (request_headers != NULL)
        curl_easy_setopt(curl, CURLOPT_HTTPHEADER, request_headers);

    if (strcmp(method_upper, "HEAD") == 0)
        curl_easy_setopt(curl, CURLOPT_NOBODY, 1L);

    if (method_has_body && params_or_body != NULL)
    {
        curl_easy_setopt(curl, CURLOPT_POSTFIELDS, params_or_body);
        curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE, (long) strlen(params_or_body));
    }

    curl_rc = curl_easy_perform(curl);
    if (curl_rc != CURLE_OK)
    {
        const char *detail = (curl_error[0] != '\0') ? curl_error : curl_easy_strerror(curl_rc);

        curl_slist_free_all(request_headers);
        curl_easy_cleanup(curl);
        curl_global_cleanup();
        free_response_headers(response_headers);

        ereport(ERROR, (errmsg("HTTP request failed"), errdetail("%s", detail)));
    }

    {
        long status_code = 0;

        curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status_code);
        result = build_result_jsonb(status_code, response_headers,
                                    response_body.data ? response_body.data : "",
                                    response_body.len);
    }

    curl_slist_free_all(request_headers);
    curl_easy_cleanup(curl);
    curl_global_cleanup();
    free_response_headers(response_headers);

    return result;
}

static size_t
pgx_curl_write_cb(void *contents, size_t size, size_t nmemb, void *userp)
{
    size_t      total = size * nmemb;
    CurlBuffer *buffer = (CurlBuffer *) userp;

    append_buffer(buffer, (const char *) contents, total);
    return total;
}

static size_t
pgx_curl_header_cb(char *buffer, size_t size, size_t nitems, void *userdata)
{
    size_t           total = size * nitems;
    ResponseHeader **headers = (ResponseHeader **) userdata;
    const char      *colon;
    size_t           name_len;
    size_t           value_len;

    if (total < 2)
        return total;

    if (strncmp(buffer, "HTTP/", 5) == 0)
        return total;

    colon = memchr(buffer, ':', total);
    if (colon == NULL)
        return total;

    name_len = (size_t) (colon - buffer);
    value_len = total - name_len - 1;

    add_response_header(headers, buffer, name_len, colon + 1, value_len);
    return total;
}

static void
append_buffer(CurlBuffer *buffer, const char *data, size_t len)
{
    if (len == 0)
        return;

    if (buffer->data == NULL)
    {
        buffer->data = palloc(len + 1);
        memcpy(buffer->data, data, len);
        buffer->len = len;
    }
    else
    {
        buffer->data = repalloc(buffer->data, buffer->len + len + 1);
        memcpy(buffer->data + buffer->len, data, len);
        buffer->len += len;
    }

    buffer->data[buffer->len] = '\0';
}

static void
add_response_header(ResponseHeader **headers, const char *name, size_t name_len,
                    const char *value, size_t value_len)
{
    ResponseHeader *current;
    char           *name_copy;
    char           *value_copy;

    if (name_len == 0)
        return;

    name_copy = pnstrdup(name, name_len);
    value_copy = trim_and_copy(value, value_len);

    for (current = *headers; current != NULL; current = current->next)
    {
        if (pg_strcasecmp(current->name, name_copy) == 0)
        {
            StringInfoData merged;

            initStringInfo(&merged);
            appendStringInfoString(&merged, current->value);
            if (value_copy[0] != '\0')
                appendStringInfo(&merged, ", %s", value_copy);

            current->value = repalloc(current->value, merged.len + 1);
            memcpy(current->value, merged.data, merged.len + 1);
            pfree(name_copy);
            pfree(value_copy);
            pfree(merged.data);
            return;
        }
    }

    current = palloc0(sizeof(ResponseHeader));
    current->name = name_copy;
    current->value = value_copy;
    current->next = *headers;
    *headers = current;
}

static void
free_response_headers(ResponseHeader *headers)
{
    while (headers != NULL)
    {
        ResponseHeader *next = headers->next;

        pfree(headers->name);
        pfree(headers->value);
        pfree(headers);
        headers = next;
    }
}

static char *
trim_and_copy(const char *value, size_t len)
{
    size_t start = 0;
    size_t end = len;

    while (start < len && isspace((unsigned char) value[start]))
        start++;

    while (end > start && isspace((unsigned char) value[end - 1]))
        end--;

    return pnstrdup(value + start, end - start);
}

static char *
build_request_url(const char *host, int32 port, const char *endpoint,
                  const char *params_or_body, const char *method, bool use_https)
{
    StringInfoData url;
    const char    *scheme = use_https ? "https" : "http";
    bool           endpoint_has_leading_slash = (endpoint != NULL && endpoint[0] == '/');

    initStringInfo(&url);
    appendStringInfo(&url, "%s://%s:%d", scheme, host, port);

    if (endpoint == NULL || endpoint[0] == '\0')
        appendStringInfoChar(&url, '/');
    else if (endpoint_has_leading_slash)
        appendStringInfoString(&url, endpoint);
    else
        appendStringInfo(&url, "/%s", endpoint);

    if (params_or_body != NULL &&
        params_or_body[0] != '\0' &&
        (strcmp(method, "GET") == 0 || strcmp(method, "HEAD") == 0))
    {
        appendStringInfoChar(&url, strchr(url.data, '?') == NULL ? '?' : '&');
        appendStringInfoString(&url, params_or_body);
    }

    return url.data;
}

static struct curl_slist *
build_request_headers(Jsonb *headers_jsonb, bool add_json_content_type)
{
    struct curl_slist *headers = NULL;
    bool               has_content_type = false;

    if (headers_jsonb != NULL)
    {
        JsonbIterator *it;
        JsonbValue     value;
        JsonbValue     key;
        int            token;
        bool           expecting_value = false;

        if (!JB_ROOT_IS_OBJECT(headers_jsonb))
            ereport(ERROR,
                    (errmsg("headers must be a jsonb object"),
                     errdetail("Example: '{\"Authorization\":\"Bearer token\"}'::jsonb")));

        it = JsonbIteratorInit(&headers_jsonb->root);

        while ((token = JsonbIteratorNext(&it, &value, false)) != WJB_DONE)
        {
            if (token == WJB_BEGIN_OBJECT || token == WJB_END_OBJECT)
                continue;

            if (token == WJB_KEY)
            {
                key = value;
                expecting_value = true;
                continue;
            }

            if (expecting_value && token == WJB_VALUE)
            {
                char           *header_name = pnstrdup(key.val.string.val, key.val.string.len);
                char           *header_value = jsonb_value_to_text_cstring(&value);
                StringInfoData  line;

                if (pg_strcasecmp(header_name, "Content-Type") == 0)
                    has_content_type = true;

                initStringInfo(&line);
                appendStringInfo(&line, "%s: %s", header_name, header_value);
                headers = curl_slist_append(headers, line.data);

                pfree(header_name);
                pfree(header_value);
                pfree(line.data);
                expecting_value = false;
            }
        }
    }

    if (add_json_content_type && !has_content_type)
        headers = curl_slist_append(headers, "Content-Type: application/json");

    return headers;
}

static char *
jsonb_to_cstring_value(Jsonb *jsonb)
{
    return JsonbToCString(NULL, &jsonb->root, VARSIZE_ANY_EXHDR(jsonb));
}

static char *
jsonb_value_to_text_cstring(const JsonbValue *value)
{
    switch (value->type)
    {
        case jbvNull:
            return pstrdup("");
        case jbvString:
            return pnstrdup(value->val.string.val, value->val.string.len);
        case jbvBool:
            return pstrdup(value->val.boolean ? "true" : "false");
        case jbvNumeric:
            return DatumGetCString(DirectFunctionCall1(numeric_out,
                                                       PointerGetDatum(value->val.numeric)));
        default:
            ereport(ERROR,
                    (errmsg("headers jsonb values must be scalar"),
                     errdetail("Nested arrays or objects are not supported in headers.")));
    }

    return NULL;
}

static Jsonb *
build_result_jsonb(long status_code, ResponseHeader *headers, const char *body, size_t body_len)
{
    JsonbParseState *state = NULL;
    JsonbValue       key;
    JsonbValue       val;
    Datum            numeric_status = DirectFunctionCall1(int8_numeric, Int64GetDatum((int64) status_code));
    ResponseHeader  *header;
    char            *body_copy = pnstrdup(body, body_len);

    pushJsonbValue(&state, WJB_BEGIN_OBJECT, NULL);

    key.type = jbvString;
    key.val.string.val = "status_code";
    key.val.string.len = strlen("status_code");
    pushJsonbValue(&state, WJB_KEY, &key);

    val.type = jbvNumeric;
    val.val.numeric = DatumGetNumeric(numeric_status);
    pushJsonbValue(&state, WJB_VALUE, &val);

    key.val.string.val = "headers";
    key.val.string.len = strlen("headers");
    pushJsonbValue(&state, WJB_KEY, &key);
    pushJsonbValue(&state, WJB_BEGIN_OBJECT, NULL);

    for (header = headers; header != NULL; header = header->next)
    {
        JsonbValue header_key;
        JsonbValue header_val;

        header_key.type = jbvString;
        header_key.val.string.val = header->name;
        header_key.val.string.len = strlen(header->name);
        pushJsonbValue(&state, WJB_KEY, &header_key);

        header_val.type = jbvString;
        header_val.val.string.val = header->value;
        header_val.val.string.len = strlen(header->value);
        pushJsonbValue(&state, WJB_VALUE, &header_val);
    }

    pushJsonbValue(&state, WJB_END_OBJECT, NULL);

    key.val.string.val = "body";
    key.val.string.len = strlen("body");
    pushJsonbValue(&state, WJB_KEY, &key);

    val.type = jbvString;
    val.val.string.val = body_copy;
    val.val.string.len = body_len;
    pushJsonbValue(&state, WJB_VALUE, &val);

    val = *pushJsonbValue(&state, WJB_END_OBJECT, NULL);
    return JsonbValueToJsonb(&val);
}
