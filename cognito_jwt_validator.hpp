#pragma once

#include <jwt-cpp/jwt.h>
#include <nlohmann/json.hpp>
#include <string>
#include <memory>
#include <unordered_map>
#include <functional>
#include <chrono>
#include <print>
#include <openssl/bn.h>
#include <openssl/rsa.h>
#include <openssl/pem.h>
#include <openssl/bio.h>
#include <openssl/evp.h>
#include <openssl/buffer.h>
#include <openssl/param_build.h>
#include <openssl/params.h>
#include <jwt-cpp/base.h>
#include "async_http_client.hpp"

using json = nlohmann::json;

// Converts a Base64URL string to a standard Base64 string
std::string base64url_to_base64(const std::string& url) {
    std::string b64 = url;
    std::replace(b64.begin(), b64.end(), '-', '+');
    std::replace(b64.begin(), b64.end(), '_', '/');
    // Add padding '=' characters
    while (b64.length() % 4 != 0) {
        b64 += '=';
    }
    return b64;
}

struct JWTValidationResult {
    bool is_valid;
    std::string error_message;
    std::string user_id;
    std::string email;
    std::string username;
    std::string token_use;
    std::chrono::system_clock::time_point expires_at;
    
    JWTValidationResult() : is_valid(false) {}
};

// Simplified JWK storage - for now just store the components
struct JWKKey {
    std::string modulus;
    std::string exponent;
};

class CognitoJWTValidator {
private:
    std::string region;
    std::string user_pool_id;
    std::string client_id;
    std::string jwks_uri;
    std::unordered_map<std::string, JWKKey> cached_keys;  // kid -> JWK components
    std::chrono::system_clock::time_point keys_cache_expiry;
    AsyncHttpClient* http_client;
    
    // Cache duration for JWKS keys (1 hour)
    static constexpr std::chrono::hours KEYS_CACHE_DURATION{1};
    
