 #!/bin/bash
# System-wide Redis Certificate Generation

set -e

CERTS_DIR="/etc/ssl/redis"
DAYS=3650
REDIS_GROUP="redis"

# Create redis group if it doesn't exist
if ! getent group "$REDIS_GROUP" >/dev/null; then
    groupadd -r "$REDIS_GROUP"
fi

# Create certificates directory
mkdir -p "$CERTS_DIR"

# Generate certificates (same as your current script but with system paths)
openssl genrsa -out "$CERTS_DIR/ca.key" 4096
openssl req -x509 -new -nodes \
    -key "$CERTS_DIR/ca.key" \
    -sha256 -days $DAYS \
    -out "$CERTS_DIR/ca.crt" \
    -subj "/C=US/ST=Local/L=Local/O=Redis/OU=Certificate Authority/CN=Redis-CA"

openssl genrsa -out "$CERTS_DIR/redis-server.key" 4096
openssl req -new \
    -key "$CERTS_DIR/redis-server.key" \
    -out "$CERTS_DIR/redis-server.csr" \
    -subj "/C=US/ST=Local/L=Local/O=Redis/OU=Server/CN=localhost"

# Server extensions
cat > "$CERTS_DIR/server.ext" << EOF
authorityKeyIdentifier=keyid,issuer
basicConstraints=CA:FALSE
keyUsage = digitalSignature, nonRepudiation, keyEncipherment, dataEncipherment
subjectAltName = @alt_names

[alt_names]
DNS.1 = localhost
IP.1 = 127.0.0.1
IP.2 = ::1
EOF

openssl x509 -req \
    -in "$CERTS_DIR/redis-server.csr" \
    -CA "$CERTS_DIR/ca.crt" \
    -CAkey "$CERTS_DIR/ca.key" \
    -CAcreateserial \
    -out "$CERTS_DIR/redis-server.crt" \
    -days $DAYS -sha256 \
    -extfile "$CERTS_DIR/server.ext"

# Set permissions
chown -R root:$REDIS_GROUP "$CERTS_DIR"
chmod 750 "$CERTS_DIR"
chmod 640 "$CERTS_DIR"/*.crt
chmod 640 "$CERTS_DIR"/*.key

# Clean up
rm -f "$CERTS_DIR"/*.csr "$CERTS_DIR"/*.ext "$CERTS_DIR"/*.srl

echo "Certificates generated in $CERTS_DIR"

