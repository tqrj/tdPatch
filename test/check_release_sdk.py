"""在发布前读取实际安装的 SDK，核对运行时提交号与静态库。"""

import ctypes
import json
import os
from pathlib import Path
import subprocess
import sys


def check(sdk):
    expected = subprocess.check_output(["git", "rev-parse", "HEAD"], text=True).strip()
    library = sdk / ("bin/libtdjson.dll" if os.name == "nt" else "lib/libtdjson.dylib")
    execute = ctypes.CDLL(str(library.resolve(strict=True))).td_execute
    execute.argtypes = [ctypes.c_char_p]
    execute.restype = ctypes.c_char_p
    # getOption(commit_hash) 是本机同步调用，不启动客户端或连接 Telegram。
    result = json.loads(execute(b'{"@type":"getOption","name":"commit_hash"}'))
    if result.get("@type") != "optionValueString" or result.get("value") != expected:
        raise SystemExit(f"{library} 的提交不匹配，预期 {expected}，实际 {result}")
    if expected.encode("ascii") not in (sdk / "lib/libtdcore.a").read_bytes():
        raise SystemExit(f"libtdcore.a 缺少构建提交 {expected}")
    print(f"SDK 提交核验通过 {expected}")


if __name__ == "__main__":
    sys.stdout.reconfigure(encoding="utf-8")
    check(Path(sys.argv[1]))
