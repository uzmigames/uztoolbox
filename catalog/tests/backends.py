"""The same pictures and the same measurements through two graphics backends (or two builds) of UzCatalog, laid side by side.

    python Toolbox/catalog/tests/backends.py pictures OUT --exe EXE [--with "--backend d3d12"] [--only NAME]
    python Toolbox/catalog/tests/backends.py bench    OUT --exe EXE [--with ...] [--only NAME] [--pictures 120]
    python Toolbox/catalog/tests/backends.py compare  A B [--sheet SHEET.jpg]      two folders of pictures: the difference of every pair, in levels of 255
    python Toolbox/catalog/tests/backends.py table    A B [...]                    folders of measurements, as a table
"""
import argparse, json, pathlib, shlex, subprocess, sys, time

ROOT = pathlib.Path(__file__).resolve().parents[3]
GOAT, OX, TICK = "Demons/Abyssal Goatfiend", "Animals/Farm Ox", "Demons/Abyssal Cinder Tick"

# name: the options of the picture. Every mode of the catalogue at least once.
PICTURES = {
    "studio-light": ["--model", "Demons/Abyssal Broodling"],
    "studio-gargoyle": ["--model", "Demons/Abyssal Gargoyle", "--clip", "walk", "--time", ".4", "--grid"],
    "studio-cloth": ["--model", GOAT, "--clip", "run", "--time", ".5"],
    "studio-cloth-wind": ["--model", GOAT, "--clip", "idle", "--time", "1", "--wind", "9"],
    "studio-skin": ["--model", "Races/Humans/Male"],
    "studio-feathers": ["--model", "Animals/Farm Hen"],
    "studio-backdrop": ["--model", OX, "--backdrop"],
    "clay": ["--model", GOAT, "--mode", "clay"],
    "wire": ["--model", "Demons/Abyssal Broodling", "--mode", "wire"],
    "uv": ["--model", "Demons/Abyssal Broodling", "--mode", "uv"],
    "skeleton": ["--model", "Demons/Abyssal Lasher", "--skeleton"],
    "maps-off": ["--model", GOAT, "--off", "normal,ao"],
    "lod2": ["--model", GOAT, "--lod", "2"],
    "trial": ["--model", "Animals/Farm Goat/00-Body@new paint (trial)"],
    "day": ["--model", GOAT, "--mode", "render"],
    "day-evening": ["--model", OX, "--mode", "render", "--light", "evening"],
    "day-overcast": ["--model", GOAT, "--mode", "render", "--light", "overcast"],
    "day-performance": ["--model", GOAT, "--mode", "render", "--upscale", "performance"],
    "map-model": ["--model", "Environments/Farm/Level"],
    "map-planted": ["--model", "Environments/Farm/Planted"],
    "photo-planted": ["--model", "Environments/Farm/Planted", "--tab", "render"],
    "photo-meadow": ["--model", "Environments/Farm/Meadow", "--tab", "render"],
    "photo-trees": ["--model", "Environments/Farm/Trees", "--tab", "render"],
    "stage-tick": ["--model", TICK, "--shot", "03-threat"],
    "stage-glutton": ["--model", "Demons/Abyssal Glutton", "--shot", "01-lord-of-the-larder"],
    "stage-lasher": ["--model", "Demons/Abyssal Lasher", "--shot", "02-furnace-maw"],
    "arena-clip": ["--moves", "walk_f", "--time", ".5"],
    "arena-game": ["--moves", "game", "--keys", "w 1", "--film", "1"],
    "ui-model": ["--model", GOAT, "--ui"],
    "ui-stage": ["--model", TICK, "--shot", "03-threat", "--ui"],
    "ui-render": ["--model", "Environments/Farm/Meadow", "--tab", "render", "--ui"],
    "ui-moves": ["--moves", "walk_f", "--time", ".5", "--ui"],
}
MEASURED = ["studio-light", "studio-gargoyle", "studio-cloth", "studio-skin", "day", "map-planted", "photo-planted", "photo-meadow", "stage-tick", "stage-glutton", "arena-clip"]


def card():
    try:
        out = subprocess.run(["nvidia-smi", "--query-gpu=utilization.gpu,memory.used,clocks.gr", "--format=csv,noheader,nounits"], capture_output=True, text=True, timeout=20).stdout
        use, memory, clock = (float(x) for x in out.strip().split(","))
        return {"use": use, "memory_mb": memory, "clock_mhz": clock}
    except (OSError, ValueError, subprocess.SubprocessError):
        return None


def run(exe, options):
    begun = time.perf_counter()
    done = subprocess.run([str(exe), *options], cwd=ROOT, capture_output=True, text=True, encoding="utf-8", errors="replace", timeout=900)
    return done.returncode, (done.stdout + done.stderr).strip(), time.perf_counter() - begun