    // Create PEM key from JWK components using OpenSSL 3.0 API
    std::string create_pem_from_jwk(const std::string& n_b64, const std::string& e_b64) {
        try {
            std::print("🔧 Creating PEM from JWK: n={} chars, e={} chars\n", n_b64.length(), e_b64.length());
            
            // Decode base64url with padding fix
            std::string n_binary, e_binary;
            
            // Fix padding for modulus
            std::string n_padded = n_b64;
            while (n_padded.length() % 4 != 0) {
                n_padded += "=";
            }
            std::print("🔧 Modulus padding: {} -> {} chars\n", n_b64.length(), n_padded.length());
            
            // Fix padding for exponent
            std::string e_padded = e_b64;
            while (e_padded.length() % 4 != 0) {
                e_padded += "=";
            }
            std::print("🔧 Exponent padding: {} -> {} chars\n", e_b64.length(), e_padded.length());
            
            try {
                // Convert from Base64URL to standard Base64
                std::string n_base64 = base64url_to_base64(n_b64);
                std::string e_base64 = base64url_to_base64(e_b64);
                std::print("🔧 Base64URL to Base64 conversion: n={} -> {}, e={} -> {}\n", 
                          n_b64.length(), n_base64.length(), e_b64.length(), e_base64.length());
                
                // Decode using standard Base64 alphabet
                n_binary = jwt::base::decode<jwt::alphabet::base64>(n_base64);
                e_binary = jwt::base::decode<jwt::alphabet::base64>(e_base64);
                std::print("✅ Base64 decode successful: n={} bytes, e={} bytes\n", n_binary.length(), e_binary.length());
            } catch (const std::exception& e) {
                std::print("❌ Base64 decode failed: {}\n", e.what());
                return "";
            }
            
            // Create BIGNUM values
            BIGNUM* n_bn = BN_bin2bn(reinterpret_cast<const unsigned char*>(n_binary.c_str()), n_binary.length(), nullptr);
            BIGNUM* e_bn = BN_bin2bn(reinterpret_cast<const unsigned char*>(e_binary.c_str()), e_binary.length(), nullptr);
            
            if (!n_bn || !e_bn) {
                if (n_bn) BN_free(n_bn);
                if (e_bn) BN_free(e_bn);
                return "";
            }
            
            // Create parameter builder
            OSSL_PARAM_BLD* param_bld = OSSL_PARAM_BLD_new();
            if (!param_bld) {
                BN_free(n_bn);
                BN_free(e_bn);
                return "";
            }
            
            // Add parameters
            if (OSSL_PARAM_BLD_push_BN(param_bld, "n", n_bn) != 1 ||
                OSSL_PARAM_BLD_push_BN(param_bld, "e", e_bn) != 1) {
                OSSL_PARAM_BLD_free(param_bld);
                BN_free(n_bn);
                BN_free(e_bn);
                return "";
            }
            
            OSSL_PARAM* params = OSSL_PARAM_BLD_to_param(param_bld);
            OSSL_PARAM_BLD_free(param_bld);
            
            if (!params) {
                BN_free(n_bn);
                BN_free(e_bn);
                return "";
            }
            
            // Create key context
            EVP_PKEY_CTX* pkey_ctx = EVP_PKEY_CTX_new_id(EVP_PKEY_RSA, nullptr);
            if (!pkey_ctx) {
                OSSL_PARAM_free(params);
                BN_free(n_bn);
                BN_free(e_bn);
                return "";
            }
            
            if (EVP_PKEY_fromdata_init(pkey_ctx) <= 0) {
                EVP_PKEY_CTX_free(pkey_ctx);
                OSSL_PARAM_free(params);
                BN_free(n_bn);
                BN_free(e_bn);
                return "";
            }
            
            EVP_PKEY* pkey = nullptr;
            if (EVP_PKEY_fromdata(pkey_ctx, &pkey, EVP_PKEY_PUBLIC_KEY, params) <= 0) {
                EVP_PKEY_CTX_free(pkey_ctx);
                OSSL_PARAM_free(params);
                BN_free(n_bn);
                BN_free(e_bn);
                return "";
            }
            
            // Clean up
            EVP_PKEY_CTX_free(pkey_ctx);
            OSSL_PARAM_free(params);
            BN_free(n_bn);
            BN_free(e_bn);
            
            // Convert to PEM
            BIO* bio = BIO_new(BIO_s_mem());
            if (!bio) {
                EVP_PKEY_free(pkey);
                return "";
            }
            
            if (PEM_write_bio_PUBKEY(bio, pkey) != 1) {
                BIO_free(bio);
                EVP_PKEY_free(pkey);
                return "";
            }
            
            char* pem_data;
            long pem_len = BIO_get_mem_data(bio, &pem_data);
            std::string pem(pem_data, pem_len);
            
            BIO_free(bio);
            EVP_PKEY_free(pkey);
            
            std::print("✅ Created PEM key from JWK: {} bytes\n", pem.length());
            return pem;
            
        } catch (const std::exception& e) {
            std::print("❌ PEM creation error: {}\n", e.what());
            return "";
        }
    }
    
    
public:
    CognitoJWTValidator(const std::string& region, 
                       const std::string& user_pool_id,
                       const std::string& client_id,
                       AsyncHttpClient* http_client)
        : region(region), user_pool_id(user_pool_id), client_id(client_id), http_client(http_client) {
        
        // Construct JWKS URI
        jwks_uri = "https://cognito-idp." + region + ".amazonaws.com/" + user_pool_id + "/.well-known/jwks.json";
        
        // Initialize cache expiry to epoch (force initial fetch)
        keys_cache_expiry = std::chrono::system_clock::time_point{};
        
        std::print("🔧 Cognito JWT Validator initialized\n");
        std::print("   Region: {}\n", region);
        std::print("   User Pool: {}\n", user_pool_id);
        std::print("   Client ID: {}\n", client_id);
        std::print("   JWKS URI: {}\n", jwks_uri);
    }
    
