# uWebSockets + Redis++ TLS API Makefile
# Integrated REST API with TLS support

# Compiler settings - GCC optimized for i9-10900K with TLS
CC = gcc
CXX = g++
CXXFLAGS = -std=c++23 -Wall -Wextra -Werror -Wno-error=maybe-uninitialized -Wno-error=free-nonheap-object -O3 -march=native -mtune=native -flto=auto -fuse-linker-plugin -DREDIS_PLUS_PLUS_USE_TLS

# uWebSockets installation paths
UWS_INCLUDE_DIR = /usr/local/include/uws
UWS_LIB_DIR = /usr/local/lib/uws

# Redis++ TLS installation paths
REDIS_PLUS_PLUS_INCLUDE = /usr/local/include/redis/client/redis++
REDIS_PLUS_PLUS_LIB = /usr/local/lib/redis/client/redis++
HIREDIS_INCLUDE = /usr/local/include/redis/client
HIREDIS_LIB = /usr/local/lib/redis/client/hiredis

# Set PKG_CONFIG_PATH to find our redis++ package
export PKG_CONFIG_PATH := /usr/local/lib/pkgconfig:$(PKG_CONFIG_PATH)

# Include directories (using pkg-config as primary, manual paths as fallback)
REDIS_INCLUDES = $(shell PKG_CONFIG_PATH=/usr/local/lib/pkgconfig:$$PKG_CONFIG_PATH pkg-config --cflags redis++ 2>/dev/null || echo "-I$(REDIS_PLUS_PLUS_INCLUDE) -I$(HIREDIS_INCLUDE)")
CURL_INCLUDES = $(shell PKG_CONFIG_PATH=/usr/local/lib/pkgconfig:$$PKG_CONFIG_PATH pkg-config --cflags libcurl 2>/dev/null || echo "-I/usr/local/include/curl")
INCLUDES = -I$(UWS_INCLUDE_DIR) -I$(UWS_INCLUDE_DIR)/uSockets $(REDIS_INCLUDES) $(CURL_INCLUDES) -I/usr/local/include/openssl -I/usr/local/include -I/usr/local/include/nlohmann-json

# Library directories and libraries with TLS and LTO optimization
REDIS_LIBDIRS = $(shell PKG_CONFIG_PATH=/usr/local/lib/pkgconfig:$$PKG_CONFIG_PATH pkg-config --libs-only-L redis++ 2>/dev/null || echo "-L$(REDIS_PLUS_PLUS_LIB) -L$(HIREDIS_LIB)")
REDIS_LIBS = $(shell PKG_CONFIG_PATH=/usr/local/lib/pkgconfig:$$PKG_CONFIG_PATH pkg-config --libs-only-l redis++ 2>/dev/null || echo "-lredis++ -lhiredis_ssl -lhiredis")
CURL_LIBDIRS = $(shell PKG_CONFIG_PATH=/usr/local/lib/pkgconfig:$$PKG_CONFIG_PATH pkg-config --libs-only-L libcurl 2>/dev/null || echo "-L/usr/local/lib/curl")
CURL_LIBS = $(shell PKG_CONFIG_PATH=/usr/local/lib/pkgconfig:$$PKG_CONFIG_PATH pkg-config --libs-only-l libcurl 2>/dev/null || echo "-lcurl")
LIBS = $(UWS_LIB_DIR)/uSockets.a \
       $(REDIS_LIBDIRS) $(REDIS_LIBS) \
       $(CURL_LIBDIRS) $(CURL_LIBS) \
       -L/usr/local/lib/openssl -lssl -lcrypto -lpthread -lz -flto=auto -fuse-linker-plugin

# Source and target
TARGET = api
SOURCE = main.cpp

# Default target
all: $(TARGET)

# Build the integrated API
$(TARGET): $(SOURCE)
	@echo "Building uWebSockets + Redis++ TLS API..."
	@echo "Using system installations:"
	@echo "  uWebSockets: $(UWS_INCLUDE_DIR)"
	@echo "  Redis++ TLS: $(REDIS_PLUS_PLUS_INCLUDE)"
	g++ $(CXXFLAGS) $(INCLUDES) -o $(TARGET) $(SOURCE) $(LIBS)
	@echo "✓ Build complete: ./$(TARGET)"
	@echo "✓ Compiler: GCC | Standard: C++23 | TLS: Enabled"

# Run the API server
run: $(TARGET)
	@echo "Starting uWebSockets + Redis++ TLS API server..."
	@echo "Make sure Redis TLS server is running on port 6379"
	./$(TARGET)

# Clean build artifacts
clean:
	rm -f $(TARGET)
	@echo "✓ Cleaned build artifacts"

