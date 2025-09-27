# uWebSockets + Redis++ TLS API

An integrated REST API combining uWebSockets SSL/TLS with Redis++ TLS for secure, high-performance web services.

## Features

- **uWebSockets SSL/TLS** - High-performance HTTP/HTTPS server
- **Redis++ TLS** - Secure Redis connection with TLS encryption
- **nlohmann/json** - Professional JSON parsing and generation
- **C++23** - Modern C++ standards and features
- **Optimized Build** - GCC optimizations for i9-10900K architecture
- **CORS Support** - Cross-origin resource sharing enabled
- **Proper Error Handling** - No more segfaults on 404s or POST requests
- **Request Body Limits** - 1MB maximum body size protection
- **Multi-chunk Support** - Handles large request bodies properly

## Endpoints

| Method | Endpoint | Description |
|--------|----------|-------------|
| GET    | /        | Hello World |
| GET    | /api/test | Get Redis key 'test' |
| POST   | /api/test | Set Redis key 'test' |
| GET    | /api/health | Health check with Redis TLS status |

## Requirements

- System-installed uWebSockets
- System-installed Redis++ with TLS support
- System-installed nlohmann/json library
- TLS-enabled Redis server running on port 6379
- **GCC 14.2.1+ compiler with C++23 support** (required for `std::print`)
- OpenSSL/TLS libraries

### Compiler Requirements

This project uses **`std::print`** which requires:
- **GCC 14.2.1 or later**
- **C++23 standard** (`-std=c++23`)

**Note:** `std::print` is **not available** in C++20. If you need C++20 compatibility, replace `std::print` calls with `std::cout` or use the `fmt` library.

#### Testing `std::print` Compatibility

To verify your compiler supports `std::print`:

```bash
cd testing
./build.sh
```

This will test `std::print` with different C++ standards and show compatibility results.

## Quick Start

### 1. Build the API

```bash
./build.sh
```

Or manually:

```bash
make all
```

### 2. Generate SSL Certificates (if needed)

```bash
make certs
```

### 3. Start the API Server

```bash
./api
```

The server will start on `https://localhost:3000`

### 4. Test the Endpoints

```bash
make test
```

Or manually:

```bash
# Hello World
curl -k https://localhost:3000/

# Health Check
curl -k https://localhost:3000/api/health

# Set Redis key (raw text)
curl -k -X POST -d "Hello Redis TLS!" https://localhost:3000/api/test

# Set Redis key (JSON format)
curl -k -X POST -H "Content-Type: application/json" -d '{"value": "Hello from JSON!"}' https://localhost:3000/api/test

# Get Redis key
curl -k https://localhost:3000/api/test

# Test 404 handling
curl -k https://localhost:3000/nonexistent

# Test large request body (should work up to 1MB)
curl -k -X POST -d "$(python3 -c 'print("A" * 1000)')" https://localhost:3000/api/test

# Test invalid JSON
curl -k -X POST -H "Content-Type: application/json" -d '{"wrong": "field"}' https://localhost:3000/api/test
```

## Build System

### Makefile Targets

- `make all` - Build the API server (default)
- `make run` - Build and run the API server
- `make check` - Check system dependencies
- `make certs` - Generate SSL certificates
- `make test` - Build and test endpoints
- `make clean` - Clean build artifacts
- `make help` - Show help

### CMake Build

```bash
mkdir build
cd build
cmake ..
make
```

## Configuration

### Redis TLS Connection

The API connects to Redis using TLS on:
- Host: `127.0.0.1`
- Port: `6379`
- TLS verification: Disabled (for development)

### SSL Certificates

SSL certificates are loaded from:
- Certificate: `ssl/cert.pem`
- Private Key: `ssl/key.pem`

Generate certificates with: `./gen_certs.sh` or `make certs`

## Architecture

```
┌─────────────────┐    HTTPS/TLS    ┌─────────────────┐
│   Client        │ ◄──────────────► │ uWebSockets SSL │
└─────────────────┘                 └─────────────────┘
                                            │
                                            │ C++ API
                                            ▼
                                    ┌─────────────────┐
                                    │ Redis++ TLS     │
                                    └─────────────────┘
                                            │
                                            │ TLS Connection
                                            ▼
                                    ┌─────────────────┐
                                    │ Redis Server    │
                                    │ (TLS Enabled)   │
                                    └─────────────────┘
```

## Security

- **End-to-end TLS** - Both HTTP and Redis connections use TLS
- **SSL Certificates** - Self-signed certificates for development
- **CORS Security** - Configurable cross-origin policies

## Performance

- **Optimized Build** - GCC flags for i9-10900K architecture
- **Connection Pooling** - Redis++ handles connection pooling automatically
- **Async Operations** - uWebSockets non-blocking architecture
- **LTO Optimization** - Link-time optimization enabled

## Development

### Adding New Endpoints

1. Add route handler in `main.cpp`
2. Implement Redis operations using `RedisManager`
3. Rebuild with `make all`

### Debugging

Build with debug symbols:

```bash
make clean
CXXFLAGS="-g -O0" make all
```

## Troubleshooting

### Common Issues

1. **Redis connection failed**
   - Ensure Redis TLS server is running on port 6379
   - Check Redis TLS configuration

2. **SSL certificate errors**
   - Run `make certs` to generate certificates
   - Verify certificate paths in `main.cpp`

3. **Build errors**
   - Check system dependencies with `make check`
   - Ensure uWebSockets and Redis++ are installed

### System Dependencies

Check installation status:

```bash
make check
```

This will verify:
- uWebSockets headers and libraries
- Redis++ TLS headers and libraries
- hiredis TLS support# scalable-backend
# backup
# backup
