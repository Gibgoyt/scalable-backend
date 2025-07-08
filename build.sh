#!/bin/bash

# uWebSockets + Redis++ TLS API Build Script
# Integrated REST API with TLS support

echo "🔧 Building uWebSockets + Redis++ TLS API"
echo "========================================"

# Colors for output
RED='\033[0;31m'
GREEN='\033[0;32m'
YELLOW='\033[1;33m'
BLUE='\033[0;34m'
NC='\033[0m' # No Color

# Function to print colored output
print_status() {
    echo -e "${GREEN}✓${NC} $1"
}

print_error() {
    echo -e "${RED}✗${NC} $1"
}

print_warning() {
    echo -e "${YELLOW}⚠${NC} $1"
}

print_info() {
    echo -e "${BLUE}ℹ${NC} $1"
}

# Check if make is available
if ! command -v make &> /dev/null; then
    print_error "make command not found. Please install build-essential."
    exit 1
fi

# Check if SSL certificates exist
if [ ! -f "./ssl/ssl/cert.pem" ] || [ ! -f "./ssl/ssl/key.pem" ]; then
    print_warning "SSL certificates not found. Generating..."
    make certs
    if [ $? -eq 0 ]; then
        print_status "SSL certificates generated successfully"
    else
        print_error "Failed to generate SSL certificates"
        exit 1
    fi
else
    print_status "SSL certificates found"
fi

# Check system dependencies
print_info "Checking system dependencies..."
make check

# Build the API
print_info "Building API..."
make clean
make all

if [ $? -eq 0 ]; then
    print_status "Build completed successfully!"
    print_info "API server executable: ./api"
    print_info "Endpoints available:"
    echo "  GET  /                - Hello World"
    echo "  GET  /api/test        - Get Redis key 'test'"
    echo "  POST /api/test        - Set Redis key 'test'"
    echo "  GET  /api/health      - Health check with Redis TLS status"
    echo ""
    print_info "To run the server: ./api"
    print_info "To test endpoints: make test"
    print_info "Server will run on: https://localhost:3000"
    print_warning "Make sure Redis TLS server is running on port 6379"
else
    print_error "Build failed!"
    exit 1
fi
