#include <uWebSockets/App.h>
#include <sw/redis++/redis++.h>
#include <nlohmann/json.hpp>
#include <iostream>
#include <string>
#include <memory>
#include <optional>
#include <cstdlib>
#include <sstream>
#include <fstream>
#include <atomic>
#include "async_http_client.hpp"
#include "cognito_jwt_validator.hpp"

using namespace sw::redis;
using json = nlohmann::json;


struct UserData {
    // Add any per-connection data here
};

// TLS configuration helper (from redis++ TLS example)
struct TLSConfig {
    std::string host = "127.0.0.1";
    int port = 6379;
    std::optional<std::string> cert_path = std::nullopt;
    std::optional<std::string> key_path = std::nullopt;
    std::optional<std::string> ca_cert_path = std::nullopt;
    bool verify_certificates = false;  // For testing

    [[nodiscard]] auto to_redis_options() const -> ConnectionOptions {
        ConnectionOptions opts;
        opts.host = host;
        opts.port = port;
        opts.password = "";
        opts.db = 0;
        
        tls::TlsOptions tls_opts;
        tls_opts.enabled = true;
        tls_opts.cert = cert_path.value_or("");
        tls_opts.key = key_path.value_or("");
        tls_opts.cacert = ca_cert_path.value_or("");
        tls_opts.sni = "";
        
#ifdef REDIS_PLUS_PLUS_TLS_VERIFY_MODE
        tls_opts.verify_mode = verify_certificates ? REDIS_SSL_VERIFY_PEER : 0;
#endif
        
        opts.tls = tls_opts;
        return opts;
    }
};

class RedisManager {
private:
    std::unique_ptr<Redis> redis_;
    
public:
    RedisManager() {
        try {
            TLSConfig tls_config;
            tls_config.host = "127.0.0.1";
            tls_config.port = 6379;
            tls_config.verify_certificates = false;
            
            auto opts = tls_config.to_redis_options();
            redis_ = std::make_unique<Redis>(opts);
            
            // Test connection
            auto pong = redis_->ping();
            std::cout << "✅ Redis TLS connection established: " << pong << std::endl;
        } catch (const Error &e) {
            std::cerr << "❌ Redis TLS connection failed: " << e.what() << std::endl;
            throw;
        }
    }
    
    std::optional<std::string> get(const std::string& key) {
        try {
            return redis_->get(key);
        } catch (const Error &e) {
            std::cerr << "Redis GET error: " << e.what() << std::endl;
            return std::nullopt;
        }
    }
    
    bool set(const std::string& key, const std::string& value) {
        try {
            redis_->set(key, value);
            return true;
        } catch (const Error &e) {
            std::cerr << "Redis SET error: " << e.what() << std::endl;
            return false;
        }
    }
    
    bool ping() {
        try {
            redis_->ping();
            return true;
        } catch (const Error &e) {
            std::cerr << "Redis PING error: " << e.what() << std::endl;
            return false;
        }
    }
};

