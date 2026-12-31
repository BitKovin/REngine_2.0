# Drives a game in its animation preview (-anim_preview) through its standard input and checks what it answers.
#
#   python preview_test.py <game.exe> <game folder> [--shots <folder>] [--only-shots]
#
# --shots also saves a picture of each kind of drawing; --only-shots skips the checks. The script writes nothing into the game's GameData.
import hashlib
import json
import os
import queue
import shutil
import subprocess
import sys
import tempfile
import threading
import time

MARK = "[anim_preview] "
MODEL = "GameData/models/npc/base.glb"


class Preview:
    def __init__(self, exe, folder):
        self.folder = folder
        self.process = subprocess.Popen([exe, "-headless", "-console_stdin", "-anim_preview", "-no_map"], cwd=folder,
                                        stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        self.answers = queue.Queue()
        self.sent = 0
        self.received = 0
        self.invalid = 0
        threading.Thread(target=self.read, daemon=True).start()
        if self.wait(120)["cmd"] != "ready":
            raise RuntimeError("the preview did not report ready")

    def read(self):
        for raw in self.process.stdout:
            line = raw.decode("utf-8", "replace").strip()
            at = line.find(MARK)
            if at < 0:
                continue
            try:
                answer = json.loads(line[at + len(MARK):])
                assert isinstance(answer["ok"], bool)
            except (ValueError, KeyError, AssertionError):
                self.invalid += 1
                continue
            self.answers.put(answer)
        self.answers.put(None)

    def wait(self, seconds=60):
        answer = self.answers.get(timeout=seconds)
        if answer is None:
            raise RuntimeError("the preview ended (exit code %s)" % self.process.poll())
        return answer

    def console(self, line):
        self.process.stdin.write((line + "\n").encode("utf-8"))
        self.process.stdin.flush()

    def raw(self, text):
        self.sent += 1
        self.console(text)
        answer = self.wait()
        self.received += 1
        return answer

    def __call__(self, command, **arguments):
        answer = self.raw("anim %s %s" % (command, json.dumps(arguments)) if arguments else "anim " + command)
        if not answer["ok"]:
            raise RuntimeError("%s failed: %s" % (command, answer.get("error")))
        return answer

    def stop(self):
        if self.process.poll() is None:
            self("quit")
            try:
                self.process.wait(20)
            except subprocess.TimeoutExpired:
                self.process.kill()   # our own child
                self.process.wait()


passed = 0
failed = 0


def check(ok, name, measured):
    global passed, failed
    passed += bool(ok)
    failed += not ok
    print("%s %s: %s" % ("PASS" if ok else "FAIL", name, measured), flush=True)


def meta_hashes(games):
    result = {}
    for root, _, files in os.walk(games):
        for name in files:
            if name.endswith(".skmm"):
                path = os.path.join(root, name)
                with open(path, "rb") as f:
                    result[path] = hashlib.sha256(f.read()).hexdigest()
    return result


def parts_of(state):
    return {part["bone"]: part for part in state["parts"]}


def mean(values):
    values = list(values)
    return sum(values) / len(values)


def check_clips(p):
    p("load", model=MODEL)
    walk = p("contacts", clip="walk")
    feet = sorted(set(contact["foot"] for contact in walk["contacts"]))
    check(feet == sorted(walk["feet"]) == ["foot_l", "foot_r"] and 1.2 < walk["ownSpeed"] < 1.8, "contacts",
          "walk: %d contacts of %s, the feet move at %.2f m/s" % (len(walk["contacts"]), feet, walk["ownSpeed"]))

    p("clip", name="slide", loop=False)
    p("play")
    p("step", frames=30)
    once = p("now")
    p("loop", on=True)
    p("step", frames=17)
    again = p("now")
    p("pause")
    p("loop", on=False)
    p("time", time=0.05)
    p("loop", on=True)
    kept = p("now")
    check(once["ended"] and abs(once["time"] - once["length"]) < 0.01 and not again["ended"] and abs(kept["time"] - 0.05) < 0.001, "loop",
          "once: ended at %.2f of %.2f s; looping: at %.2f s, not ended; switching keeps the time" % (once["time"], once["length"], again["time"]))


def check_changes(p):
    p("load", model=MODEL)
    before = p("change", do="mirror", part="upperarm_l")["hitboxes"]
    of = lambda answer: {part["boneName"]: part for part in answer["hitboxes"]}

    changed = of(p("change", part="upperarm_l", set={"mass": 4}, both=True))
    alone = of(p("change", part="upperarm_l", set={"mass": 3}))
    check(changed["upperarm_l"]["mass"] == 4 and changed["upperarm_r"]["mass"] == 4 and alone["upperarm_r"]["mass"] == 4,
          "change_both_sides", "4 kg on the left gives %s kg on the right, 3 kg without the other side leaves %s" % (changed["upperarm_r"]["mass"], alone["upperarm_r"]["mass"]))

    beyond = lambda: [m["part"] for m in p("check")["mistakes"] if m["kind"] == "clip beyond limit"]
    first = beyond()
    p("change", part="upperarm_l", do="limits", both=True)
    fitted = beyond()
    p("change", do="limitsAll")
    check("upperarm_l" in first and "upperarm_l" not in fitted and "upperarm_r" not in fitted and beyond() == [],
          "fit_limits", "beyond their limits: %d parts, %d after fitting the upper arms, 0 wanted after fitting all" % (len(first), len(fitted)))

    hinge = of(p("change", part="calf_l", joint="hinge", both=True))
    kinds = p("check")["joints"]
    check(hinge["calf_l"]["joint"] == hinge["calf_r"]["joint"] == kinds["calf_r"] == "hinge" and hinge["calf_l"]["twistParameters"] == hinge["calf_r"]["twistParameters"],
          "joint_kind", "calf_r %s %s" % (kinds["calf_r"], hinge["calf_r"]["twistParameters"]))

    if "foot_l" in of(p("change", part="calf_l", set={})):
        p("change", part="foot_l", do="remove", both=True)
    added = of(p("change", part="foot_l", do="add", both=True))
    removed = of(p("change", part="calf_l", do="remove", both=True))
    check(added["foot_r"]["parentBone"] == "calf_r" and removed["foot_r"]["parentBone"] == "thigh_r" and "calf_r" not in removed,
          "add_and_remove", "foot_r hangs on %s, on %s without the calf" % (added["foot_r"]["parentBone"], removed["foot_r"]["parentBone"]))

    heavy = of(p("change", do="weight", weight=60))
    built = of(p("change", do="build", weight=80))
    total = lambda body: sum(part["mass"] for part in body.values())
    check(abs(total(heavy) - 60) < 0.1 and abs(total(built) - 80) < 1 and beyond() == [] and all("joint" in part for part in built.values()),
          "weight_and_build", "%.1f kg, built %d parts of %.1f kg" % (total(heavy), len(built), total(built)))

    meta = {"note": "kept", "hitboxes": before}
    p("apply", meta=meta)
    same = p("change", part="upperarm_l", set={"mass": before[4]["mass"] if before[4]["boneName"] == "upperarm_l" else 15.0})["hitboxes"]
    moved = [a["boneName"] for a, b in zip(before, same) if {k: v for k, v in a.items() if k != "joint"} != {k: v for k, v in b.items() if k != "joint"}]
    check(moved == [], "change_touches_only_its_part", "other parts that changed: %s" % moved)

    camera = p("camera")
    p("orbit", by=[120, 0])
    p("orbit", by=[-120, 0])
    back = p("camera")
    p("zoom", steps=3)
    near = p("camera")
    distance = lambda c: sum((a - b) ** 2 for a, b in zip(c["position"], c["target"])) ** 0.5
    check(max(abs(a - b) for a, b in zip(camera["position"], back["position"])) < 0.001 and distance(near) < distance(camera) * 0.75,
          "mouse_camera", "back after turning both ways, %.2f m -> %.2f m by the wheel" % (distance(camera), distance(near)))


def check_basics(p):
    loaded = p("load", model=MODEL)
    state = p("state")
    needed = ["clip", "time", "length", "events", "bones", "clips", "parts", "warnings"]
    check(all(key in state for key in needed) and loaded["parts"] == len(state["parts"]) and state["bones"] and state["clips"],
          "state", "%d parts, %d bones, %d clips, clip '%s' %.2f s" % (len(state["parts"]), len(state["bones"]), len(state["clips"]), state["clip"], state["length"]))

    p("step", frames=20)
    far = max(part["distance"] for part in p("state")["parts"])
    check(far < 0.005, "animation_follows", "farthest part %.2f cm from the clip in Animation mode" % (far * 100))


def check_models(p, folder):
    # Every character of the game opens, and a part may be as thin as a hand.
    refused = {}
    models = [name for name in sorted(os.listdir(os.path.join(folder, os.path.dirname(MODEL)))) if name.endswith(".glb") and os.path.exists(os.path.join(folder, os.path.dirname(MODEL), name + ".skmm"))]
    for name in models:
        answer = p.raw("anim load " + json.dumps({"model": os.path.dirname(MODEL) + "/" + name}))
        if not answer["ok"]:
            refused[name] = answer["error"]
    p("load", model=MODEL)
    check(models and not refused, "models_open", "%d models, refused: %s" % (len(models), refused))

    calf = next(part for part in p("change", part="calf_l", set={})["hitboxes"] if part["boneName"] == "calf_l")
    wanted = {"x": 0.03, "y": 0.2, "z": 0.2} if isinstance(calf["size"], dict) else [0.03, 0.2, 0.2]
    thin = p("change", part="calf_l", set={"size": wanted})["hitboxes"]
    size = {part["boneName"]: xyz(part["size"]) for part in thin}["calf_l"]
    p("load", model=MODEL)
    check(abs(size[0] - 0.03) < 0.0001, "thin_part", "a side of 3 cm stays one of %.1f cm" % (size[0] * 100))


def check_wrong_input(p, scratch):
    broken = os.path.join(scratch, "broken.skmm").replace("\\", "/")
    with open(broken, "w") as f:
        f.write('{"hitboxes": [')
    wrong = [
        "anim", "anim nonsense", "anim load {not json", "anim load [1,2]", "anim load", 'anim load {"model": 5}',
        'anim load {"model": "GameData/models/none.glb"}', 'anim load {"model": "GameData/render.json"}',
        'anim load {"model": "%s", "meta": "%s"}' % (MODEL, broken), 'anim apply {}', 'anim apply {"meta": 3}',
        'anim apply {"meta": {"hitboxes": [{"boneName": "pelvis", "size": [0.005, 0.2, 0.2]}]}}',
        'anim apply {"meta": {"hitboxes": [{"boneName": "pelvis"}, {"boneName": "pelvis"}]}}',
        'anim apply {"meta": {"hitboxes": "no"}}', 'anim place {"name": "moon"}', 'anim mode {"mode": "reactions"}',
        'anim mode {"mode": "fly"}', 'anim clip {"name": "no such clip"}', 'anim time {"time": "soon"}',
        'anim step {"frames": 100000}', 'anim speed {"speed": -1}', 'anim pick {"screen": [1]}', 'anim push {"bone": "nose"}',
        'anim shoot {}', 'anim drag {"handle": "ear", "part": "pelvis", "from": [1, 1], "to": [2, 2]}', 'anim grabMove {"screen": [1, 1]}',
        'anim view {"select": "nose"}', 'anim view {"tool": "saw"}', 'anim size {"width": 3}', 'anim frame {"part": "nose"}', 'anim camera {"position": [0, 1, 0], "target": [0, 1, 0]}',
    ]
    before = p("state")
    quiet = []
    reactions = ""
    for line in wrong:
        answer = p.raw(line)
        if answer["ok"] or not answer.get("error"):
            quiet.append((line, answer))
        if "reactions" in line:
            reactions = answer.get("error", "")
    after = p("state")
    alive = after["model"] == MODEL and p.process.poll() is None
    kept = all(before[k] == after[k] for k in ["clip", "speed", "mode", "place", "selected", "parts"])
    check(not quiet and alive and kept and "not available" in reactions, "wrong_input",
          "%d wrong commands, %d without an error %s, still running with the model %s, nothing changed by them %s"
          % (len(wrong), len(quiet), quiet, alive, kept))


def check_montage(p):
    graph = "GameData/animations/npc/graph/guard.animgraph.json"
    p("graph", file=graph)
    told = lambda: p("graphNow")
    steps = {}

    p("graphMontage", montage="sword_combo", alone=False, loop=False)
    p("play")
    p("step", frames=45)
    now = told()
    steps["plays in its slot"] = now["montage"]["playing"] and now["montage"]["seen"] and now["montage"]["section"] == "swing" and "Action" in now["slots"]
    steps["tells its notifies"] = any(e["name"] == "attack_sword_normal" for e in now["came"])

    p("graphMontage", montage="sword_combo", jump="kick")
    steps["jumps"] = told()["montage"]["section"] == "kick"
    p("graphMontage", montage="sword_combo", time=0.5, held=True)
    p("step", frames=30)
    now = told()["montage"]
    steps["is held"] = abs(now["time"] - 0.5) < 0.001 and now["section"] == "swing"

    p("graphMontage", montage="sword_combo", time=0.0, held=False)
    p("step", frames=5)
    p("graphMontage", montage="sword_combo", goOn="swing")
    p("step", frames=80)
    steps["goes on with a section"] = told()["montage"]["section"] == "swing" and told()["montage"]["playing"]

    p("graphMontage", montage="sword_combo", alone=True, time=0.0, held=False)
    p("step", frames=10)
    now = told()
    steps["plays alone"] = now["montage"]["seen"] and now["montage"]["playing"] and "Action" not in now["slots"]
    p("step", frames=300)
    steps["ends"] = told()["montage"]["ended"] and not told()["montage"]["playing"]

    answer = p.raw('anim graphMontage {"montage": "none"}')
    steps["says that there is none"] = not answer["ok"] and "none" in answer.get("error", "") and "montage" not in told()
    p("graph", on=False)
    wrong = [name for name, good in steps.items() if not good]
    check(not wrong, "montage", "%d of %d hold %s" % (len(steps) - len(wrong), len(steps), wrong))


def check_pause(p):
    p("play")
    start = p("state")
    time.sleep(0.6)
    playing = p("state")
    p("pause")
    a = p("state")
    time.sleep(0.6)
    b = p("state")
    advanced = playing["simulated"] - start["simulated"]
    check(advanced > 0.3 and a["time"] == b["time"] and a["simulated"] == b["simulated"], "pause",
          "%.2f s simulated while playing for 0.6 s; paused for 0.6 s: time %.4f -> %.4f, simulated %.4f -> %.4f"
          % (advanced, a["time"], b["time"], a["simulated"], b["simulated"]))

    p("time", time=0.5)
    at = p("state")["time"]
    p("step", frames=6)
    after = p("state")["time"]
    check(abs(at - 0.5) < 0.001 and abs(after - at - 0.1) < 0.005, "time_and_step", "set 0.5 -> %.4f, after 6 steps %.4f" % (at, after))


def run_mode(p, mode, strength):
    p("mode", mode="animation")
    p("reset")
    p("time", time=0.0)
    p("mode", mode=mode, strength=strength)
    p("step", frames=90)
    parts = p("state")["parts"]
    return mean(x["poseError"] for x in parts), mean(x["angle"] for x in parts)


def check_following(p):
    p("clip", name="run")
    limp = run_mode(p, "limp", 0)
    following = run_mode(p, "following", 1.0)
    check(following[0] < limp[0] and following[1] < limp[1], "following_nearer",
          "mean after 1.5 s of 'run': pose error %.1f cm following, %.1f cm limp; joint angle off %.1f deg following, %.1f limp"
          % (following[0] * 100, limp[0] * 100, following[1], limp[1]))
    p("mode", mode="animation")
    p("reset")


def same_hit(a, b):
    keys = ["part", "local", "point", "direction", "impulse", "damage", "multiplier", "clip", "time"]
    return [k for k in keys if a[k] != b[k]]


def check_hits(p):
    p("clip", name="run")
    p("time", time=0.3)
    parts = parts_of(p("state"))
    for mode in ["animation", "limp"]:
        p("mode", mode=mode)
        p("reset")
        p("time", time=0.3)
        aim = parts_of(p("state"))["spine_02"]["screen"]
        shot = p("shoot", screen=aim)
        p("step", frames=30)
        again = p("repeat")
        p("step", frames=5)
        twice = p("repeat")
        different = same_hit(shot, again) + same_hit(again, twice) if shot["hit"] else ["missed"]
        check(shot["hit"] and not different, "repeat_" + mode,
              "shot %s for %.1f damage, %.0f Ns at %s, clip time %.3f; differences after repeating twice %s, moved %s"
              % (shot.get("part"), shot.get("damage", 0), shot.get("impulse", 0), shot.get("point"), shot.get("time", -1), different, shot.get("moved")))

    p("mode", mode="limp")
    p("reset")
    before = parts_of(p("state"))["neck_01"]["position"]
    push = p("push", bone="neck_01", impulse=60)
    p("step", frames=6)
    pushed = parts_of(p("state"))["neck_01"]["position"]
    p("reset")
    p("step", frames=6)
    free = parts_of(p("state"))["neck_01"]["position"]
    moved = sum((a - b) ** 2 for a, b in zip(pushed, free)) ** 0.5
    check(push["part"] == "neck_01" and moved > 0.01, "push", "neck_01 %.1f cm from where it is without the push after 0.1 s" % (moved * 100))

    p("reset")
    held = p("grab", bone="hand_r" if "hand_r" in parts else "lowerarm_r")
    screen = p("state")["screen"]
    target = [screen[0] * 0.5, screen[1] * 0.1]
    moved = p("grabMove", screen=target)
    p("step", frames=90)
    now = parts_of(p("state"))[held["part"]]["centre"]
    off = sum((a - b) ** 2 for a, b in zip(now, moved["target"])) ** 0.5
    p("release")
    check(held["hit"] and off < 0.45, "grab", "%s pulled towards a point above, %.0f cm from it after 1.5 s" % (held["part"], off * 100))
    p("mode", mode="animation")
    p("reset")


def xyz(value):
    """A vector of a .skmm, written as {x, y, z} or as three numbers."""
    return [value["x"], value["y"], value["z"]] if isinstance(value, dict) else list(value)


def check_editing(p, folder):
    with open(os.path.join(folder, MODEL + ".skmm"), "rb") as f:
        meta = json.loads(f.read().decode("utf-8-sig"))
    for part in meta["hitboxes"]:
        if part["boneName"] == "neck_01":
            part["damageMultiplier"] = 7.0
    p("apply", meta=meta)
    shot = p("shoot", bone="neck_01", damage=10)
    check(shot["multiplier"] == 7.0 and shot["damage"] == 70.0, "apply", "neck_01 multiplier %.1f, damage %.1f after applying" % (shot["multiplier"], shot["damage"]))

    p("clip", name="idle")
    data = {part["boneName"]: part for part in meta["hitboxes"]}
    wrong, count, wrong_change, unchanged = {}, {}, [], []

    # Every tool: each handle is what the mouse finds on it, and dragging it changes what the tool is for and nothing else.
    fields = ["size", "position", "rotation", "twistParameters"]
    may = {"size": ["size", "position"], "move": ["position"], "turn": ["rotation"], "limits": ["twistParameters"]}
    for bone, tool in [("calf_l", "size"), ("calf_l", "move"), ("calf_l", "turn"), ("calf_l", "limits"), ("upperarm_l", "limits")]:
        p("view", select=bone, tool=tool)
        p("frame", part=bone)
        handles = {h["name"]: h["screen"] for h in p("state")["handles"]}
        count[bone + " " + tool] = len(handles)
        for name, at in handles.items():
            got = p("pick", screen=at)["handle"]
            if got != name:
                wrong[bone + " " + name] = got

            changed = []
            for way in [40, -40]:   # a twist limit cannot pass zero, so one that is at zero moves one way only
                dragged = p("drag", handle=name, **{"from": at, "to": [at[0] + way, at[1] + way]})["hitbox"]
                changed += [key for key in fields if any(abs(a - b) > 0.001 for a, b in zip(xyz(dragged[key]), xyz(data[bone].get(key, [0, 0, 0]))))]
            p("release")
            if not changed:
                unchanged.append(name)
            if [key for key in changed if key not in may[tool]]:
                wrong_change.append((name, changed))
    check(not wrong and count["calf_l move"] >= 3 and count["calf_l turn"] == 3 and count["calf_l limits"] == 2 and count["upperarm_l limits"] == 3,
          "pick_handles", "handles %s, picked as another one %s" % (count, wrong))
    check(not unchanged and not wrong_change, "drag", "handles that change nothing %s, that change something else %s" % (unchanged, wrong_change))

    p("view", select="calf_l", tool="size")
    p("frame", part="calf_l")
    first = p("state")["handles"][0]
    still = p("drag", handle=first["name"], **{"from": first["screen"], "to": first["screen"]})["hitbox"]
    p("release")
    same = all(abs(a - b) < 0.001 for a, b in zip(xyz(still["size"]), xyz(data["calf_l"]["size"])))
    part = parts_of(p("state"))["calf_l"]
    screen = p("state")["screen"]
    middle = abs(part["screen"][0] - screen[0] / 2) < screen[0] * 0.1 and abs(part["screen"][1] - screen[1] / 2) < screen[1] * 0.15
    check(same and middle, "frame_part", "calf_l at %s of %s; a drag of no length changes nothing %s" % (part["screen"], screen, same))

    p("view", select="")
    p("frame")
    parts = parts_of(p("state"))
    hover = p("hover", screen=parts["neck_01"]["screen"])
    p("hover")
    none = p("state")["handles"]
    whole = [part["screen"][1] for part in parts.values()]
    check(hover["part"] == "neck_01" and hover["handle"] is None and not none and min(whole) > 0 and max(whole) < screen[1],
          "hover", "over the neck: %s; handles without a selected part %d; the whole character is in the picture" % (hover["part"], len(none)))


def check_places(p):
    seen = []
    for name in p("state")["places"]:
        p("place", name=name)
        p("mode", mode="limp")
        p("step", frames=240)
        state = p("state")
        low = min(part["centre"][1] for part in state["parts"])
        seen.append((name, round(low, 2), len(state["warnings"])))
        p("mode", mode="animation")
        p("reset")
    p("place", name="flat")
    check(all(low > -0.05 for _, low, _ in seen), "places", "lowest part centre (m) and warnings after 4 s limp: %s" % seen)


def screenshot(p, folder, out, name):
    source = os.path.join(folder, "SaveData", "screenshots", name + ".png")
    if os.path.exists(source):
        os.remove(source)
    time.sleep(0.15)
    p.console("screenshot " + name)
    for _ in range(100):
        time.sleep(0.05)
        if os.path.exists(source) and os.path.getsize(source) > 0:
            time.sleep(0.2)
            target = os.path.join(out, name + ".png")
            shutil.move(source, target)
            print("shot " + os.path.abspath(target).replace("\\", "/"), flush=True)
            return
    print("shot missing " + name, flush=True)


def handle_at(p, name):
    return {h["name"]: h["screen"] for h in p("state")["handles"]}[name]


def drag(p, name, x, y):
    at = handle_at(p, name)
    return p("drag", handle=name, **{"from": at, "to": [at[0] + x, at[1] + y]})


def shots(p, folder, out):
    """A picture of everything the preview draws, 1920 x 1080."""
    os.makedirs(out, exist_ok=True)

    def shot(name):
        screenshot(p, folder, out, name)

    def edit(part, tool, **frame):
        p("view", select=part, tool=tool)
        p("frame", part=part, **frame)

    p("size", width=1920, height=1080)
    p("load", model=MODEL)
    p("clip", name="idle")
    p("frame")
    shot("body_overview")
    parts = parts_of(p("state"))
    p("hover", screen=parts["thigh_l"]["screen"])
    shot("body_hover")
    p("hover")
    p("frame", yaw=180, pitch=15)
    shot("from_behind")

    edit("upperarm_l", "size")
    shot("arm_size")
    p("hover", screen=handle_at(p, p("state")["handles"][0]["name"]))
    shot("arm_size_hover")
    p("hover")
    p("view", tool="move")
    shot("arm_move")
    p("view", tool="turn")
    shot("arm_turn")
    drag(p, "turnY", 40, 40)
    shot("arm_turn_drag")
    # The shoulder of the file has its twist axis off the arm; then the same with the axis along the arm.
    with open(os.path.join(folder, MODEL + ".skmm"), "rb") as f:
        meta = json.loads(f.read().decode("utf-8-sig"))
    edit("upperarm_l", "limits", pitch=20)
    shot("arm_limits_by_hand")
    for part in meta["hitboxes"]:
        if part["boneName"] == "upperarm_l":
            part["constraintRotation"] = {"x": 0.0, "y": 0.0, "z": -90.0}
    p("apply", meta=meta)
    edit("upperarm_l", "limits", yaw=65, pitch=22)
    shot("arm_limits")
    drag(p, "swing", -60, -30)
    shot("limit_drag_value")
    edit("thigh_l", "limits", yaw=50, pitch=15)
    shot("hip_limits")
    edit("calf_l", "limits", yaw=60)
    shot("knee_limits")
    edit("spine_02", "limits", yaw=40, pitch=30)
    shot("spine_limits")
    p("view", select="", tool="size")

    p("clip", name="run")
    p("time", time=0.3)
    p("frame")
    shot("clip_run")
    p("mode", mode="following", strength=0.5)
    p("step", frames=40)
    shot("following_ghost")
    p("mode", mode="limp")
    p("step", frames=60)
    p("frame")
    shot("limp_far_off")
    p("mode", mode="animation")
    p("clip", name="idle")
    p("frame")
    p("mode", mode="following", strength=1.0)
    p("push", bone="spine_02", impulse=150)
    p("step", frames=8)
    shot("push_hit")
    p("frame", yaw=80)
    p("shoot", bone="spine_02", impulse=60)
    p("step", frames=3)
    p("frame", yaw=20)
    shot("shot_hit")
    p("mode", mode="animation")
    p("clip", name="idle")

    for place in ["stairs", "ledge", "table"]:
        p("place", name=place)
        p("frame")
        shot(place)
        p("mode", mode="limp")
        p("step", frames=150)
        shot(place + "_limp")
        p("mode", mode="animation")
        p("reset")
    p("place", name="flat")

    for name, model in [("mobster_overview", "GameData/models/npc/mobster.glb"), ("guard_overview", "GameData/models/npc/guard.glb"),
                        ("dog_overview", "GameData/models/enemies/dog/dog.glb")]:
        if os.path.exists(os.path.join(folder, model)):
            p("load", model=model)
            p("frame")
            shot(name)


def main():
    if len(sys.argv) < 3:
        print(__doc__)
        return 2
    exe, folder = sys.argv[1], os.path.abspath(sys.argv[2])
    games = os.path.dirname(folder)
    before = meta_hashes(games)
    scratch = tempfile.mkdtemp(prefix="anim_preview_")
    p = Preview(exe, folder)
    try:
        if "--only-shots" not in sys.argv:
            check_basics(p)
            check_models(p, folder)
            check_wrong_input(p, scratch)
            check_montage(p)
            check_pause(p)
            check_following(p)
            check_hits(p)
            check_editing(p, folder)
            check_changes(p)
            check_clips(p)
            check_places(p)
        if "--shots" in sys.argv:
            shots(p, folder, sys.argv[sys.argv.index("--shots") + 1])
    except Exception as error:
        check(False, "session", repr(error))
    finally:
        p.stop()
        shutil.rmtree(scratch, ignore_errors=True)

    check(p.sent == p.received and p.invalid == 0, "every_command_answers",
          "%d commands, %d answers in valid JSON, %d lines that were not" % (p.sent, p.received, p.invalid))
    check(p.process.returncode == 0, "clean_exit", "exit code %s" % p.process.returncode)
    after = meta_hashes(games)
    changed = [path for path in set(before) | set(after) if before.get(path) != after.get(path)]
    check(before and not changed, "skmm_untouched", "%d .skmm files hashed before and after, %d differ %s" % (len(before), len(changed), changed))
    print("preview_test: %d passed, %d failed" % (passed, failed))
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