def pictures(a):
    a.out.mkdir(parents=True, exist_ok=True)
    bad = 0
    for name, options in PICTURES.items():
        if a.only and a.only not in name: continue
        size = "1600x1000" if name.startswith("ui") else "1280x960"
        code, said, took = run(a.exe, [*options, "--size", size, *shlex.split(a.extra), "--screenshot", str((a.out / f"{name}.png").resolve())])
        bad += code != 0
        print(f"{'ok  ' if code == 0 else 'FAIL'} {name:20} {took:6.1f} s  {said[-300:] if code or a.loud else ''}", flush=True)
    return bad


def bench(a):
    a.out.mkdir(parents=True, exist_ok=True)
    bad = 0
    for name in MEASURED:
        if a.only and a.only not in name: continue
        file = (a.out / f"{name}.json").resolve()
        before = card()
        code, said, _ = run(a.exe, [*PICTURES[name], "--size", "1920x1200", *shlex.split(a.extra), "--bench", str(a.pictures), "--report", str(file)])
        if code:
            bad += 1
            print("FAIL", name, said[-300:], flush=True)
            continue
        told = json.loads(file.read_text())
        told["card_before"], told["card_after"] = before, card()
        file.write_text(json.dumps(told, indent=1))
        print(line(name, told), "card before", before["use"] if before else "?", "%", flush=True)
    return bad


def line(name, t):
    d, p, c = t["drawing_thread_ms"], t["program_cpu_ms"], t["card_ms"]
    return f"{name:16} thread {d['middle']:7.3f} (low {d['low']:7.3f})  all threads {p['middle']:7.2f}  card {c['middle']:7.3f} (low {c['low']:7.3f})  opened {t['opened_ms']:7.0f} ms  {t['video_memory_mb']:6.0f} MB"


def compare(a):
    import numpy as np
    from PIL import Image, ImageDraw
    rows, bad = [], 0
    for first in sorted(a.a.glob("*.png")):
        second = a.b / first.name
        if not second.exists():
            print(f"{first.stem:20} missing in {a.b}")
            bad += 1
            continue
        one, two = (np.asarray(Image.open(f).convert("RGB")).astype(np.int16) for f in (first, second))
        if one.shape != two.shape:
            print(f"{first.stem:20} other size")
            bad += 1
            continue
        d = np.abs(one - two).max(axis=2)
        print(f"{first.stem:20} mean {np.abs(one - two).mean():7.4f}  most {d.max():3d}  over 2: {(d > 2).mean() * 100:7.4f} %  over 8: {(d > 8).mean() * 100:7.4f} %  over 32: {(d > 32).mean() * 100:7.4f} %")
        rows.append((first.stem, one, two, d))
    if a.sheet and rows:
        w, h = 640, 480
        sheet = Image.new("RGB", (w * 3, (h + 22) * len(rows)), "white")
        pen = ImageDraw.Draw(sheet)
        for i, (name, one, two, d) in enumerate(rows):
            y = i * (h + 22)
            pen.text((6, y + 5), f"{name}:   {a.a.name}   |   {a.b.name}   |   the difference, 16 times as strong (mean {np.abs(one - two).mean():.4f} of 255)", fill="black")
            strong = np.clip(d * 16, 0, 255).astype(np.uint8)
            for k, picture in enumerate((one.astype(np.uint8), two.astype(np.uint8), np.repeat(strong[..., None], 3, 2))):
                small = Image.fromarray(picture)
                small.thumbnail((w, h), Image.LANCZOS)
                sheet.paste(small, (k * w + (w - small.width) // 2, y + 22))
        sheet.save(a.sheet, quality=90)
    return bad


def table(a):
    names = sorted({f.stem for d in a.folders for f in d.glob("*.json")}, key=lambda n: MEASURED.index(n) if n in MEASURED else 99)
    for name in names:
        for folder in a.folders:
            f = folder / f"{name}.json"
            if not f.exists(): continue
            t = json.loads(f.read_text())
            print(f"{folder.name:14}", line(name, t))
            if a.parts: print(" " * 16, ", ".join(f"{p['part']} {p['card_ms']['middle']:.2f}" for p in t["parts"]))
    return 0


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    jobs = parser.add_subparsers(required=True)
    for name, job in (("pictures", pictures), ("bench", bench)):
        p = jobs.add_parser(name)
        p.set_defaults(job=job)
        p.add_argument("out", type=pathlib.Path)
        p.add_argument("--exe", type=pathlib.Path, required=True)
        p.add_argument("--with", dest="extra", default="", help="options for the program, in one string")
        p.add_argument("--only", default="")
        p.add_argument("--loud", action="store_true")
        p.add_argument("--pictures", type=int, default=120)
    p = jobs.add_parser("compare")
    p.set_defaults(job=compare)
    p.add_argument("a", type=pathlib.Path)
    p.add_argument("b", type=pathlib.Path)
    p.add_argument("--sheet", type=pathlib.Path)
    p = jobs.add_parser("table")
    p.set_defaults(job=table)
    p.add_argument("folders", type=pathlib.Path, nargs="+")
    p.add_argument("--parts", action="store_true")
    args = parser.parse_args()
    if hasattr(args, "exe"): args.exe = args.exe.resolve()
    sys.exit(1 if args.job(args) else 0)
