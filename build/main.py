import subprocess
from rich.console import Console
import time

console = Console(highlight=False)
rprint = console.print

async def main(args):
    rprint("[bold green]lingmu.py[/bold green] 开始执行")
    try:
        start = time.time()
        match args.tool:
            case 'cmd':
                command = args.cmds
                subprocess.run(command, cwd='apps/' + args.app)
            case 'build':
                match args.app:
                    case 'edge':
                        subprocess.run(
                            'cmake --preset debug && cmake --build --preset debug',
                            cwd='apps/' + args.app,
                            check=True,
                        )
                    case 'firmware':
                        subprocess.run(
                            'bash -c \"idf.py build\"',
                            cwd='apps/' + args.app,
                            check=True,
                        )
                    case 'frontend':
                        subprocess.run(
                            'pnpm run build',
                            cwd='apps/' + args.app,
                            check=True,
                        )
                    case _:
                        rprint("[bold red]错误[/bold red]: 未知应用 [bold cyan]{}[/bold cyan]".format(args.app))
            case 'deploy':
                # 一般就是启动或者烧录
                match args.app:
                    case 'edge':
                        subprocess.run(
                            './build/lingmu/lingmu.exe',
                            cwd='apps/' + args.app,
                            check=True,
                        )
                    case 'firmware':
                        subprocess.run(
                            'bash -c \"idf.py flash\"',
                            cwd='apps/' + args.app,
                            check=True,
                        )
                    case 'frontend':
                        subprocess.run(
                            'pnpm run release:windows && pnpm run release:android',
                            cwd='apps/' + args.app,
                            check=True,
                        )
                    case _:
                        rprint("[bold red]错误[/bold red]: 未知应用 [bold cyan]{}[/bold cyan]".format(args.app))
                pass
            case _:
                rprint("[bold red]错误[/bold red]: 未知工具 [bold cyan]{}[/bold cyan]".format(args.tool))
    except Exception as e:
        rprint("[bold red]错误[/bold red]: {}".format(e))
    except KeyboardInterrupt as e:
        rprint("[bold red]错误[/bold red]: 用户中断执行")
    finally:
        end = time.time()
        rprint("[bold green]lingmu.py[/bold green] 执行结束, 共耗时: {:.2f} 秒".format(end - start))
