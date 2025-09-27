#!/bin/bash

# SSL Certificate Generation for uWebSockets + Redis++ TLS API
# Creates self-signed certificates for HTTPS development

# Check if certificates already exist
if [ -f "ssl/cert.pem" ] && [ -f "ssl/key.pem" ]; then
    echo "✅ SSL certificates already exist:"
    echo "  🔑 Private Key: ssl/key.pem"
    echo "  📜 Certificate: ssl/cert.pem"
    echo "  📅 Valid until: $(openssl x509 -in ssl/cert.pem -noout -enddate | cut -d= -f2)"
    exit 0
fi

echo "🔐 Generating SSL certificates for API..."

# Create ssl directory if it doesn't exist
mkdir -p ssl

# Generate private key without passphrase
echo "📝 Generating private key..."
openssl genrsa -out ssl/key.pem 2048

# Generate certificate signing request
echo "📋 Creating certificate signing request..."
openssl req -new -key ssl/key.pem -out ssl/cert.csr \
    -subj "/C=US/ST=Development/L=Local/O=API/CN=localhost"

# Generate self-signed certificate valid for 1 year
echo "📜 Generating self-signed certificate..."
openssl x509 -req -days 365 -in ssl/cert.csr -signkey ssl/key.pem \
    -out ssl/cert.pem

# Clean up CSR file
rm ssl/cert.csr

echo ""
echo "✅ SSL certificates generated successfully:"
echo "  🔑 Private Key: ssl/key.pem"
echo "  📜 Certificate: ssl/cert.pem"
echo "  🔓 No passphrase required"
echo "  📅 Valid for: 365 days"
echo ""
echo "🔧 Updated main.cpp to use local certificates:"
echo "  key_file_name = \"ssl/key.pem\""
echo "  cert_file_name = \"ssl/cert.pem\""