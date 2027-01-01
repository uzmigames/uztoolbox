"""Speaks like `claude` with JSON lines and costs nothing: for the tests and the pictures of the assistant's column.

What is written to it says what it does: "pergunta" asks with options, "permissao" asks to run a command, "recusa" is refused by a
rule, "cai" falls in the middle, "lixo" writes a line that is no JSON, "longo" goes on until it is stopped; all else is answered
with what it was told (the line of the view and the number of pictures), a tool and accented text.
"""
import json
import os
import pathlib
import queue
import sys
import threading
import time
import uuid

sys.stdin.reconfigure(encoding="utf-8")
sys.stdout.reconfigure(encoding="utf-8", newline="\n")


def option(name):
    return sys.argv[sys.argv.index(name) + 1] if name in sys.argv and sys.argv.index(name) + 1 < len(sys.argv) else ""


if sys.argv[1:3] == ["auth", "status"]:          # who it is: said at once, and the program ends
    print(json.dumps({"loggedIn": True, "email": "stand-in", "subscriptionType": "none"}))
    sys.exit(0)

session = option("--resume") or option("--session-id") or str(uuid.uuid4())
mode = option("--permission-mode") or "default"
count = 0
lines = queue.Queue()
stopped = threading.Event()


def send(**line):
    print(json.dumps(line | {"session_id": session}, ensure_ascii=False), flush=True)


def name(kind):
    global count
    count += 1
    return f"{kind}_{count}"


class Stopped(Exception):
    pass


def read():
    """What is meant for the conversation goes into the queue; what is asked of the program itself is answered here."""
    for line in sys.stdin:
        line = json.loads(line)
        if line["type"] == "control_request":
            kind = line["request"]["subtype"]
            answer = {}
            if kind == "initialize":
                answer = {"commands": [{"name": "compact", "description": "Resume a conversa", "argumentHint": ""}],
                          "models": [{"value": "default", "displayName": "Default", "description": "stand-in"}], "account": {}}
            send(type="control_response", response={"subtype": "success", "request_id": line["request_id"], "response": answer})
            if kind == "interrupt":
                stopped.set()
                lines.put(line)
            continue
        lines.put(line)
    lines.put(None)


def receive():
    line = lines.get()
    if line is None:
        sys.exit(0)
    return line


def say(text, pause=.02):
    message = name("msg")
    event = lambda **what: send(type="stream_event", parent_tool_use_id=None, event=what)
    event(type="message_start", message={"id": message, "role": "assistant", "content": []})
    event(type="content_block_start", index=0, content_block={"type": "text", "text": ""})
    for at in range(0, len(text), 9):
        event(type="content_block_delta", index=0, delta={"type": "text_delta", "text": text[at:at + 9]})
        time.sleep(pause)
        if stopped.is_set():
            raise Stopped
    event(type="content_block_stop", index=0)
    send(type="assistant", parent_tool_use_id=None, message={"id": message, "role": "assistant", "content": [{"type": "text", "text": text}]})
    event(type="message_stop")


def tool(what, arguments, output="", ask=False, wrong=False):
    use = name("toolu")
    send(type="assistant", parent_tool_use_id=None, message={"id": name("msg"), "role": "assistant", "content": [{"type": "tool_use", "id": use, "name": what, "input": arguments}]})
    if ask:
        request = name("req")
        send(type="control_request", request_id=request, request={"subtype": "can_use_tool", "tool_name": what, "input": arguments, "tool_use_id": use})
        while (line := receive())["type"] != "control_response":
            if line["type"] == "control_request":
                raise Stopped
        answer = line["response"].get("response", {})
        output, wrong = (json.dumps(answer.get("updatedInput", {}).get("answers", output), ensure_ascii=False), False) if answer.get("behavior") == "allow" else (answer.get("message", "no"), True)
    send(type="user", parent_tool_use_id=None, message={"role": "user", "content": [{"type": "tool_result", "tool_use_id": use, "content": output, "is_error": wrong}]})
    return output


def result(**more):
    send(**({"type": "result", "subtype": "success", "is_error": False, "duration_ms": 900, "num_turns": 1, "result": "", "total_cost_usd": 0,
             "usage": {"input_tokens": 10, "output_tokens": 20}} | more))


threading.Thread(target=read, daemon=True).start()
while True:
    line = receive()
    if line["type"] != "user":
        continue
    stopped.clear()
    if os.environ.get("UZCATALOG_TEST_HOME"):           # a conversation goes on only when its file is there, as with the real one
        kept = pathlib.Path(os.environ["UZCATALOG_TEST_HOME"]) / ".claude" / "projects" / "stand-in" / f"{session}.jsonl"
        kept.parent.mkdir(parents=True, exist_ok=True)
        with kept.open("a", encoding="utf-8") as file:
            file.write(json.dumps(line | {"sessionId": session}) + "\n")
    content = line["message"]["content"]
    parts = [{"type": "text", "text": content}] if isinstance(content, str) else content
    text = "\n".join(each["text"] for each in parts if each["type"] == "text")
    pictures = sum(each["type"] == "image" for each in parts)
    words = text.lower()
    send(type="system", subtype="init", model="stand-in", cwd=".", tools=["Bash", "Read"], permissionMode=mode, slash_commands=["compact"], mcp_servers=[])
    if "lixo" in words:
        print("warning: this line is no JSON {", flush=True)
    if "cai" in words.split():
        say("Vou cair no meio desta", 0)
        print("the stand-in fell as it was told", file=sys.stderr, flush=True)
        sys.exit(3)
    try:
        if "pergunta" in words:
            answer = tool("AskUserQuestion", {"questions": [{"question": "Qual animação você quer que eu mexa primeiro?", "header": "Animação", "multiSelect": False, "options": [
                {"label": "Ataque pesado", "description": "O golpe de cima, com mais peso na chegada"},
                {"label": "Corrida", "description": "Passada mais longa e ombros mais soltos"},
                {"label": "Não mexer", "description": "Só olhar e dizer o que está errado"}]}]}, ask=True)
            say("Você escolheu: " + str(answer))
        elif "permissao" in words:
            say("Resposta: " + str(tool("Bash", {"command": "echo ok", "description": "Say ok"}, "ok", ask=mode != "bypassPermissions")))
        elif "recusa" in words:
            tool("Bash", {"command": "schtasks /query", "description": "List the schedules"}, "Permission to use Bash with command schtasks /query has been denied.", wrong=True)
            say("Uma regra do projeto recusou este comando.")
        elif "longo" in words:
            for turn in range(400):
                say(f"Linha {turn} de uma resposta longa. ", .05)
        else:
            seen = next((each for each in text.split("\n") if "Seen in UzCatalog" in each), "nada do que está aberto")
            tool("Read", {"file_path": "G:/UzmiGames/Assets3D/Races/Animations/README.md"}, "1\tAnimations")
            say(f"Olhei a animação: o pé esquerdo **desliza** no chão entre os quadros 12 e 18, e a mão não fecha no cabo.\n\n- recebi: `{seen}`\n- imagens: {pictures}\n- sessão retomada: {'sim' if option('--resume') else 'não'}\n\nPosso corrigir o contato do pé já.")
        result()
    except Stopped:
        result(subtype="error_during_execution", is_error=True)
