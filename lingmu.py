#!/usr/bin/env python3

"""
lingmu 工程的构建系统(wrapper)

经典用法是
lingmu.py --tool cmd --app(-a) <app_name> <在该 app 目录下执行的 cli 命令>
lingmu.py --tool build --app(-a) <app_name>
lingmu.py --tool deploy --app(-a) <app_name>
lingmu.py --help(-h)
"""


if __name__ == '__main__':
    # 环境检查
    import sys
    from build import environment
    if not environment.check():
        sys.exit(1)

    # 依赖都放在环境检查下面，是为了保证环境检查部分的代码只需要基础 Python 环境即可运行
    from rich.console import Console
    import argparse
    import build.main
    import asyncio

    console = Console(highlight=False)
    rprint = console.print

    parser = argparse.ArgumentParser()
    parser.add_argument('--tool', '-t', type=str, required=True, help='指定工具: cmd 用于执行命令, build 用于构建, deploy 用于部署')
    parser.add_argument('--app', '-a', type=str, required=True, help='指定应用名称')
    parser.add_argument('cmds', type=str,nargs=argparse.REMAINDER, help='在指定应用目录下执行的命令')
    args = parser.parse_args()

    asyncio.run(build.main.main(args))

