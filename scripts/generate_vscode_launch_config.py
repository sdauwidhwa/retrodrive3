"""Generate the VS Code debugger configurations."""

import argparse
import json
from pathlib import Path

from project import write_if_changed


ROOT = Path(__file__).resolve().parents[1]
WORKSPACE = "${workspaceFolder}"
ARTIFACTS = f"{WORKSPACE}/build/reflection-game/artifacts/RelWithDebInfo"
ADAPTER = f"{WORKSPACE}/${{config:retrodrive.llvmBin}}/lldb-dap"
SAVES = f"{WORKSPACE}/saved_game"
# The build stages no game content, so every launch reads it from the checkout.
CONTENT = {
    "RETRODRIVE_PATH_DATA": f"{WORKSPACE}/data",
    "RETRODRIVE_PATH_ASSETS": f"{WORKSPACE}/assets",
    "RETRODRIVE_PATH_SHADERS": f"{WORKSPACE}/src/target-client/graphics/shaders",
}
PORT = "7777"
BUILD_TASK = "build"


def launch(name: str, binary: str, log: str, args: list[str], *, config: str | None = None, build: bool = False) -> dict:
    program = f"{ARTIFACTS}/{binary}"
    paths = {**CONTENT, "RETRODRIVE_PATH_LOGS": f"{WORKSPACE}/logs/{log}", "RETRODRIVE_PATH_SAVED_GAME": SAVES}
    if config:
        paths["RETRODRIVE_PATH_CONFIG"] = config
    entry = {
        "name": name,
        "type": "lldb-dap",
        "debugAdapterExecutable": ADAPTER,
        "request": "launch",
        "program": program,
        "args": args,
        "env": [f"{key}={value}" for key, value in paths.items()],
        "cwd": ARTIFACTS,
        "windows": {"debugAdapterExecutable": f"{ADAPTER}.exe", "program": f"{program}.exe"},
    }
    if build:
        entry["preLaunchTask"] = BUILD_TASK
    return entry


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--check", action="store_true", help="report whether launch.json needs regeneration")
    args = parser.parse_args()
    server = launch("multiplayer-server", "server", "vscode-server",
                    ["headless-server", PORT, f"{SAVES}/vscode-multiplayer", "--dev-wipe-incompatible-version-save"])
    clients = [
        launch(f"multiplayer-client-{index}", "client", f"vscode-client-{index}",
               ["multiplayer-join", f"127.0.0.1:{PORT}"], config=f"{WORKSPACE}/build/vscode-profile-{index}")
        for index in (1, 2)
    ]
    multiplayer = [server, *clients]
    configuration = {
        "version": "0.2.0",
        "configurations": [launch("launch-client", "client", "vscode-client", [], build=True), *multiplayer],
        "compounds": [{
            "name": "multiplayer: 1 server and 2 clients",
            "configurations": [entry["name"] for entry in multiplayer],
            "preLaunchTask": BUILD_TASK,
            "stopAll": True,
        }],
    }
    destination = ROOT / ".vscode/launch.json"
    output = json.dumps(configuration, indent=4) + "\n"
    if args.check:
        if not destination.is_file() or destination.read_text(encoding="utf-8") != output:
            parser.error("run scripts/generate_vscode_launch_config.py to refresh .vscode/launch.json")
    else:
        write_if_changed(destination, output)


if __name__ == "__main__":
    main()
