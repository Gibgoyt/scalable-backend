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
                    "POST /api/client/echo"
                }}
            };
            
            res->writeHeader("Content-Type", "application/json")
               ->writeStatus("404 Not Found")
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