    // Validate JWT token (async)
    void validate_token(const std::string& token, 
                       std::function<void(const JWTValidationResult&)> callback) {
        
        std::print("🔍 Validating JWT token...\n");
        
        JWTValidationResult result;
        
        try {
            // Decode JWT without verification first to get header
            auto decoded = jwt::decode(token);
            
            // Check if we have cached keys and they're still valid
            auto now = std::chrono::system_clock::now();
            if (now < keys_cache_expiry && !cached_keys.empty()) {
                std::print("✅ Using cached JWKS keys\n");
                perform_validation(token, decoded, result, callback);
                return;
            }
            
            // Fetch JWKS keys
            std::print("📥 Fetching JWKS keys from: {}\n", jwks_uri);
            fetch_jwks_keys([this, token, decoded, callback](bool success, const std::string& error) mutable {
                JWTValidationResult result;
                if (!success) {
                    result.error_message = "Failed to fetch JWKS keys: " + error;
                    callback(result);
                    return;
                }
                
                perform_validation(token, decoded, result, callback);
            });
            
        } catch (const std::exception& e) {
            std::print("❌ JWT decode error: {}\n", e.what());
            result.error_message = "Invalid JWT format: " + std::string(e.what());
            callback(result);
        }
    }
    
private:
    void fetch_jwks_keys(std::function<void(bool, const std::string&)> callback) {
        if (!http_client) {
            callback(false, "HTTP client not available");
            return;
        }
        
        http_client->get(jwks_uri, [this, callback](const std::string& response, long http_code, bool success, const std::string& error) {
            if (!success) {
                std::print("❌ JWKS fetch failed: {}\n", error);
                callback(false, error);
                return;
            }
            
            if (http_code != 200) {
                std::print("❌ JWKS fetch HTTP error: {}\n", http_code);
                callback(false, "HTTP " + std::to_string(http_code));
                return;
            }
            
            try {
                // Parse JWKS response
                json jwks = json::parse(response);
                
                if (!jwks.contains("keys") || !jwks["keys"].is_array()) {
                    callback(false, "Invalid JWKS format");
                    return;
                }
                
                // Cache the keys
                cached_keys.clear();
                for (const auto& key : jwks["keys"]) {
                    std::print("🔍 Processing key: {}\n", key.dump());
                    if (key.contains("kid") && key.contains("n") && key.contains("e") && 
                        key.contains("kty") && key["kty"] == "RSA") {
                        std::string kid = key["kid"];
                        std::string n = key["n"];  // RSA modulus
                        std::string e = key["e"];  // RSA exponent
                        
                        // Store JWK components directly
                        JWKKey jwk_key;
                        jwk_key.modulus = n;
                        jwk_key.exponent = e;
                        cached_keys[kid] = jwk_key;
                        std::print("📋 Cached RSA key: {}\n", kid);
                    } else {
                        std::print("⚠️ Key missing required fields: kid={}, n={}, e={}, kty={}\n", 
                                  key.contains("kid") ? key["kid"].dump() : "missing",
                                  key.contains("n") ? "present" : "missing",
                                  key.contains("e") ? "present" : "missing",
                                  key.contains("kty") ? key["kty"].dump() : "missing");
                    }
                }
                
                // Update cache expiry
                keys_cache_expiry = std::chrono::system_clock::now() + KEYS_CACHE_DURATION;
                
                std::print("✅ JWKS keys cached successfully ({} keys)\n", cached_keys.size());
                callback(true, "");
                
            } catch (const std::exception& e) {
                std::print("❌ JWKS parse error: {}\n", e.what());
                callback(false, "Failed to parse JWKS response: " + std::string(e.what()));
            }
        }, 10); // 10 second timeout
    }
    
