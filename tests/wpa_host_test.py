#!/usr/bin/env python3
"""WPA2 against an independent implementation: this plays the access point
(Python's hashlib/hmac and the `cryptography` package) and feeds the kernel's
zkt/net/wpa.c, built for the host, EAPOL messages 1 and 3, a group key
message and CCMP frames, then checks every reply, MIC and key. Skipped when
gcc or the cryptography package is missing."""
import os, shutil, subprocess, sys, tempfile
HERE = os.path.dirname(os.path.abspath(__file__))
try:
    import cryptography  # noqa: F401
except ImportError:
    print("SKIP: wpa_host_test: no `cryptography` package")
    sys.exit(0)
if not shutil.which("gcc"):
    print("SKIP: wpa_host_test: no gcc")
    sys.exit(0)
tmp = tempfile.mkdtemp()
subprocess.run(["gcc", "-O1", "-Wall", "-I", os.path.join(HERE, "wpa", "inc"), "-I",
                os.path.join(HERE, "..", "zkt", "net"), "-o", os.path.join(tmp, "harness"),
                os.path.join(HERE, "wpa", "harness.c"), os.path.join(HERE, "..", "zkt", "net", "wpa.c")],
               check=True)
os.chdir(tmp)
import hashlib, hmac, struct
from cryptography.hazmat.primitives.keywrap import aes_key_wrap
from cryptography.hazmat.primitives.ciphers.aead import AESCCM
pw="correct horse battery"; ssid=b"TP-Link_BB14"
aa=bytes.fromhex("aabbccddeeff"); spa=bytes.fromhex("020000000001")
pmk=hashlib.pbkdf2_hmac("sha1",pw.encode(),ssid,4096,32)
anonce=bytes(range(32)); snonce=b"\x5a"*32
def prf(k,label,data,n):
    r=b"";i=0
    while len(r)<n:
        r+=hmac.new(k,label+b"\0"+data+bytes([i]),"sha1").digest();i+=1
    return r[:n]
data=min(aa,spa)+max(aa,spa)+min(anonce,snonce)+max(anonce,snonce)
ptk=prf(pmk,b"Pairwise key expansion",data,48)
kck,kek,tk=ptk[:16],ptk[16:32],ptk[32:]
def eapol(ki,replay,nonce,keydata,keylen=16):
    body=bytes([2])+struct.pack(">HH",ki,keylen)+struct.pack(">Q",replay)+nonce+b"\0"*16+b"\0"*8+b"\0"*8+b"\0"*16+struct.pack(">H",len(keydata))+keydata
    f=bytes([2,3])+struct.pack(">H",len(body))+body
    return f
def mic(f):
    z=bytearray(f); z[81:97]=b"\0"*16
    return hmac.new(kck,bytes(z),"sha1").digest()[:16]
def sign(f):
    f=bytearray(f); f[81:97]=mic(bytes(f)); return bytes(f)
rsn=bytes.fromhex("30140100000fac040100000fac040100000fac020000")
gtk=bytes(range(100,116))
def kde(keyid,g): return bytes([0xdd,0x16,0,0x0f,0xac,1,keyid,0])+g
def pad(b):
    b+=b"\xdd"
    while len(b)%8: b+=b"\0"
    return b
m1=eapol(0x008a,1,anonce,b"")
m3=sign(eapol(0x13ca,2,anonce,aes_key_wrap(kek,pad(rsn+kde(1,gtk)))))
gtk2=bytes(range(200,216))
g1=sign(eapol(0x1382,3,b"\0"*32,aes_key_wrap(kek,pad(kde(2,gtk2))),keylen=16))
def w(n,b): open(n,"wb").write(b)
w("m1.bin",m1);w("m3.bin",m3);w("g1.bin",g1)
sta=spa; sa=bytes.fromhex("112233445566")
def ccm(key,a2,pn,hdr,body,qos=False):
    nonce=bytes([0])+a2+pn.to_bytes(6,"big")
    fc0=hdr[0]&0x8f; fc1=hdr[1]&~0x38&0xff
    aad=bytes([fc0,fc1])+hdr[4:22]+bytes([hdr[22]&0x0f,0])
    return nonce,aad,AESCCM(key,tag_length=8)
hdr=bytes([0x08,0x42,0,0])+sta+aa+sa+bytes([0x10,0x00])
pn=5; nonce,aad,c=ccm(tk,aa,pn,hdr,None)
payload=b"\xaa\xaa\x03\0\0\0\x08\x00"+b"hello unicast"
enc=struct.pack("<HBB",pn&0xffff,0,0x20)+(pn>>16).to_bytes(4,"little")+c.encrypt(nonce,payload,aad)
w("hdr.bin",hdr);w("enc.bin",enc)
ghdr=bytes([0x08,0x42,0,0])+b"\xff"*6+aa+sa+bytes([0x20,0x00])
gpn=9; nonce,aad,c=ccm(gtk2,aa,gpn,ghdr,None)
gp=b"\xaa\xaa\x03\0\0\0\x08\x06"+b"group data"
genc=struct.pack("<HBB",gpn&0xffff,0,0x80|0x20)+(gpn>>16).to_bytes(4,"little")+c.encrypt(nonce,gp,aad)
w("ghdr.bin",ghdr);w("genc.bin",genc)
# tx: STA -> AP, header to-DS protected
thdr=bytes([0x08,0x41|0x40,0,0])+aa+spa+sa+bytes([0x30,0])
w("thdr.bin",thdr); tbody=b"\xaa\xaa\x03\0\0\0\x08\x00"+b"from sta"; w("tbody.bin",tbody)
r = subprocess.run(["./harness", pw, ssid.decode(), aa.hex(), spa.hex()], capture_output=True, text=True)
assert r.returncode == 0, r.stderr
out = open("m2.bin", "rb").read()
assert out[17:49] == snonce and out[81:97] == mic(out) and out[99:] == rsn and struct.unpack(">H", out[5:7])[0] == 0x010a, "message 2"
m4 = open("m4.bin", "rb").read()
assert m4[81:97] == mic(m4) and struct.unpack(">H", m4[5:7])[0] == 0x030a and struct.unpack(">Q", m4[9:17])[0] == 2, "message 4"
g2 = open("g2.bin", "rb").read()
assert g2[81:97] == mic(g2) and struct.unpack(">H", g2[5:7])[0] == 0x0302 and struct.unpack(">Q", g2[9:17])[0] == 3, "group reply"
assert open("tk.bin", "rb").read() == tk, "pairwise key"
assert open("dec.bin", "rb").read().endswith(b"hello unicast"), "CCMP unicast decrypt"
assert "replay -> -1" in r.stdout, "CCMP replay not refused"
assert open("gdec.bin", "rb").read().endswith(b"group data"), "CCMP group decrypt"
te = open("tenc.bin", "rb").read()
pnr = te[0] | te[1] << 8 | te[4] << 16 | te[5] << 24 | te[6] << 32 | te[7] << 40
nonce, aad, c = ccm(tk, spa, pnr, thdr, None)
assert c.decrypt(nonce, te[8:], aad).endswith(b"from sta"), "CCMP encrypt"
print("PASS: WPA2 handshake and CCMP agree with an independent implementation")
