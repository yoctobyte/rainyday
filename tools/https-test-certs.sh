#!/usr/bin/env bash
# rulswtest's certificates for HTTPS (ticket 0102) into OUTDIR, made new each run (nothing kept, no key reused):
#   ca.pem       the test CA (what NOT is told to trust: NOT_CA_FILE)
#   srv.pem/key  localhost (and 127.0.0.1), signed by it
#   rogue.pem/key  localhost as well, from a CA nobody trusts: a client must refuse it
#   tools/https-test-certs.sh OUTDIR
set -euo pipefail
d=$1
mkdir -p "$d"
cd "$d"
ext() { printf 'basicConstraints=critical,CA:FALSE\nkeyUsage=critical,digitalSignature,keyEncipherment\nextendedKeyUsage=serverAuth\nsubjectAltName=DNS:localhost,IP:127.0.0.1\n'; }
for ca in ca rogueca; do
  openssl req -x509 -newkey rsa:2048 -nodes -sha256 -days 30 -keyout $ca.key -out $ca.pem -subj "/O=Rainyday test/CN=Rainyday $ca" \
    -addext 'basicConstraints=critical,CA:TRUE' -addext 'keyUsage=critical,keyCertSign,cRLSign' 2>/dev/null
done
for s in srv:ca rogue:rogueca; do
  n=${s%%:*} ca=${s#*:}
  openssl req -newkey rsa:2048 -nodes -sha256 -keyout $n.key -out $n.csr -subj "/O=Rainyday test/CN=localhost" 2>/dev/null
  openssl x509 -req -in $n.csr -CA $ca.pem -CAkey $ca.key -CAcreateserial -days 30 -sha256 -extfile <(ext) -out $n.pem 2>/dev/null
  rm -f $n.csr
done
rm -f ./*.srl
