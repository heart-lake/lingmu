"""
lingmu 工程的构建系统

经典用法是
lingmu.py --app <app_name> <在该 app 目录下执行的 cli 命令>
"""

import sys

def main():
    from build import environment
    if not environment.check():
        sys.exit(1)

    # 依赖都放在环境检查下面，是为了保证环境检查部分的代码只需要基础 Python 环境即可运行
    import subprocess
    import os
    from rich.console import Console

    console = Console(highlight=False)
    rprint = console.print

    if(len(sys.argv) < 4):
        rprint("[bold red]参数错误[/bold red]")
        rprint("[bold green]Usage:[/bold green] [bold cyan]lingmu.py[/bold cyan] [cyan]--app <app_name> <command>[/cyan]")
        sys.exit(1)
    if(sys.argv[1] == "--app" or sys.argv[1] == "-a"):
        app_name = sys.argv[2]
        command = sys.argv[3:]
        # 检查是否存在此目录
        if not os.path.exists('./apps/' + app_name):
            rprint("[bold red]错误[/bold red]: 应用目录 [bold cyan]apps/{}[/bold cyan] 不存在".format(app_name))
            sys.exit(1)
        os.chdir('./apps/' + app_name)
        rprint("[bold green]当前目录:", os.getcwd())
        rprint("[bold green]执行命令:", ' '.join(command))
        subprocess.run(command)

if __name__ == "__main__":
    main()
