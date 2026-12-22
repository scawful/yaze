"""Ephemeral test identity for a private loopback-only project helper."""
import base64
import datetime
import ipaddress
import secrets
import ssl

from cryptography import x509
from cryptography.x509.oid import NameOID
from cryptography.hazmat.primitives import hashes, serialization
from cryptography.hazmat.primitives.asymmetric import ec

import world_host as host


def configure(root):
    key = ec.generate_private_key(ec.SECP256R1())
    name = x509.Name([x509.NameAttribute(NameOID.COMMON_NAME,"Studio test")])
    now = datetime.datetime.now(datetime.timezone.utc)
    cert = (x509.CertificateBuilder().subject_name(name).issuer_name(name)
        .public_key(key.public_key()).serial_number(x509.random_serial_number())
        .not_valid_before(now-datetime.timedelta(minutes=5)).not_valid_after(now+datetime.timedelta(hours=1))
        .add_extension(x509.SubjectAlternativeName([x509.DNSName("studio-test.local"),
            x509.IPAddress(ipaddress.ip_address("127.0.0.1"))]), critical=False)
        .add_extension(x509.ExtendedKeyUsage([x509.oid.ExtendedKeyUsageOID.SERVER_AUTH]),critical=False)
        .sign(key,hashes.SHA256()))
    (root/"cert").write_bytes(cert.public_bytes(serialization.Encoding.PEM))
    (root/"key").write_bytes(key.private_bytes(serialization.Encoding.PEM,serialization.PrivateFormat.PKCS8,
                                                serialization.NoEncryption()))
    host.private = root
    host.pair = dict(host="studio-test.local",token=secrets.token_urlsafe(32),
                     cert=base64.b64encode(cert.public_bytes(serialization.Encoding.DER)).decode())
    host.tls = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    host.tls.load_cert_chain(root/"cert",root/"key")