    void perform_validation(const std::string& /* token */, 
                           const jwt::decoded_jwt<jwt::traits::kazuho_picojson>& decoded,
                           JWTValidationResult& result,
                           std::function<void(const JWTValidationResult&)> callback) {
        
        try {
            // Get key ID from header
            std::string kid = decoded.get_header_claim("kid").as_string();
            std::print("🔑 Token key ID: {}\n", kid);
            
            // Find the key in cache
            auto key_it = cached_keys.find(kid);
            if (key_it == cached_keys.end()) {
                result.error_message = "Key ID not found in JWKS";
                callback(result);
                return;
            }
            
            // Get JWK key components
            const JWKKey& jwk_key = key_it->second;
            std::print("🔑 Using JWK key: modulus={} chars, exponent={} chars\n", 
                      jwk_key.modulus.length(), jwk_key.exponent.length());
            
            // Try to create a PEM key from JWK components and use jwt-cpp's built-in verification
            std::string pem_key;
            try {
                // Create a proper PEM key from JWK components
                pem_key = create_pem_from_jwk(jwk_key.modulus, jwk_key.exponent);
                if (pem_key.empty()) {
                    result.error_message = "Failed to create PEM key from JWK components";
                    callback(result);
                    return;
                }
            } catch (const std::exception& e) {
                result.error_message = std::string("PEM conversion error: ") + e.what();
                callback(result);
                return;
            }
            
            // Use jwt-cpp's built-in verification (without audience for access tokens)
            try {
                auto verifier = jwt::verify()
                    .allow_algorithm(jwt::algorithm::rs256(pem_key))
                    .with_issuer("https://cognito-idp." + region + ".amazonaws.com/" + user_pool_id);
                
                verifier.verify(decoded);
                std::print("✅ JWT verification successful using jwt-cpp built-in verifier\n");
            } catch (const std::exception& e) {
                std::print("❌ JWT verification failed: {}\n", e.what());
                result.error_message = std::string("JWT verification failed: ") + e.what();
                callback(result);
                return;
            }
            
            std::print("✅ SECURITY: Cryptographic signature verification completed successfully\n");
            
            // Validate all required JWT claims for security
            std::print("🔍 Validating JWT claims...\n");
            
            // 1. Check issuer (iss) claim
            if (!decoded.has_payload_claim("iss")) {
                result.error_message = "Missing issuer (iss) claim";
                callback(result);
                return;
            }
            
            std::string issuer = decoded.get_payload_claim("iss").as_string();
            std::string expected_issuer = "https://cognito-idp." + region + ".amazonaws.com/" + user_pool_id;
            if (issuer != expected_issuer) {
                result.error_message = "Invalid issuer: " + issuer + " (expected: " + expected_issuer + ")";
                callback(result);
                return;
            }
            std::print("✅ Issuer validation passed: {}\n", issuer);
            
            // 2. Check client_id claim (for access tokens) or aud claim (for ID tokens)
            std::string token_use = decoded.has_payload_claim("token_use") ? 
                decoded.get_payload_claim("token_use").as_string() : "";
            
            if (token_use == "access") {
                // Access tokens use client_id claim
                if (!decoded.has_payload_claim("client_id")) {
                    result.error_message = "Missing client_id claim for access token";
                    callback(result);
                    return;
                }
                
                std::string client_id_claim = decoded.get_payload_claim("client_id").as_string();
                if (client_id_claim != client_id) {
                    result.error_message = "Invalid client_id: " + client_id_claim + " (expected: " + client_id + ")";
                    callback(result);
                    return;
                }
                std::print("✅ Client ID validation passed: {}\n", client_id_claim);
            } else {
                // ID tokens use aud claim
                if (!decoded.has_payload_claim("aud")) {
                    result.error_message = "Missing audience (aud) claim for ID token";
                    callback(result);
                    return;
                }
                
                std::string audience = decoded.get_payload_claim("aud").as_string();
                if (audience != client_id) {
                    result.error_message = "Invalid audience: " + audience + " (expected: " + client_id + ")";
                    callback(result);
                    return;
                }
                std::print("✅ Audience validation passed: {}\n", audience);
            }
            
            // 3. Check expiration (exp) claim
            auto now = std::chrono::system_clock::now();
            if (decoded.get_expires_at() <= now) {
                result.error_message = "Token has expired";
                callback(result);
                return;
            }
            std::print("✅ Expiration validation passed\n");
            
            // 4. Check token_use claim (already retrieved above)
            if (token_use.empty()) {
                result.error_message = "Missing token_use claim";
                callback(result);
                return;
            }
            
            if (token_use != "access" && token_use != "id") {
                result.error_message = "Invalid token_use: " + token_use;
                callback(result);
                return;
            }
            std::print("✅ Token use validation passed: {}\n", token_use);
            
            // Extract user information
            result.is_valid = true;
            result.token_use = token_use;
            result.expires_at = decoded.get_expires_at();
            
            // Extract user ID (sub claim)
            if (decoded.has_payload_claim("sub")) {
                result.user_id = decoded.get_payload_claim("sub").as_string();
            }
            
            // Extract username (cognito:username claim)
            if (decoded.has_payload_claim("cognito:username")) {
                result.username = decoded.get_payload_claim("cognito:username").as_string();
            } else if (decoded.has_payload_claim("username")) {
                result.username = decoded.get_payload_claim("username").as_string();
            }
            
            // Extract email (for ID tokens)
            if (decoded.has_payload_claim("email")) {
                result.email = decoded.get_payload_claim("email").as_string();
            }
            
            std::print("✅ JWT validation successful\n");
            std::print("   User ID: {}\n", result.user_id);
            std::print("   Username: {}\n", result.username);
            std::print("   Email: {}\n", result.email);
            std::print("   Token Use: {}\n", result.token_use);
            
            callback(result);
            
        } catch (const std::runtime_error& e) {
            std::print("❌ JWT validation error: {}\n", e.what());
            result.error_message = "Token validation error: " + std::string(e.what());
            callback(result);
        } catch (const std::exception& e) {
            std::print("❌ JWT validation error: {}\n", e.what());
            result.error_message = "Token validation error: " + std::string(e.what());
            callback(result);
        }
    }
};