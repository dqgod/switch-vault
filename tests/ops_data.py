"""只允许在回环隔离测试容器执行。验证备份还原前后的设备、版本及内容。"""
import hashlib
import http.client
import json
from pathlib import Path
import secrets
import ssl
import struct
import sys

def sha(b):
    return hashlib.sha256(b).hexdigest()

def package():
    names, headers, content = b"", b"", b""
    meta = "<ContentMeta><Type>Application</Type><Id>0x010000000000f000</Id><Version>0</Version>"
    members = []
    for index, kind in enumerate(("Program", "Meta", "Control")):
        raw = bytes([index]) * 4096
        hash_value = sha(raw)
        key = hash_value[:32]
        members.append((key + (".cnmt.nca" if kind=="Meta" else ".nca"), raw))
        meta += f"<Content><Type>{kind}</Type><Id>{key}</Id><Hash>{hash_value}</Hash><Size>4096</Size></Content>"
    members.append(("content.cnmt.xml", (meta + "</ContentMeta>").encode()))
    for name, data in members:
        headers += struct.pack("<QQII",len(content),len(data),len(names),0)
        names += name.encode()+b"\0"
        content += data
    return struct.pack("<4sIII",b"PFS0",len(members),len(names),0)+headers+names+content

mode, port, directory = sys.argv[1:]
root = Path(directory).resolve()
if root.parent != Path("/tmp") or not root.name.startswith("sv-test-"):
    raise ValueError("仅限测试目录")
context = ssl.create_default_context(cafile=str(root/"store/server.crt"))
cookie = ""
def request(method,path,body=None,token=None,headers=None):
    global cookie
    client = http.client.HTTPSConnection("127.0.0.1", int(port), context=context, timeout=20)
    opts={"Origin":"https://127.0.0.1:"+port,"Content-Type":"application/json"}
    if token:
        opts["Authorization"]="Bearer "+token
    elif cookie:
        opts["Cookie"]=cookie
    if headers:
        opts.update(headers)
    if isinstance(body,dict):
        body=json.dumps(body).encode()
    client.request(method,"/api/v1/"+path,body=body,headers=opts)
    res=client.getresponse()
    if res.getheader("Set-Cookie"):
        cookie=res.getheader("Set-Cookie").split(";")[0]
    raw=res.read()
    client.close()
    if res.status!=200:
        raise ValueError(f"{method} {path}: {res.status}")
    return json.loads(raw) if "json" in res.getheader("Content-Type","") else raw

archive=(Path(__file__).resolve().parents[1]/"docs/fixtures/save-v1-test.zip").read_bytes()
content=package()
request("POST","sessions",{"password":(root/"home/initial-password").read_text().strip()})
if mode=="seed":
    profile=request("GET","profiles")[0]["id"]
    code=request("POST","pairing-codes")["code"]
    device=request("POST","devices/pair",{"code":code,"name":"隔离设备"})
    request("PUT",f"profiles/{profile}/devices/"+device["id"])
    token=device["token"]
    request("PUT","bindings",{"userId":"1"*64,"profileId":profile},token)
    boundary=secrets.token_hex(16)
    data=(f'--{boundary}\r\nContent-Disposition: form-data; name="file"; filename="test.zip"\r\n\r\n'.encode()
          +archive+f"\r\n--{boundary}--\r\n".encode())
    preview=request("POST","save-previews",data,headers={"Content-Type":"multipart/form-data; boundary="+boundary})
    for i in (1,2):
        request("POST","save-previews/"+preview["id"]+"/commit",{"profileId":profile,"titleId":preview["titleId"],"note":f"版本{i}"},headers={"Idempotency-Key":secrets.token_hex(16)})
    key=request("POST","uploads",{"name":"synthetic.nsp","size":len(content),"sha256":sha(content)})["id"]
    request("PATCH","uploads/"+key,content,headers={"Upload-Offset":"0"})
    game=request("POST","uploads/"+key+"/complete")
    request("PATCH","games/"+game["id"],{"published":True})
    (root/"auth").write_text(token)
elif mode=="restore":
    token=(root/"auth").read_text()
    profile=request("GET","bindings",token=token)[0]["profileId"]
    records=request("GET","saves",token=token)
    assert [s["version"] for s in records]==[2,1]
    for record in records:
        assert record["profileId"]==profile and record["note"]=="版本"+str(record["version"])
        assert archive==request("GET","saves/"+record["id"]+"/archive",token=token)
    game=request("GET","games",token=token)[0]
    assert game["published"] and game["sha256"]==sha(content)
    assert request("GET","games/"+game["id"]+"/content",token=token)==content
    print("PASS OPS-02 还原实例的绑定、设备凭据、v1/v2、备注、ZIP、上架状态和内容逐字节复核")