int main() {
    try {
        // Initialize Redis TLS connection
        auto redis_manager = std::make_unique<RedisManager>();
        
        // Create SSL app with local certificates
        auto app = uWS::SSLApp({
            .key_file_name = "/etc/ssl/splitdo_api/private/key.pem",
            .cert_file_name = "/etc/ssl/splitdo_api/cert.pem",
            .passphrase = ""  // No passphrase as per gen_certs.sh
        });
        
        // Set up async HTTP client integration 
        auto* loop = uWS::Loop::get();
        auto curl_integration = std::make_unique<AsyncHttpClient>(loop);
        curl_integration->start();
        
        // Initialize Cognito JWT validator
        auto jwt_validator = std::make_unique<CognitoJWTValidator>(
            "af-south-1",                              // region
            "af-south-1_HiAxSvfQU",                   // user_pool_id
            "6h5ph7e1ghvkiq7ao3e3r67brl",             // client_id
            curl_integration.get()                     // http_client
        );

        // Root endpoint - Hello World
        app.get("/", [](auto *res, auto *req) {
            (void)req; // Suppress unused parameter warning
            json response = {
                {"message", "Hello World from uWebSockets + Redis++ TLS API!"},
                {"api_version", "1.0"},
                {"features", {"TLS", "Redis", "JSON", "JWT"}}
            };
            res->writeHeader("Content-Type", "application/json")
               ->end(response.dump());
        });
        
        // Secure Hello World endpoint - requires valid JWT
        app.get("/api/hello", [&jwt_validator](auto *res, auto *req) {
            // Use a shared pointer to track connection state
            auto connection_state = std::make_shared<std::atomic<bool>>(false);
            
            // Set up abort handler first
            res->onAborted([connection_state]() {
                connection_state->store(true);
            });
            
            // Extract Authorization header
            std::string auth_header;
            auto auth_header_view = req->getHeader("authorization");
            if (auth_header_view.empty()) {
                auth_header_view = req->getHeader("Authorization");
            }
            
            if (auth_header_view.empty()) {
                json error_response = {
                    {"error", "Missing Authorization header"},
                    {"message", "Please provide a valid JWT token in the Authorization header"},
                    {"format", "Authorization: Bearer <token>"}
                };
                res->writeHeader("Content-Type", "application/json")
                   ->writeStatus("401 Unauthorized")
                   ->end(error_response.dump());
                return;
            }
            
            auth_header = std::string(auth_header_view);
            
            // Check Bearer token format
            if (auth_header.length() < 7 || auth_header.substr(0, 7) != "Bearer ") {
                json error_response = {
                    {"error", "Invalid Authorization header format"},
                    {"message", "Authorization header must start with 'Bearer '"},
                    {"format", "Authorization: Bearer <token>"}
                };
                res->writeHeader("Content-Type", "application/json")
                   ->writeStatus("401 Unauthorized")
                   ->end(error_response.dump());
                return;
            }
            
            // Extract token
            std::string token = auth_header.substr(7);
            if (token.empty()) {
                json error_response = {
                    {"error", "Empty JWT token"},
                    {"message", "Please provide a valid JWT token"},
                    {"format", "Authorization: Bearer <token>"}
                };
                res->writeHeader("Content-Type", "application/json")
                   ->writeStatus("401 Unauthorized")
                   ->end(error_response.dump());
                return;
            }
            
            // Validate JWT token
            jwt_validator->validate_token(token, [res, connection_state](const JWTValidationResult& result) {
                if (connection_state->load()) {
                    std::cout << "⚠️ Connection aborted during JWT validation" << std::endl;
                    return;
                }
                
                if (!result.is_valid) {
                    json error_response = {
                        {"error", "Invalid JWT token"},
                        {"message", result.error_message},
                        {"authenticated", false}
                    };
                    res->writeHeader("Content-Type", "application/json")
                       ->writeStatus("401 Unauthorized")
                       ->end(error_response.dump());
                    return;
                }
                
                // Token is valid - return success response
                json success_response = {
                    {"message", "Hello World"},
                    {"authenticated", true},
                    {"user", {
                        {"id", result.user_id},
                        {"username", result.username},
                        {"email", result.email}
                    }},
                    {"token_info", {
                        {"token_use", result.token_use},
                        {"expires_at", std::chrono::duration_cast<std::chrono::seconds>(
                            result.expires_at.time_since_epoch()).count()}
                    }},
                    {"timestamp", std::time(nullptr)}
                };
                
                res->writeHeader("Content-Type", "application/json")
                   ->end(success_response.dump());
            });
        });

        // GET /api/test - Get value from Redis
        app.get("/api/test", [&redis_manager](auto *res, auto *req) {
            (void)req; // Suppress unused parameter warning
            auto value = redis_manager->get("test");
            
            if (value) {
                json response = {
                    {"redis", *value},
                    {"key", "test"},
                    {"found", true}
                };
                res->writeHeader("Content-Type", "application/json")
                   ->end(response.dump());
            } else {
                json error_response = {
                    {"error", "Key 'test' not found"},
                    {"key", "test"},
                    {"found", false}
                };
                res->writeHeader("Content-Type", "application/json")
                   ->writeStatus("404 Not Found")
                   ->end(error_response.dump());
            }
        });

        // POST /api/test - Set value in Redis
        // Accepts: Raw text body OR JSON: {"value": "your text here"}
        app.post("/api/test", [&redis_manager](auto *res, auto *req) {
            (void)req; // Suppress unused parameter warning
            
            // Buffer to accumulate request body (using proper uWebSockets pattern)
            std::unique_ptr<std::string> buffer;
            const size_t MAX_BODY_SIZE = 1024 * 1024; // 1MB limit
            
            res->onData([res, &redis_manager, buffer = std::move(buffer), MAX_BODY_SIZE](std::string_view chunk, bool isFin) mutable {
                try {
                    if (isFin) {
                        // Final chunk - process complete body
                        std::string_view body;
                        std::string complete_body;
                        
                        if (buffer) {
                            // Multi-chunk body
                            buffer->append(chunk);
                            complete_body = *buffer;
                            body = complete_body;
                        } else {
                            // Single chunk body
                            body = chunk;
                        }
                        
                        // Check body size
                        if (body.size() > MAX_BODY_SIZE) {
                            json error_response = {
                                {"error", "Request body too large"},
                                {"max_size", MAX_BODY_SIZE},
                                {"received_size", body.size()}
                            };
                            res->writeHeader("Content-Type", "application/json")
                               ->writeStatus("413 Payload Too Large")
                               ->end(error_response.dump());
                            return;
                        }
                        
                        // Process the request body
                        std::string value;
                        std::string format = "raw";
                        
                        // Try to parse as JSON first
                        if (body.starts_with("{") || body.starts_with("[")) {
                            try {
                                json parsed = json::parse(body);
                                
                                if (parsed.contains("value") && parsed["value"].is_string()) {
                                    value = parsed["value"];
                                    format = "json";
                                } else {
                                    json error_response = {
                                        {"error", "Invalid JSON format"},
                                        {"expected", "Object with 'value' field"},
                                        {"example", {{"value", "your text here"}}}
                                    };
                                    res->writeHeader("Content-Type", "application/json")
                                       ->writeStatus("400 Bad Request")
                                       ->end(error_response.dump());
                                    return;
                                }
                            } catch (const json::parse_error& e) {
                                json error_response = {
                                    {"error", "JSON parse error"},
                                    {"message", e.what()},
                                    {"expected", "Valid JSON with 'value' field"}
                                };
                                res->writeHeader("Content-Type", "application/json")
                                   ->writeStatus("400 Bad Request")
                                   ->end(error_response.dump());
                                return;
                            }
                        } else {
                            // Treat as raw text
                            value = std::string(body);
                        }
                        
                        // Store in Redis
                        if (redis_manager->set("test", value)) {
                            json response = {
                                {"success", true},
                                {"message", "Value set successfully"},
                                {"value", value},
                                {"format", format},
                                {"body_size", body.size()}
                            };
                            res->writeHeader("Content-Type", "application/json")
                               ->end(response.dump());
                        } else {
                            json error_response = {
                                {"error", "Failed to set value in Redis"}
                            };
                            res->writeHeader("Content-Type", "application/json")
                               ->writeStatus("500 Internal Server Error")
                               ->end(error_response.dump());
                        }
                        
                    } else {
                        // Partial chunk - accumulate
                        if (!buffer) {
                            buffer = std::make_unique<std::string>(chunk);
                        } else {
                            buffer->append(chunk);
                        }
                        
                        // Check accumulated size to prevent memory exhaustion
                        if (buffer->size() > MAX_BODY_SIZE) {
                            json error_response = {
                                {"error", "Request body too large"},
                                {"max_size", MAX_BODY_SIZE}
                            };
                            res->writeHeader("Content-Type", "application/json")
                               ->writeStatus("413 Payload Too Large")
                               ->end(error_response.dump());
                            return;
                        }
                    }
                } catch (const std::exception& e) {
                    // Handle any unexpected exceptions
                    json error_response = {
                        {"error", "Internal server error"},
                        {"message", e.what()}
                    };
                    res->writeHeader("Content-Type", "application/json")
                       ->writeStatus("500 Internal Server Error")
                       ->end(error_response.dump());
                }
            });
            
            // Handle aborted connections (REQUIRED by uWebSockets)
            res->onAborted([]() {
                // Cleanup - buffer will be automatically destroyed
                std::cout << "⚠️  POST /api/test request aborted" << std::endl;
            });
        });

        // Health check endpoint
        app.get("/api/health", [&redis_manager, &curl_integration](auto *res, auto *req) {
            (void)req; // Suppress unused parameter warning
            bool redis_ok = redis_manager->ping();
            
            json response = {
                {"status", redis_ok ? "healthy" : "unhealthy"},
                {"redis_tls", redis_ok ? "connected" : "disconnected"},
                {"timestamp", time(nullptr)},
                {"components", {
                    {"redis", redis_ok},
                    {"api", true},
                    {"tls", true},
                    {"curl_integration", curl_integration->is_running()},
                    {"active_requests", curl_integration->get_active_requests_count()}
                }}
            };
            
            res->writeHeader("Content-Type", "application/json");
            if (!redis_ok) {
                res->writeStatus("503 Service Unavailable");
            }
            res->end(response.dump());
        });

        // HTTP Client test endpoint - demonstrates async HTTP client
        app.get("/api/client", [&curl_integration](auto *res, auto *req) {
            (void)req; // Suppress unused parameter warning
            
            // Use a shared pointer to track connection state
            auto connection_state = std::make_shared<std::atomic<bool>>(false);
            
            // Set up abort handler first
            res->onAborted([connection_state]() {
                connection_state->store(true);
            });
            
            // Test external API call using async HTTP client
            curl_integration->get("https://jsonplaceholder.typicode.com/posts/1", 
                [res, connection_state](const std::string& response, long http_code, bool success, const std::string& error) {
                    std::cout << "📥 Callback received: success=" << success 
                             << " code=" << http_code 
                             << " size=" << response.size() 
                             << " aborted=" << connection_state->load() << std::endl;
                    
                    if (connection_state->load()) {
                        std::cout << "⚠️ Connection aborted, not sending response" << std::endl;
                        return;  // Don't try to use the response object if connection is aborted
                    }
                    
                    json api_response;
                    if (success) {
                        try {
                            json external_data = json::parse(response);
                            api_response = {
                                {"success", true},
                                {"http_code", http_code},
                                {"external_api", "jsonplaceholder.typicode.com"},
                                {"integration_type", "uWebSockets + AsyncHttpClient"},
                                {"data", external_data}
                            };
                        } catch (const json::parse_error& e) {
                            api_response = {
                                {"success", false},
                                {"error", "Failed to parse external API response"},
                                {"http_code", http_code},
                                {"raw_response", response}
                            };
                        }
                    } else {
                        api_response = {
                            {"success", false},
                            {"error", error},
                            {"http_code", http_code},
                            {"external_api", "jsonplaceholder.typicode.com"}
                        };
                    }
                    
                    std::cout << "📤 Sending response to client" << std::endl;
                    res->writeHeader("Content-Type", "application/json")
                       ->end(api_response.dump());
                    std::cout << "✅ Response sent successfully" << std::endl;
                }, 10); // 10 second timeout
        });
        
        // HTTP Client POST test endpoint
        app.post("/api/client/echo", [&curl_integration](auto *res, auto *req) {
            (void)req; // Suppress unused parameter warning
            
            // Use a shared pointer to track connection state
            auto connection_state = std::make_shared<std::atomic<bool>>(false);
            
            // Buffer to accumulate request body
            std::unique_ptr<std::string> buffer;
            const size_t MAX_BODY_SIZE = 1024 * 1024; // 1MB limit
            
            res->onData([res, &curl_integration, connection_state, buffer = std::move(buffer), MAX_BODY_SIZE](std::string_view chunk, bool isFin) mutable {
                try {
                    if (isFin) {
                        // Final chunk - process complete body
                        std::string_view body;
                        std::string complete_body;
                        
                        if (buffer) {
                            buffer->append(chunk);
                            complete_body = *buffer;
                            body = complete_body;
                        } else {
                            body = chunk;
                        }
                        
                        if (body.size() > MAX_BODY_SIZE) {
                            json error_response = {
                                {"error", "Request body too large"},
                                {"max_size", MAX_BODY_SIZE}
                            };
                            res->writeHeader("Content-Type", "application/json")
                               ->writeStatus("413 Payload Too Large")
                               ->end(error_response.dump());
                            return;
                        }
                        
                        // Forward the body to jsonplaceholder for testing
                        curl_integration->post("https://jsonplaceholder.typicode.com/posts", 
                            std::string(body),
                            [res, connection_state](const std::string& response, long http_code, bool success, const std::string& error) {
                                if (connection_state->load()) return;
                                
                                json api_response;
                                if (success) {
                                    try {
                                        json external_data = json::parse(response);
                                        api_response = {
                                            {"success", true},
                                            {"http_code", http_code},
                                            {"external_api", "jsonplaceholder.typicode.com/posts"},
                                            {"integration_type", "uWebSockets + AsyncHttpClient"},
                                            {"echo_response", external_data}
                                        };
                                    } catch (const json::parse_error& e) {
                                        api_response = {
                                            {"success", false},
                                            {"error", "Failed to parse external API response"},
                                            {"http_code", http_code},
                                            {"raw_response", response}
                                        };
                                    }
                                } else {
                                    api_response = {
                                        {"success", false},
                                        {"error", error},
                                        {"http_code", http_code},
                                        {"external_api", "jsonplaceholder.typicode.com/posts"}
                                    };
                                }
                                
                                res->writeHeader("Content-Type", "application/json")
                                   ->end(api_response.dump());
                            }, "application/json", 10); // 10 second timeout
                        
                    } else {
                        // Partial chunk - accumulate
                        if (!buffer) {
                            buffer = std::make_unique<std::string>(chunk);
                        } else {
                            buffer->append(chunk);
                        }
                        
                        if (buffer->size() > MAX_BODY_SIZE) {
                            json error_response = {
                                {"error", "Request body too large"},
                                {"max_size", MAX_BODY_SIZE}
                            };
                            res->writeHeader("Content-Type", "application/json")
                               ->writeStatus("413 Payload Too Large")
                               ->end(error_response.dump());
                            return;
                        }
                    }
                } catch (const std::exception& e) {
                    json error_response = {
                        {"error", "Internal server error"},
                        {"message", e.what()}
                    };
                    res->writeHeader("Content-Type", "application/json")
                       ->writeStatus("500 Internal Server Error")
                       ->end(error_response.dump());
                }
            });
            
            res->onAborted([connection_state]() {
                connection_state->store(true);
            });
        });

        // Status code endpoints

        // 1xx Informational
        app.get("/100", [](auto *res, auto *req) {
            (void)req;
            json response = {
                {"status_code", 100},
                {"status_text", "Continue"},
                {"message", "The initial part of a request has been received and has not yet been rejected by the server."}
            };
            res->writeStatus("100 Continue")
               ->writeHeader("Content-Type", "application/json")
               ->end(response.dump());
        });

        app.get("/101", [](auto *res, auto *req) {
            (void)req;
            json response = {
                {"status_code", 101},
                {"status_text", "Switching Protocols"},
                {"message", "The server understands and is willing to comply with the client's request for a change in the application protocol."}
            };
            res->writeStatus("101 Switching Protocols")
               ->writeHeader("Content-Type", "application/json")
               ->end(response.dump());
        });

        app.get("/102", [](auto *res, auto *req) {
            (void)req;
            json response = {
                {"status_code", 102},
                {"status_text", "Processing"},
                {"message", "The server has received and is processing the request, but no response is available yet."}
            };
            res->writeStatus("102 Processing")
               ->writeHeader("Content-Type", "application/json")
               ->end(response.dump());
        });

        // 2xx Success
        app.get("/200", [](auto *res, auto *req) {
            (void)req;
            json response = {
                {"status_code", 200},
                {"status_text", "OK"},
                {"message", "The request has succeeded."}
            };
            res->writeStatus("200 OK")
               ->writeHeader("Content-Type", "application/json")
               ->end(response.dump());
        });

        app.get("/201", [](auto *res, auto *req) {
            (void)req;
            json response = {
                {"status_code", 201},
                {"status_text", "Created"},
                {"message", "The request has been fulfilled and resulted in a new resource being created."}
            };
            res->writeStatus("201 Created")
               ->writeHeader("Content-Type", "application/json")
               ->end(response.dump());
        });

        app.get("/202", [](auto *res, auto *req) {
            (void)req;
            json response = {
                {"status_code", 202},
                {"status_text", "Accepted"},
                {"message", "The request has been accepted for processing, but the processing has not been completed."}
            };
            res->writeStatus("202 Accepted")
               ->writeHeader("Content-Type", "application/json")
               ->end(response.dump());
        });

        app.get("/204", [](auto *res, auto *req) {
            (void)req;
            json response = {
                {"status_code", 204},
                {"status_text", "No Content"},
                {"message", "The server successfully processed the request, but is not returning any content."}
            };
            res->writeStatus("204 No Content")
               ->writeHeader("Content-Type", "application/json")
               ->end(response.dump());
        });

        app.get("/206", [](auto *res, auto *req) {
            (void)req;
            json response = {
                {"status_code", 206},
                {"status_text", "Partial Content"},
                {"message", "The server is delivering only part of the resource due to a range header sent by the client."}
            };
            res->writeStatus("206 Partial Content")
               ->writeHeader("Content-Type", "application/json")
               ->end(response.dump());
        });

        // 3xx Redirection
        app.get("/300", [](auto *res, auto *req) {
            (void)req;
            json response = {
                {"status_code", 300},
                {"status_text", "Multiple Choices"},
                {"message", "Indicates multiple options for the resource from which the client may choose."}
            };
            res->writeStatus("300 Multiple Choices")
               ->writeHeader("Content-Type", "application/json")
               ->end(response.dump());
        });

        app.get("/301", [](auto *res, auto *req) {
            (void)req;
            json response = {
                {"status_code", 301},
                {"status_text", "Moved Permanently"},
                {"message", "This and all future requests should be directed to the given URI."}
            };
            res->writeStatus("301 Moved Permanently")
               ->writeHeader("Content-Type", "application/json")
               ->end(response.dump());
        });

        app.get("/302", [](auto *res, auto *req) {
            (void)req;
            json response = {
                {"status_code", 302},
                {"status_text", "Found"},
                {"message", "The resource was found, but at a different URI."}
            };
            res->writeStatus("302 Found")
               ->writeHeader("Content-Type", "application/json")
               ->end(response.dump());
        });

        app.get("/304", [](auto *res, auto *req) {
            (void)req;
            json response = {
                {"status_code", 304},
                {"status_text", "Not Modified"},
                {"message", "Indicates that the resource has not been modified since the version specified by the request headers."}
            };
            res->writeStatus("304 Not Modified")
               ->writeHeader("Content-Type", "application/json")
               ->end(response.dump());
        });

        app.get("/307", [](auto *res, auto *req) {
            (void)req;
            json response = {
                {"status_code", 307},
                {"status_text", "Temporary Redirect"},
                {"message", "The request should be repeated with another URI, but future requests should still use the original URI."}
            };
            res->writeStatus("307 Temporary Redirect")
               ->writeHeader("Content-Type", "application/json")
               ->end(response.dump());
        });

        app.get("/308", [](auto *res, auto *req) {
            (void)req;
            json response = {
                {"status_code", 308},
                {"status_text", "Permanent Redirect"},
                {"message", "The request and all future requests should be repeated using another URI."}
            };
            res->writeStatus("308 Permanent Redirect")
               ->writeHeader("Content-Type", "application/json")
               ->end(response.dump());
        });

        // 4xx Client Error
        app.get("/400", [](auto *res, auto *req) {
            (void)req;
            json response = {
                {"status_code", 400},
                {"status_text", "Bad Request"},
                {"message", "The server cannot or will not process the request due to an apparent client error."}
            };
            res->writeStatus("400 Bad Request")
               ->writeHeader("Content-Type", "application/json")
               ->end(response.dump());
        });

        app.get("/401", [](auto *res, auto *req) {
            (void)req;
            json response = {
                {"status_code", 401},
                {"status_text", "Unauthorized"},
                {"message", "Authentication is required and has failed or has not yet been provided."}
            };
            res->writeStatus("401 Unauthorized")
               ->writeHeader("Content-Type", "application/json")
               ->end(response.dump());
        });

        app.get("/403", [](auto *res, auto *req) {
            (void)req;
            json response = {
                {"status_code", 403},
                {"status_text", "Forbidden"},
                {"message", "The request was valid, but the server is refusing action."}
            };
            res->writeStatus("403 Forbidden")
               ->writeHeader("Content-Type", "application/json")
               ->end(response.dump());
        });

        app.get("/404", [](auto *res, auto *req) {
            (void)req;
            json response = {
                {"status_code", 404},
                {"status_text", "Not Found"},
                {"message", "The requested resource could not be found but may be available in the future."}
            };
            res->writeStatus("404 Not Found")
               ->writeHeader("Content-Type", "application/json")
               ->end(response.dump());
        });

        app.get("/405", [](auto *res, auto *req) {
            (void)req;
            json response = {
                {"status_code", 405},
                {"status_text", "Method Not Allowed"},
                {"message", "A request method is not supported for the requested resource."}
            };
            res->writeStatus("405 Method Not Allowed")
               ->writeHeader("Content-Type", "application/json")
               ->end(response.dump());
        });

        app.get("/406", [](auto *res, auto *req) {
            (void)req;
            json response = {
                {"status_code", 406},
                {"status_text", "Not Acceptable"},
                {"message", "The requested resource is capable of generating only content not acceptable according to the Accept headers sent in the request."}
            };
            res->writeStatus("406 Not Acceptable")
               ->writeHeader("Content-Type", "application/json")
               ->end(response.dump());
        });

        app.get("/408", [](auto *res, auto *req) {
            (void)req;
            json response = {
                {"status_code", 408},
                {"status_text", "Request Timeout"},
                {"message", "The server timed out waiting for the request."}
            };
            res->writeStatus("408 Request Timeout")
               ->writeHeader("Content-Type", "application/json")
               ->end(response.dump());
        });

        app.get("/409", [](auto *res, auto *req) {
            (void)req;
            json response = {
                {"status_code", 409},
                {"status_text", "Conflict"},
                {"message", "Indicates that the request could not be processed because of conflict in the request."}
            };
            res->writeStatus("409 Conflict")
               ->writeHeader("Content-Type", "application/json")
               ->end(response.dump());
        });

        app.get("/410", [](auto *res, auto *req) {
            (void)req;
            json response = {
                {"status_code", 410},
                {"status_text", "Gone"},
                {"message", "Indicates that the resource requested is no longer available and will not be available again."}
            };
            res->writeStatus("410 Gone")
               ->writeHeader("Content-Type", "application/json")
               ->end(response.dump());
        });

        app.get("/413", [](auto *res, auto *req) {
            (void)req;
            json response = {
                {"status_code", 413},
                {"status_text", "Payload Too Large"},
                {"message", "The request is larger than the server is willing or able to process."}
            };
            res->writeStatus("413 Payload Too Large")
               ->writeHeader("Content-Type", "application/json")
               ->end(response.dump());
        });

        app.get("/414", [](auto *res, auto *req) {
            (void)req;
            json response = {
                {"status_code", 414},
                {"status_text", "URI Too Long"},
                {"message", "The URI provided was too long for the server to process."}
            };
            res->writeStatus("414 URI Too Long")
               ->writeHeader("Content-Type", "application/json")
               ->end(response.dump());
        });

        app.get("/415", [](auto *res, auto *req) {
            (void)req;
            json response = {
                {"status_code", 415},
                {"status_text", "Unsupported Media Type"},
                {"message", "The request entity has a media type which the server or resource does not support."}
            };
            res->writeStatus("415 Unsupported Media Type")
               ->writeHeader("Content-Type", "application/json")
               ->end(response.dump());
        });

        app.get("/418", [](auto *res, auto *req) {
            (void)req;
            json response = {
                {"status_code", 418},
                {"status_text", "I'm a teapot"},
                {"message", "This code was defined in 1998 as one of the traditional IETF April Fools' jokes."}
            };
            res->writeStatus("418 I'm a teapot")
               ->writeHeader("Content-Type", "application/json")
               ->end(response.dump());
        });

        app.get("/422", [](auto *res, auto *req) {
            (void)req;
            json response = {
                {"status_code", 422},
                {"status_text", "Unprocessable Entity"},
                {"message", "The request was well-formed but was unable to be followed due to semantic errors."}
            };
            res->writeStatus("422 Unprocessable Entity")
               ->writeHeader("Content-Type", "application/json")
               ->end(response.dump());
        });

        app.get("/429", [](auto *res, auto *req) {
            (void)req;
            json response = {
                {"status_code", 429},
                {"status_text", "Too Many Requests"},
                {"message", "The user has sent too many requests in a given amount of time."}
            };
            res->writeStatus("429 Too Many Requests")
               ->writeHeader("Content-Type", "application/json")
               ->end(response.dump());
        });

        // 5xx Server Error
        app.get("/500", [](auto *res, auto *req) {
            (void)req;
            json response = {
                {"status_code", 500},
                {"status_text", "Internal Server Error"},
                {"message", "A generic error message, given when an unexpected condition was encountered."}
            };
            res->writeStatus("500 Internal Server Error")
               ->writeHeader("Content-Type", "application/json")
               ->end(response.dump());
        });

        app.get("/501", [](auto *res, auto *req) {
            (void)req;
            json response = {
                {"status_code", 501},
                {"status_text", "Not Implemented"},
                {"message", "The server either does not recognize the request method, or it lacks the ability to fulfill the request."}
            };
            res->writeStatus("501 Not Implemented")
               ->writeHeader("Content-Type", "application/json")
               ->end(response.dump());
        });

        app.get("/502", [](auto *res, auto *req) {
            (void)req;
            json response = {
                {"status_code", 502},
                {"status_text", "Bad Gateway"},
                {"message", "The server was acting as a gateway or proxy and received an invalid response from the upstream server."}
            };
            res->writeStatus("502 Bad Gateway")
               ->writeHeader("Content-Type", "application/json")
               ->end(response.dump());
        });

        app.get("/503", [](auto *res, auto *req) {
            (void)req;
            json response = {
                {"status_code", 503},
                {"status_text", "Service Unavailable"},
                {"message", "The server is currently unavailable (because it is overloaded or down for maintenance)."}
            };
            res->writeStatus("503 Service Unavailable")
               ->writeHeader("Content-Type", "application/json")
               ->end(response.dump());
        });

        app.get("/504", [](auto *res, auto *req) {
            (void)req;
            json response = {
                {"status_code", 504},
                {"status_text", "Gateway Timeout"},
                {"message", "The server was acting as a gateway or proxy and did not receive a timely response from the upstream server."}
            };
            res->writeStatus("504 Gateway Timeout")
               ->writeHeader("Content-Type", "application/json")
               ->end(response.dump());
        });

        app.get("/505", [](auto *res, auto *req) {
            (void)req;
            json response = {
                {"status_code", 505},
                {"status_text", "HTTP Version Not Supported"},
                {"message", "The server does not support the HTTP protocol version used in the request."}
            };
            res->writeStatus("505 HTTP Version Not Supported")
               ->writeHeader("Content-Type", "application/json")
               ->end(response.dump());
        });

        app.get("/507", [](auto *res, auto *req) {
            (void)req;
            json response = {
                {"status_code", 507},
                {"status_text", "Insufficient Storage"},
                {"message", "The server is unable to store the representation needed to complete the request."}
            };
            res->writeStatus("507 Insufficient Storage")
               ->writeHeader("Content-Type", "application/json")
               ->end(response.dump());
        });

        app.get("/511", [](auto *res, auto *req) {
            (void)req;
            json response = {
                {"status_code", 511},
                {"status_text", "Network Authentication Required"},
                {"message", "The client needs to authenticate to gain network access."}
            };
            res->writeStatus("511 Network Authentication Required")
               ->writeHeader("Content-Type", "application/json")
               ->end(response.dump());
        });


        // CORS middleware
        app.options("/*", [](auto *res, auto *req) {
            (void)req; // Suppress unused parameter warning
            res->writeHeader("Access-Control-Allow-Origin", "*")
               ->writeHeader("Access-Control-Allow-Methods", "GET, POST, PUT, DELETE, OPTIONS")
               ->writeHeader("Access-Control-Allow-Headers", "Content-Type, Authorization")
               ->end();
        });

        // Add CORS headers to all responses
        app.any("/*", [](auto *res, auto *req) {
            (void)req; // Suppress unused parameter warning
            res->writeHeader("Access-Control-Allow-Origin", "*");
        });

        // 404 handler for unmatched routes (must be last)
        app.any("/*", [](auto *res, auto *req) {
            std::string path(req->getUrl());
            std::string method(req->getMethod());
            
            json error_response = {
                {"error", "Route not found"},
                {"path", path},
                {"method", method},
                {"available_endpoints", {
                    "GET /",
                    "GET /api/hello (requires JWT)",
                    "GET /api/test",
                    "POST /api/test",
                    "GET /api/health",
                    "GET /api/client",
                    "POST /api/client/echo",
                    "GET /100", "GET /101", "GET /102",
                    "GET /200", "GET /201", "GET /202", "GET /204", "GET /206",
                    "GET /300", "GET /301", "GET /302", "GET /304", "GET /307", "GET /308",
                    "GET /400", "GET /401", "GET /403", "GET /404", "GET /405", "GET /406",
                    "GET /408", "GET /409", "GET /410", "GET /413", "GET /414", "GET /415",
                    "GET /418", "GET /422", "GET /429",
                    "GET /500", "GET /501", "GET /502", "GET /503", "GET /504", "GET /505",
                    "GET /507", "GET /511"
                }}
            };
            
            res->writeStatus("404 Not Found")
               ->writeHeader("Content-Type", "application/json")
               ->end(error_response.dump());
        });

        // Start server
        app.listen("0.0.0.0", 8443, [](auto *listen_socket) {
            if (listen_socket) {
                std::cout << "🚀 uWebSockets + Redis++ TLS API listening on https://0.0.0.0:8443" << std::endl;
                std::cout << "📍 Endpoints:" << std::endl;
                std::cout << "  GET  /                - Hello World" << std::endl;
                std::cout << "  GET  /api/hello       - Secure Hello World (requires JWT)" << std::endl;
                std::cout << "  GET  /api/test        - Get Redis key 'test'" << std::endl;
                std::cout << "  POST /api/test        - Set Redis key 'test'" << std::endl;
                std::cout << "  GET  /api/health      - Health check with Redis TLS status" << std::endl;
                std::cout << "  GET  /api/client      - HTTP client test (shared event loop)" << std::endl;
                std::cout << "  POST /api/client/echo - HTTP client POST test" << std::endl;
                std::cout << "🔒 Using Redis TLS connection on port 6379" << std::endl;
                std::cout << "🔐 Using SSL certificates from ./ssl/" << std::endl;
                std::cout << "🌐 Using AsyncHttpClient integration" << std::endl;
            } else {
                std::cout << "❌ Failed to listen on port 8443" << std::endl;
            }
        }).run();
        
        // Cleanup: Stop the curl client
        curl_integration->stop();

    } catch (const std::exception& e) {
        std::cerr << "❌ Application failed to start: " << e.what() << std::endl;
        return 1;
    }

    return 0;
}
