"""Exercise optional PSP dialogue byte transport and actual result ownership.

The UI answers are declared boundary fixtures. This does not claim that an
Android dialogue was shown, or that a real user supplied these answers.
"""
from __future__ import annotations
import argparse
import hashlib
import json
from pathlib import Path
from lupa.lua51 import LuaRuntime

ROOT=Path(__file__).resolve().parents[2]


def verify():
    lua=LuaRuntime(unpack_returned_tuples=True,encoding=None)
    module_path=ROOT/"player/runtime/majiro_psp_dialog.lua"
    module=lua.execute(module_path.read_bytes())
    providers=lua.table();calls=[];answers=[];checks=0
    def define(number,provider):providers[number]=provider
    def dialog(action,token,flags,message,caption):
        calls.append((action,token,flags,message,caption))
        if action==b"begin":return b"pending"
        assert action==b"poll"
        return answers.pop(0) if answers else b"pending"
    options=lua.table_from({b"dialog":dialog})
    module.install(define,lua.table(),options)
    def call(name,*args):return providers[module.hashes[name.encode()]](lua.table(),lua.table_from(args))
    def check(value):
        nonlocal checks
        checks+=1
        assert value
    def reject(action):
        try:action()
        except Exception:check(True)
        else:raise AssertionError("Invalid dialogue invocation accepted")
    raw=b"e382b7e382b9e38386e383a0"  # Original UTF-8 bytes, not the game's CP932.
    first=call("submit",raw,0x190)
    check(first==1 and calls[-1][2:]==(260,bytes.fromhex(raw.decode()),b""))
    check(call("receipt",first,0)==0 and call("receipt",first,1)==0)
    check(call("receipt",first,3)==raw)
    before=len(calls);reject(lambda:call("submit",raw,0x90));check(len(calls)==before)
    answers.append(b"result 7");check(call("receipt",first,0)==1)
    check(call("receipt",first,1)==2)
    before=len(calls);check(call("receipt",first,0)==1 and len(calls)==before)
    second=call("submit",raw,0x90);check(second==2 and calls[-1][2]==4)
    check(call("receipt",first,0)==-2)
    answers.append(b"result 6");check(call("receipt",second,0)==1 and call("receipt",second,1)==1)
    third=call("submit",raw,0xa0);check(calls[-1][2]==0)
    answers.append(b"result 1");check(call("receipt",third,0)==1 and call("receipt",third,1)==1)
    fourth=call("submit",raw,0x90);answers.append(b"error Activity destroyed")
    check(call("receipt",fourth,0)==-1 and b"Activity destroyed"in call("receipt",fourth,2))
    fifth=call("submit",b"e3",0xa0)  # Legal original snprintf truncation is kept byte exact.
    check(calls[-1][3]==b"\xe3" and call("receipt",fifth,3)==b"e3")
    answers.append(b"result 6");check(call("receipt",fifth,0)==-1)
    for invalid,bits in ((b"0",0x90),(b"GG",0x90),(b"00",0x90),(b"ab"*512,0x90),(raw,0)):
        reject(lambda invalid=invalid,bits=bits:call("submit",invalid,bits))
    reject(lambda:call("receipt",fifth,4))
    options[b"dialog"]=None
    sixth=call("submit",raw,0x90)
    check(call("receipt",sixth,0)==-1 and b"unavailable"in call("receipt",sixth,2))
    return {"schema":1,"status":"passed","checks":checks,"transport_calls":len(calls),
        "actual_utf8_byte_preservation":True,"stale_and_nested_requests_rejected":True,
        "source_sha256":{str(path.relative_to(ROOT)):hashlib.sha256(path.read_bytes()).hexdigest()
            for path in (module_path,Path(__file__))},
        "limits":["Actual production Lua 5.1 provider; native UI answers are explicit protocol fixtures",
            "Android UI display, system fonts, focus and user interaction require device verification"],
        "stock_majiro_syscall":False,"device_verified":False}


def main():
    parser=argparse.ArgumentParser(description=__doc__);parser.add_argument("--out",type=Path)
    args=parser.parse_args();report=verify();text=json.dumps(report,indent=2)+"\n"
    if args.out:args.out.write_text(text,encoding="utf-8")
    print(text,end="")
    return report


if __name__=="__main__":main()
