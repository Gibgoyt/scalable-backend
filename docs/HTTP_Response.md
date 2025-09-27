# HTTP Response Handling in uWebSockets

## Overview

This document explains how to properly handle HTTP responses in uWebSockets, based on analysis of the uWebSockets source code and implementation experience.

## Key Concepts

### Response Object Methods

The `HttpResponse` object provides several key methods for building responses:

- `writeStatus(std::string_view status)` - Sets the HTTP status line
- `writeHeader(std::string_view key, std::string_view value)` - Adds HTTP headers
- `end(std::string_view data)` - Sends the response body and closes the connection

### Critical Order of Operations

**IMPORTANT**: The order of method calls is crucial for correct HTTP status codes.

#### ❌ WRONG - This will always return 200 OK:
```cpp
res->writeHeader("Content-Type", "application/json")
   ->writeStatus("404 Not Found")  // This will be ignored!
   ->end(response.dump());
```

#### ✅ CORRECT - This will return the proper status:
```cpp
res->writeStatus("404 Not Found")
   ->writeHeader("Content-Type", "application/json")
   ->end(response.dump());
```

### Why Order Matters

From the uWebSockets source code analysis (`HttpResponse.h`):

1. `writeHeader()` automatically calls `writeStatus(HTTP_200_OK)` if no status has been set
2. `writeStatus()` has a guard that prevents multiple status calls
3. Therefore, calling `writeHeader()` first locks the status to 200 OK

```cpp
// From HttpResponse.h line 404-405
HttpResponse *writeHeader(std::string_view key, std::string_view value) {
    writeStatus(HTTP_200_OK);  // This happens automatically!
    // ... rest of header writing logic
}
```

```cpp
// From HttpResponse.h line 386-401
HttpResponse *writeStatus(std::string_view status) {
    // Do not allow writing more than one status
    if (httpResponseData->state & HttpResponseData<SSL>::HTTP_STATUS_CALLED) {
        return this; // Ignores subsequent status calls!
    }
    // ... status writing logic
}
```

## Implementation Examples

### Standard Success Response (200 OK)
```cpp
app.get("/success", [](auto *res, auto *req) {
    json response = {"message", "Success"};

    // Option 1: Explicit status (recommended for clarity)
    res->writeStatus("200 OK")
       ->writeHeader("Content-Type", "application/json")
       ->end(response.dump());

    // Option 2: Let writeHeader set 200 automatically
    res->writeHeader("Content-Type", "application/json")
       ->end(response.dump());
});
```

### Error Responses
```cpp
app.get("/error", [](auto *res, auto *req) {
    json error_response = {
        {"error", "Not Found"},
        {"message", "Resource not found"}
    };

    // MUST call writeStatus first for non-200 responses
    res->writeStatus("404 Not Found")
       ->writeHeader("Content-Type", "application/json")
       ->end(error_response.dump());
});
```

### Status Code Testing Endpoints
```cpp
app.get("/500", [](auto *res, auto *req) {
    json response = {
        {"status_code", 500},
        {"status_text", "Internal Server Error"},
        {"message", "A generic error message."}
    };

    res->writeStatus("500 Internal Server Error")
       ->writeHeader("Content-Type", "application/json")
       ->end(response.dump());
});
```

## Common Status Code Formats

### 1xx Informational
- `"100 Continue"`
- `"101 Switching Protocols"`
- `"102 Processing"`

### 2xx Success
- `"200 OK"`
- `"201 Created"`
- `"202 Accepted"`
- `"204 No Content"`

### 3xx Redirection
- `"301 Moved Permanently"`
- `"302 Found"`
- `"304 Not Modified"`

### 4xx Client Error
- `"400 Bad Request"`
- `"401 Unauthorized"`
- `"403 Forbidden"`
- `"404 Not Found"`
- `"418 I'm a teapot"` (RFC 2324)

### 5xx Server Error
- `"500 Internal Server Error"`
- `"501 Not Implemented"`
- `"502 Bad Gateway"`
- `"503 Service Unavailable"`

## Best Practices

### 1. Always Use Proper Order
```cpp
// Correct pattern for any non-200 response
res->writeStatus("XXX Status Message")
   ->writeHeader("Content-Type", "application/json")
   ->writeHeader("Additional-Header", "value")
   ->end(response_body);
```

### 2. Consistent Error Response Format
```cpp
json error_response = {
    {"error", "Error Type"},
    {"message", "Human readable message"},
    {"status_code", 404},
    {"timestamp", std::time(nullptr)}
};
```

### 3. Handle Connection Aborts
```cpp
app.post("/data", [](auto *res, auto *req) {
    res->onAborted([]() {
        std::cout << "⚠️ Connection aborted" << std::endl;
    });

    res->onData([res](std::string_view chunk, bool isFin) {
        if (isFin) {
            res->writeStatus("200 OK")
               ->writeHeader("Content-Type", "application/json")
               ->end("{\"success\": true}");
        }
    });
});
```

## Debugging Tips

### 1. Test with curl -v
```bash
curl -v -k https://localhost:8443/404
```
Look for the status line:
```
< HTTP/1.1 404 Not Found
```

### 2. Add Logging
```cpp
app.get("/test", [](auto *res, auto *req) {
    std::string path(req->getUrl());
    std::cout << "📋 GET " << path << " -> 404" << std::endl;

    res->writeStatus("404 Not Found")
       ->writeHeader("Content-Type", "application/json")
       ->end("{\"error\": \"Not found\"}");
});
```

### 3. Check Response Headers
Ensure the status appears in both:
- HTTP status line: `HTTP/1.1 404 Not Found`
- Response body (if applicable): `{"status_code": 404}`

## Common Pitfalls

1. **Wrong Order**: Calling `writeHeader()` before `writeStatus()` for non-200 responses
2. **Multiple Status Calls**: Only the first `writeStatus()` call takes effect
3. **Forgetting end()**: Response won't be sent without calling `end()`
4. **Missing Abort Handler**: Can cause crashes on connection timeouts

## Implementation Status

✅ **Fixed Issues:**
- 404 handler now correctly returns 404 status code
- All status code endpoints (100-511) properly set their respective status codes
- Proper order: `writeStatus()` → `writeHeader()` → `end()`

✅ **Available Endpoints:**
- `/100` through `/511` for testing various HTTP status codes
- Each endpoint returns appropriate status code with descriptive JSON body