"""The window of UzCatalog as tools for an assistant (MCP over stdin and stdout). Only standard Python.

    uzcatalog_mcp.py                      the window whose process id is in the variable UZCATALOG, else the only one that is open
    uzcatalog_mcp.py --ask '{"do": "status"}'    one question from a command line, its answer printed
"""
import base64
import json
import os
import sys
from pathlib import Path

VERSIONS = ("2025-11-25", "2025-06-18", "2025-03-26", "2024-11-05")
PIPES = "\\\\.\\pipe\\"
LONGEST_TEXT = 40000
METHOD_NOT_FOUND, NOT_JSON = -32601, -32700

INSTRUCTIONS = """Controls UzCatalog, the window that the person is looking at: what you change here they see at once.
Look first: status says what is open. commands lists everything that command can do: tabs, entries, pieces, clips, second, speed, camera, what is
worn and ridden, colours, and the painted map of the cloth. Judge a change of an animation with strip, and of a form or a paint with picture.
After you changed files of a model, command refresh reads the list again. Leave the view where the person can see what changed."""

NUMBER = {"type": "number"}
TOOLS = [
    {"name": "status", "description": "What is open in the catalogue: entry, piece, tab, clip, second, speed, camera.", "inputSchema": {"type": "object", "properties": {}}},
    {"name": "commands", "description": "Every command of the catalogue with its arguments, for the tool command.", "inputSchema": {"type": "object", "properties": {}}},
    {"name": "command", "description": "Does one command in the window, as clip with {\"name\": \"walk\", \"second\": 0.4, \"play\": false}. It waits until what was opened before is loaded.",
     "inputSchema": {"type": "object", "properties": {"name": {"type": "string"}, "arguments": {"type": "object", "description": "As commands says"}}, "required": ["name"]}},
    {"name": "picture", "description": "A picture of the view as it stands now.", "inputSchema": {"type": "object", "properties": {"width": NUMBER, "height": NUMBER}}},
    {"name": "strip", "description": "Six pictures of the clip in order, left to right and then the row below, round the moment where it stands or from one that you say.",
     "inputSchema": {"type": "object", "properties": {"from": {**NUMBER, "description": "First second"}, "step": {**NUMBER, "description": "Seconds between two pictures"}}}},
]


class Refused(Exception):
    pass


def window():
    own = os.environ.get("UZCATALOG")
    if own:
        return PIPES + "UzCatalog-" + own
    found = [each for each in os.listdir(PIPES) if each.startswith("UzCatalog-")]
    if len(found) != 1:
        raise Refused(f"{len(found)} windows of UzCatalog can be asked; say which one in the variable UZCATALOG" if found else "No window of UzCatalog is open that can be asked")
    return PIPES + found[0]


def ask(question):
    try:
        with open(window(), "r+b", buffering=0) as pipe:
            pipe.write(json.dumps(question).encode("utf-8") + b"\n")
            said = b""
            while not said.endswith(b"\n"):
                part = pipe.read(65536)
                if not part:
                    break
                said += part
    except OSError as problem:
        raise Refused(f"The window of UzCatalog does not answer: {problem}") from None
    if not said:
        raise Refused("The window of UzCatalog closed before it answered")
    answer = json.loads(said)
    if "error" in answer:
        raise Refused(answer["error"])
    return answer["result"]


def use(name, arguments):
    if name not in [each["name"] for each in TOOLS]:
        raise Refused(f"There is no tool {name}")
    if name in ("picture", "strip"):
        made = ask({"do": name, "arguments": arguments})
        file = Path(made["file"])
        try:
            data = base64.b64encode(file.read_bytes()).decode("ascii")
        finally:
            file.unlink(missing_ok=True)
        return [{"type": "text", "text": made["about"]}, {"type": "image", "data": data, "mimeType": "image/png"}]
    if name == "command":
        arguments = {"do": name, "name": arguments.get("name", ""), "arguments": arguments.get("arguments") or {}}
    else:
        arguments = {"do": name}
    text = json.dumps(ask(arguments), ensure_ascii=False)
    return [{"type": "text", "text": text if len(text) <= LONGEST_TEXT else text[:LONGEST_TEXT] + " ... (cut; ask for less)"}]


def answer(method, parameters):
    if method == "initialize":
        asked = parameters.get("protocolVersion")
        return {"protocolVersion": asked if asked in VERSIONS else VERSIONS[0], "capabilities": {"tools": {}},
                "serverInfo": {"name": "uzcatalog", "title": "UzCatalog", "version": "1.0.0"}, "instructions": INSTRUCTIONS}
    if method == "ping":
        return {}
    if method == "tools/list":
        return {"tools": TOOLS}
    if method == "tools/call":
        try:
            return {"content": use(parameters.get("name"), parameters.get("arguments") or {}), "isError": False}
        except (Refused, OSError, ValueError, KeyError) as problem:
            return {"content": [{"type": "text", "text": str(problem)}], "isError": True}
    raise LookupError(method)


def send(message):
    sys.stdout.write(json.dumps({"jsonrpc": "2.0", **message}, ensure_ascii=False) + "\n")
    sys.stdout.flush()


def main():
    sys.stdin.reconfigure(encoding="utf-8")
    sys.stdout.reconfigure(encoding="utf-8", newline="\n")
    if "--ask" in sys.argv:
        try:
            print(json.dumps(ask(json.loads(sys.argv[sys.argv.index("--ask") + 1])), ensure_ascii=False, indent=1))
        except Refused as problem:
            sys.exit(str(problem))
        return
    for line in sys.stdin:
        if not line.strip():
            continue
        try:
            message = json.loads(line)
        except ValueError:
            send({"id": None, "error": {"code": NOT_JSON, "message": "This is not JSON"}})
            continue
        if "id" not in message or "method" not in message:
            continue
        try:
            send({"id": message["id"], "result": answer(message["method"], message.get("params") or {})})
        except LookupError as problem:
            send({"id": message["id"], "error": {"code": METHOD_NOT_FOUND, "message": f"There is no method {problem}"}})


if __name__ == "__main__":
    main()
