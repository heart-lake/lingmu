'''
环境模块
此模块除标准库之外没有任何依赖
'''

import os
import sys

shells = [
    {
        "name": "powershell 7 注意必须是 7 不能是 5",
        "is": lambda: os.environ.get("PSModulePath") is not None,
        "loading": r'''
                    function .\lingmu.py { & python.exe .\lingmu.py @args };
                    function lingmu.py { & python.exe .\lingmu.py @args };
                    .\.venv\Scripts\Activate.ps1;
                    $env:LINGMU_ENVIRONMENT=1
                    '''
    },
    {
        "name": "bash",
        "is": lambda: "bash" in os.environ.get("SHELL", ""),
        "loading": r'''
                    function lingmu.py() { python ./lingmu.py "$@"; };
                    source .venv/bin/activate;
                    export LINGMU_ENVIRONMENT=1
                    '''
    },
    {
        "name": "nu shell",
        # 通过环境变量判断是否为 nu shell
        "is": lambda: os.environ.get("NU_VERSION") is not None,
        "loading": r'''
                    powershell.exe;
                    function .\lingmu.py { & python.exe .\lingmu.py @args };
                    function lingmu.py { & python.exe .\lingmu.py @args };
                    .\.venv\Scripts\Activate.ps1;
                    $env:LINGMU_ENVIRONMENT=1
                    '''
    }
]

def check() -> bool:
    if os.environ.get("LINGMU_ENVIRONMENT") == "1":
        return True
    print("环境未加载")
    print('若未创建 Python 虚拟环境, 请先执行 "python3 -m venv .venv" 创建虚拟环境')
    print("目前已支持以下 shell 环境:")
    for shell in shells:
        print(f"  - {shell['name']}")
    for shell in shells:
        if shell["is"]():
            print(f"目前使用的可能是 {shell['name']}, 若确实是, 请在该环境中执行以下命令加载环境:")
            print("    " + shell["loading"])
    return False
