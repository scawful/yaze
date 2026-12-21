from cryptography import x509
from cryptography.x509.oid import NameOID
from cryptography.hazmat.primitives import hashes, serialization
from cryptography.hazmat.primitives.asymmetric import ec
import ipaddress, secrets, os, datetime, sys, json, base64
from pathlib import Path

os.umask(0o077)
world = sys.argv[1] == "--world"
if world:
    import subprocess
    host = subprocess.check_output(["/usr/sbin/scutil", "--get", "LocalHostName"], text=True).strip() + ".local"
    subject_name = x509.DNSName(host)
else:
    ip = ipaddress.ip_address(sys.argv[1])
    host = str(ip)
    subject_name = x509.IPAddress(ip)
if not world and (not isinstance(ip, ipaddress.IPv4Address) or not any(
    ip in ipaddress.ip_network(cidr)
    for cidr in ("10.0.0.0/8", "192.168.0.0/16", "172.16.0.0/12")
)):
    raise SystemExit("Specify this Mac's private IPv4 address.")
from storage import private as directory, prepare

prepare()
os.chdir(directory)
if any(Path(f).exists() for f in ("Mac.json", "key.pem", "mac.pem")):
    raise SystemExit("pair file exists")
key = ec.generate_private_key(ec.SECP256R1())
subject = x509.Name([x509.NameAttribute(NameOID.COMMON_NAME, "Yaze Remote")])
now = datetime.datetime.now(datetime.timezone.utc)
cert = (
    x509.CertificateBuilder()
    .subject_name(subject)
    .issuer_name(subject)
    .public_key(key.public_key())
    .serial_number(x509.random_serial_number())
    .not_valid_before(now - datetime.timedelta(minutes=10))
    .not_valid_after(now + datetime.timedelta(days=365 if world else 7))
    .add_extension(x509.SubjectAlternativeName([subject_name]), critical=False)
    .add_extension(
        x509.ExtendedKeyUsage([x509.oid.ExtendedKeyUsageOID.SERVER_AUTH]),
        critical=False,
    )
    .sign(key, hashes.SHA256())
)
Path("mac.pem").write_bytes(cert.public_bytes(serialization.Encoding.PEM))
Path("key.pem").write_bytes(
    key.private_bytes(
        serialization.Encoding.PEM,
        serialization.PrivateFormat.PKCS8,
        serialization.NoEncryption(),
    )
)
Path("Mac.json").write_text(
    json.dumps(
        dict(
            host=host,
            token=secrets.token_urlsafe(32),
            cert=base64.b64encode(
                cert.public_bytes(serialization.Encoding.DER)
            ).decode(),
        )
    )
)