# Check if system libraries exist
check:
	@echo "Checking system installations..."
	@echo ""
	@echo "uWebSockets:"
	@if [ -f "$(UWS_INCLUDE_DIR)/uWebSockets/App.h" ]; then \
		echo "✓ Found uWebSockets headers: $(UWS_INCLUDE_DIR)/uWebSockets/App.h"; \
	else \
		echo "✗ uWebSockets headers not found: $(UWS_INCLUDE_DIR)/uWebSockets/App.h"; \
	fi
	@if [ -f "$(UWS_LIB_DIR)/uSockets.a" ]; then \
		echo "✓ Found uSockets library: $(UWS_LIB_DIR)/uSockets.a"; \
	else \
		echo "✗ uSockets library not found: $(UWS_LIB_DIR)/uSockets.a"; \
	fi
	@echo ""
	@echo "Redis++ TLS:"
	@if [ -f "$(REDIS_PLUS_PLUS_INCLUDE)/sw/redis++/redis++.h" ]; then \
		echo "✓ Found Redis++ headers: $(REDIS_PLUS_PLUS_INCLUDE)/sw/redis++/redis++.h"; \
	else \
		echo "✗ Redis++ headers not found: $(REDIS_PLUS_PLUS_INCLUDE)/sw/redis++/redis++.h"; \
	fi
	@if [ -f "$(REDIS_PLUS_PLUS_LIB)/libredis++.a" ]; then \
		echo "✓ Found Redis++ library: $(REDIS_PLUS_PLUS_LIB)/libredis++.a"; \
	else \
		echo "✗ Redis++ library not found: $(REDIS_PLUS_PLUS_LIB)/libredis++.a"; \
	fi
	@if [ -f "$(HIREDIS_LIB)/libhiredis_ssl.a" ]; then \
		echo "✓ Found hiredis TLS library: $(HIREDIS_LIB)/libhiredis_ssl.a"; \
	else \
		echo "✗ hiredis TLS library not found: $(HIREDIS_LIB)/libhiredis_ssl.a"; \
	fi

# Generate SSL certificates locally
certs:
	./gen_certs.sh

# Test the API endpoints
test: $(TARGET)
	@echo "Testing API endpoints..."
	@echo ""
	@echo "Starting API server in background..."
	@./$(TARGET) &
	@API_PID=$$!; \
	sleep 2; \
	echo "Testing endpoints:"; \
	echo ""; \
	echo "1. GET / (Hello World)"; \
	curl -k -s https://localhost:3000/ | python3 -m json.tool || echo "Failed"; \
	echo ""; \
	echo "2. GET /api/health (Health check)"; \
	curl -k -s https://localhost:3000/api/health | python3 -m json.tool || echo "Failed"; \
	echo ""; \
	echo "3. POST /api/test (Set Redis key)"; \
	curl -k -s -X POST -d "Hello Redis TLS!" https://localhost:3000/api/test | python3 -m json.tool || echo "Failed"; \
	echo ""; \
	echo "4. GET /api/test (Get Redis key)"; \
	curl -k -s https://localhost:3000/api/test | python3 -m json.tool || echo "Failed"; \
	echo ""; \
	echo "5. POST /api/test (Set with JSON)"; \
	curl -k -s -X POST -H "Content-Type: application/json" -d '{"value": "JSON test!"}' https://localhost:3000/api/test | python3 -m json.tool || echo "Failed"; \
	echo ""; \
	echo "6. Test 404 handling"; \
	curl -k -s https://localhost:3000/nonexistent | python3 -m json.tool || echo "Failed"; \
	echo ""; \
	echo "7. Test invalid JSON"; \
	curl -k -s -X POST -H "Content-Type: application/json" -d '{"wrong": "field"}' https://localhost:3000/api/test | python3 -m json.tool || echo "Failed"; \
	echo ""; \
	echo "Stopping API server..."; \
	kill $$API_PID 2>/dev/null || true

# Help target
help:
	@echo "uWebSockets + Redis++ TLS API Makefile"
	@echo "====================================="
	@echo ""
	@echo "Targets:"
	@echo "  all     - Build the API server (default)"
	@echo "  run     - Build and run the API server"
	@echo "  check   - Check if required system libraries exist"
	@echo "  certs   - Generate/verify SSL certificates"
	@echo "  test    - Build and test API endpoints"
	@echo "  clean   - Remove build artifacts"
	@echo "  help    - Show this help"
	@echo ""
	@echo "API Endpoints:"
	@echo "  GET  /                - Hello World"
	@echo "  GET  /api/test        - Get Redis key 'test'"
	@echo "  POST /api/test        - Set Redis key 'test'"
	@echo "  GET  /api/health      - Health check with Redis TLS status"
	@echo "  GET  /api/client      - HTTP client test (shared event loop)"
	@echo "  POST /api/client/echo - HTTP client POST test"
	@echo ""
	@echo "Requirements:"
	@echo "  - System uWebSockets installation"
	@echo "  - System Redis++ TLS installation"
	@echo "  - TLS-enabled Redis server on port 6379"
	@echo "  - SSL certificates in ./ssl/ (run 'make certs' to generate)"

.PHONY: all run clean check certs test help